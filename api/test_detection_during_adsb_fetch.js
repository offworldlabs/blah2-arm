// Test that no detection frame is lost while the ADS-B lookup is in flight.
//
// Each detection frame waits on getCachedAircraft(), which fetches tar1090 at
// most once a second and can take up to its 5 s timeout. Frames that arrived
// during that wait used to be appended to the shared buffer and then wiped by
// the handler's cleanup, so a slow or stalled tar1090 silently cost
// detections. Here tar1090 answers after 1.2 s, frames arrive on one
// persistent connection every 250 ms as blah2 sends them, and every one of
// them must reach the tracker, in order and without falling behind: a frame
// that waits for its own fetch makes a slow tar1090 back frames up forever.
//
// Run with: node test_detection_during_adsb_fetch.js

const fs = require('fs');
const http = require('http');
const net = require('net');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

// must be 3000: the stash modules self-poll the API on a hardcoded port 3000
const API_PORT = 3000;
const DETECTION_PORT = 33022;
const TRACKER_PORT = 33023;
const TAR1090_PORT = 33024;
const FRAMES = 12;
const TAR1090_DELAY_MS = 1200;

let passed = 0;
let failed = 0;

function check(name, cond, detail) {
  if (cond) { passed++; console.log(`  PASS: ${name}`); }
  else { failed++; console.error(`  FAIL: ${name}${detail ? `  <- ${detail}` : ''}`); }
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function waitFor(predicate, timeoutMs) {
  const deadline = Date.now() + timeoutMs;
  return new Promise((resolve) => {
    const poll = () => {
      if (predicate() || Date.now() > deadline) resolve(predicate());
      else setTimeout(poll, 50);
    };
    poll();
  });
}

function waitForServer(timeoutMs) {
  const deadline = Date.now() + timeoutMs;
  return new Promise((resolve, reject) => {
    const poll = () => {
      http.get(`http://127.0.0.1:${API_PORT}/api/detection`, (res) => { res.resume(); resolve(); })
        .on('error', () => {
          if (Date.now() > deadline) reject(new Error('server.js did not come up in time'));
          else setTimeout(poll, 200);
        });
    };
    poll();
  });
}

// A tar1090 that answers slowly, with no aircraft.
function startSlowTar1090() {
  let requests = 0;
  const server = http.createServer((req, res) => {
    requests++;
    setTimeout(() => {
      res.setHeader('Content-Type', 'application/json');
      res.end(JSON.stringify({ now: Date.now() / 1000, aircraft: [] }));
    }, TAR1090_DELAY_MS);
  });
  return new Promise((resolve) => server.listen(TAR1090_PORT, '127.0.0.1',
    () => resolve({ server, requests: () => requests })));
}

// Stand-in for retina-tracker: newline-framed, as retina-tracker reads it.
function startFakeTracker() {
  const received = [];
  let buffer = '';
  let connected = false;
  const server = net.createServer((socket) => {
    connected = true;
    socket.on('data', (chunk) => {
      buffer += chunk.toString();
      let i;
      while ((i = buffer.indexOf('\n')) !== -1) {
        const line = buffer.slice(0, i).trim();
        buffer = buffer.slice(i + 1);
        if (line) received.push(line);
      }
    });
  });
  return new Promise((resolve) => server.listen(TRACKER_PORT, '127.0.0.1',
    () => resolve({ server, received, isConnected: () => connected })));
}

async function main() {
  const cfg = `
network:
  ip: '127.0.0.1'
  ports:
    api: ${API_PORT}
    map: 33020
    detection: ${DETECTION_PORT}
    track: 33021
    timestamp: 34020
    timing: 34021
    iqdata: 34022
  tracker_forward:
    enabled: true
    host: '127.0.0.1'
    port: ${TRACKER_PORT}
capture:
  fc: 213000000
  device:
    gainReduction: [20, 20]
    lnaState: 1
truth:
  adsb:
    enabled: true
    tar1090: '127.0.0.1:${TAR1090_PORT}'
    adsb2dd: ''
    delay_tolerance: 2.0
    doppler_tolerance: 5.0
location:
  rx: {latitude: 42.24, longitude: -72.65, altitude: 619}
  tx: {latitude: 42.30, longitude: -72.60, altitude: 400}
`;
  const cfgPath = path.join(os.tmpdir(), `test_detection_adsb_${process.pid}.yml`);
  fs.writeFileSync(cfgPath, cfg);

  const tar1090 = await startSlowTar1090();
  const tracker = await startFakeTracker();
  const server = spawn('node', ['server.js', cfgPath],
    { cwd: __dirname, stdio: ['ignore', 'pipe', 'pipe'] });
  server.stderr.on('data', (d) => process.stderr.write(`[server] ${d}`));

  try {
    await waitForServer(10000);
    await waitFor(tracker.isConnected, 5000);
    console.log('detection frames during a slow ADS-B fetch:');

    // One persistent connection, frames 250 ms apart, as blah2 sends them.
    const blah2 = net.createConnection(DETECTION_PORT, '127.0.0.1');
    await new Promise((r) => blah2.on('connect', r));
    const sent = [];
    for (let i = 0; i < FRAMES; i++) {
      const ts = 1765200000000 + i * 500;
      sent.push(ts);
      blah2.write(JSON.stringify({ timestamp: ts, delay: [10.5], doppler: [-120.0], snr: [7.1] }));
      await sleep(250);
    }
    const lastSent = Date.now();
    await waitFor(() => tracker.received.length >= FRAMES, 8000);
    const lag = Date.now() - lastSent;
    blah2.end();

    const got = tracker.received.map((l) => { try { return JSON.parse(l).timestamp; } catch (e) { return null; } });
    check('tar1090 was slow enough to overlap frames', tar1090.requests() >= 2,
      `${tar1090.requests()} tar1090 requests`);
    check(`all ${FRAMES} frames reach the tracker`, got.length === FRAMES,
      `received ${got.length} of ${FRAMES}`);
    check('every forwarded frame parses', got.every((t) => t !== null));
    check('frames do not queue behind tar1090', lag < TAR1090_DELAY_MS + 500,
      `last frame forwarded ${lag} ms after it was sent`);
    check('frames arrive in the order sent', JSON.stringify(got) === JSON.stringify(sent),
      JSON.stringify(got.map((t) => t && (t - sent[0]) / 500)));
  } finally {
    server.kill();
    tracker.server.close();
    tar1090.server.close();
    fs.unlinkSync(cfgPath);
  }

  console.log(`\n${passed} passed, ${failed} failed`);
  process.exit(failed === 0 ? 0 : 1);
}

main().catch((e) => { console.error(e); process.exit(1); });
