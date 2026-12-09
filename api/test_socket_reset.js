// Test that a reset connection on a data port does not crash the API.
//
// blah2 writes its frames into five TCP ports (map, detection, timestamp,
// timing, iqdata). A peer that dies abruptly resets its connection, which
// Node reports as an 'error' event on the socket. With no 'error' listener
// that event is thrown, and the whole API process exits. Here each port gets a
// connection that sends a partial frame and is then reset, and the API must
// still be serving afterwards.
//
// Run with: node test_socket_reset.js

const fs = require('fs');
const http = require('http');
const net = require('net');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

// must be 3000: the stash modules self-poll the API on a hardcoded port 3000
const API_PORT = 3000;
const PORTS = { map: 33130, detection: 33131, timestamp: 33133, timing: 33134, iqdata: 33135 };

let passed = 0;
let failed = 0;
function check(name, cond, detail) {
  if (cond) { passed++; console.log(`  PASS: ${name}`); }
  else { failed++; console.error(`  FAIL: ${name}${detail ? `  <- ${detail}` : ''}`); }
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function apiUp() {
  return new Promise((resolve) => {
    http.get(`http://127.0.0.1:${API_PORT}/api/timing`, (res) => { res.resume(); resolve(true); })
      .on('error', () => resolve(false));
  });
}

async function waitForServer(timeoutMs) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) { if (await apiUp()) return true; await sleep(200); }
  return false;
}

function resetConnection(port) {
  return new Promise((resolve) => {
    const s = net.createConnection(port, '127.0.0.1', () => {
      s.write('{"partial":', () => setTimeout(() => { s.resetAndDestroy(); resolve(); }, 50));
    });
    s.on('error', () => resolve());
  });
}

async function main() {
  const cfg = `
network:
  ip: '127.0.0.1'
  ports:
    api: ${API_PORT}
    map: ${PORTS.map}
    detection: ${PORTS.detection}
    track: 33132
    timestamp: ${PORTS.timestamp}
    timing: ${PORTS.timing}
    iqdata: ${PORTS.iqdata}
  tracker_forward:
    enabled: false
capture:
  fc: 213000000
  device:
    gainReduction: [20, 20]
    lnaState: 1
truth:
  adsb:
    enabled: false
    tar1090: ''
    adsb2dd: ''
location:
  rx: {latitude: 0, longitude: 0, altitude: 0}
  tx: {latitude: 0, longitude: 0, altitude: 0}
`;
  const cfgPath = path.join(os.tmpdir(), `test_socket_reset_${process.pid}.yml`);
  fs.writeFileSync(cfgPath, cfg);
  const server = spawn('node', ['server.js', cfgPath], { cwd: __dirname, stdio: ['ignore', 'pipe', 'pipe'] });
  let exited = null;
  server.on('exit', (code, signal) => { exited = { code, signal }; });
  let stderr = '';
  server.stderr.on('data', (d) => { stderr += d; });

  try {
    check('server.js comes up', await waitForServer(10000));
    console.log('reset connections on every data port:');
    for (const [name, port] of Object.entries(PORTS)) {
      await resetConnection(port);
      await sleep(300);
      check(`API survives a reset on the ${name} port`, exited === null && await apiUp(),
        exited ? `exited ${JSON.stringify(exited)}: ${stderr.split('\n').find((l) => /Error|ECONNRESET/.test(l)) || ''}` : 'not answering');
      if (exited) break;
    }
  } finally {
    server.kill();
    fs.unlinkSync(cfgPath);
  }
  console.log(`\n${passed} passed, ${failed} failed`);
  process.exit(failed === 0 ? 0 : 1);
}

main().catch((e) => { console.error(e); process.exit(1); });
