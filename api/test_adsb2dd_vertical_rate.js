// Test that /api/adsb2dd uses an aircraft's vertical rate in its Doppler.
//
// verticalRate() prefers geom_rate and falls back to baro_rate, but neither
// ADS-B source supplies geom_rate, and the /api/adsb2dd path used to copy only
// geom_rate into the records it extrapolates. Every aircraft there was treated
// as level, which put the truth overlay's Doppler several Hz out for a
// climbing aircraft (3.9 Hz for one at 2816 fpm on owl-ded9). Here tar1090
// serves one climbing aircraft with baro_rate only, and the Doppler the API
// serves must be the one that includes the climb.
//
// Run with: node test_adsb2dd_vertical_rate.js

const fs = require('fs');
const http = require('http');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');
const { extrapolateAdsbData, stampPositionTimes } = require('./lib/extrapolation');

// must be 3000: the stash modules self-poll the API on a hardcoded port 3000
const API_PORT = 3000;
const TAR1090_PORT = 33044;
const FC = 213000000;
const RX = { lat: 42.2415, lon: -72.6484, alt: 619 };
const TX = { lat: 42.3000, lon: -72.6000, alt: 400 };

let passed = 0;
let failed = 0;
function check(name, cond, detail) {
  if (cond) { passed++; console.log(`  PASS: ${name}`); }
  else { failed++; console.error(`  FAIL: ${name}${detail ? `  <- ${detail}` : ''}`); }
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function getJson(url) {
  return new Promise((resolve, reject) => {
    http.get(url, (res) => {
      let body = '';
      res.on('data', (c) => { body += c; });
      res.on('end', () => { try { resolve(JSON.parse(body)); } catch (e) { reject(e); } });
    }).on('error', reject);
  });
}

async function main() {
  const now = Date.now() / 1000;
  const payload = {
    now,
    aircraft: [{
      hex: 'abc123', flight: 'TEST1', lat: 42.39, lon: -73.0, alt_baro: 9000,
      gs: 340, track: 80, baro_rate: 2816, seen_pos: 0,
    }],
  };
  const tar1090 = http.createServer((req, res) => {
    res.setHeader('Content-Type', 'application/json');
    res.end(JSON.stringify(payload));
  });
  await new Promise((r) => tar1090.listen(TAR1090_PORT, '127.0.0.1', r));

  const cfg = `
network:
  ip: '127.0.0.1'
  ports: {api: ${API_PORT}, map: 33040, detection: 33041, track: 33042, timestamp: 34040, timing: 34041, iqdata: 34042}
  tracker_forward: {enabled: false}
capture:
  fc: ${FC}
  device: {gainReduction: [20, 20], lnaState: 1}
truth:
  adsb: {enabled: true, tar1090: '127.0.0.1:${TAR1090_PORT}', adsb2dd: '', delay_tolerance: 2.0, doppler_tolerance: 5.0}
location:
  rx: {latitude: ${RX.lat}, longitude: ${RX.lon}, altitude: ${RX.alt}}
  tx: {latitude: ${TX.lat}, longitude: ${TX.lon}, altitude: ${TX.alt}}
`;
  const cfgPath = path.join(os.tmpdir(), `test_adsb2dd_vrate_${process.pid}.yml`);
  fs.writeFileSync(cfgPath, cfg);
  const server = spawn('node', ['server.js', cfgPath], { cwd: __dirname, stdio: ['ignore', 'pipe', 'pipe'] });
  server.stderr.on('data', (d) => process.stderr.write(`[server] ${d}`));

  try {
    let served = null;
    const tsMs = Math.round(now * 1000);
    for (let i = 0; i < 50 && !served; i++) {
      try { served = await getJson(`http://127.0.0.1:${API_PORT}/api/adsb2dd?detection_ts=${tsMs}`); }
      catch (e) { await sleep(200); }
    }
    console.log('/api/adsb2dd vertical rate:');
    const got = served && served.abc123 && served.abc123.doppler;
    check('the climbing aircraft is served with a Doppler', typeof got === 'number', JSON.stringify(served));

    const ac = stampPositionTimes(payload, now)[0];
    const level = extrapolateAdsbData({ abc123: { ...ac, baro_rate: undefined } }, now, RX, TX, FC).abc123.doppler;
    const climbing = extrapolateAdsbData({ abc123: ac }, now, RX, TX, FC).abc123.doppler;
    check('the climb moves the Doppler enough to matter', Math.abs(climbing - level) > 1,
      `level ${level.toFixed(2)} Hz, climbing ${climbing.toFixed(2)} Hz`);
    check('the served Doppler includes the climb', typeof got === 'number' && Math.abs(got - climbing) < 0.01,
      `served ${got}, level ${level.toFixed(2)}, climbing ${climbing.toFixed(2)}`);
  } finally {
    server.kill();
    tar1090.close();
    fs.unlinkSync(cfgPath);
  }
  console.log(`\n${passed} passed, ${failed} failed`);
  process.exit(failed === 0 ? 0 : 1);
}

main().catch((e) => { console.error(e); process.exit(1); });
