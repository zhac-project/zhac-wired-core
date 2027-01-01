// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Frames no sane device sends, from devices whose converters read formats of their own (Tuya's data points, Aqara's packed
// attribute, Hue's gradient, schedules): lengths that lie, unknown types, cut ends. The hub must go on and still hear the
// device. Most use with a program built by SANITIZE=address,undefined (../CMakeLists.txt).
//   node frames.mjs <zhacd> [how many per device, 1500] [the number an earlier run printed, for the same frames]
import { spawn } from 'node:child_process';
import { mkdtempSync, openSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const ports = 24000 + Math.floor(Math.random() * 800);
const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), count = Number(process.argv[3] ?? 1500), seed = Number(process.argv[4] ?? Date.now() % 1e6);
const here = dirname(fileURLToPath(import.meta.url)), root = mkdtempSync(join(tmpdir(), 'zhacd-frames-'));
const TUYA = [0xEF00], LUMI = [0, 0xFCC0, 0xFCC0, 2, 6, 0x0C, 0x12, 0x101, 0x201];   // what each mostly speaks on
const DEVICES = [['IKEA of Sweden,TRADFRI control outlet', [6, 8]], ['_TZE200_mja3fuja,TS0601', TUYA], ['_TZE204_aoclfnxz,TS0601', TUYA], ['_TZE200_c88teujp,TS0601', TUYA], ['_TZE200_cowvfni3,TS0601', TUYA],
  ['LUMI,lumi.sensor_motion.aq2', LUMI], ['LUMI,lumi.airrtc.agl001', LUMI], ['LUMI,lumi.sensor_cube.aqgl01', LUMI], ['LUMI,lumi.lock.acn02', LUMI], ['_TZ3000_okaz9tjs,TS011F', [6, 0x702, 0x0B04, 0xE000, 0xE001]],
  ['_TZ3290_7v1k4vufotpowp9z,TS1201', [0xE004, 0xED00]], ['Philips,RWL021', [0xFC00, 6, 8]], ['Philips,LCT015', [6, 8, 0x300, 0xFC03]], ['SONOFF,TRVZB', [0x201, 0xFC11, 1]], ['Yale,YRD226/246 TSDB', [0x101, 1]], ['LiXee,ZLinky_TIC', [0xFF66, 0x702, 0x0B04, 0x0B01]]];
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const until = async (fn, ms) => { for (const end = Date.now() + ms; Date.now() < end; await sleep(100)) { try { const v = await fn(); if (v) return v; } catch { /* not yet */ } } return null; };

function frames(a, own_clusters) {   // mulberry32
  const random = () => { a = (a + 0x6D2B79F5) | 0; let t = Math.imul(a ^ (a >>> 15), 1 | a); t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t; return ((t ^ (t >>> 14)) >>> 0) / 2 ** 32; };
  const below = (n) => Math.floor(random() * n), one = (l) => l[below(l.length)], byte = () => random() < 0.3 ? one([0, 1, 0x7F, 0x80, 0xFE, 0xFF]) : below(256), bytes = (n) => Array.from({ length: n }, byte), u16 = (v) => [v & 255, v >> 8 & 255];
  const SIZE = { 0x08: 1, 0x10: 1, 0x18: 1, 0x19: 2, 0x1B: 4, 0x20: 1, 0x21: 2, 0x22: 3, 0x23: 4, 0x24: 5, 0x25: 6, 0x26: 7, 0x27: 8, 0x28: 1, 0x29: 2, 0x2A: 3, 0x2B: 4, 0x2F: 8, 0x30: 1, 0x31: 2, 0x38: 2, 0x39: 4, 0x3A: 8, 0xE0: 4, 0xE1: 4, 0xE2: 4, 0xE8: 2, 0xF0: 8, 0xF1: 16 };
  const types = [...Object.keys(SIZE).map(Number), 0x41, 0x42, 0x41, 0x42, 0x43, 0x44, 0x48, 0x4C, 0x50, 0x51, 0x00, 0xFF, 0x77];
  const typed = (deep = 0) => {
    const t = one(types);
    if (SIZE[t]) return [t, ...bytes(SIZE[t])];
    const body = random() < 0.5 && deep < 3 ? Array.from({ length: below(8) }, () => [byte(), ...typed(deep + 1)]).flat() : bytes(below(40)), lie = random() < 0.25 ? byte() : body.length;
    if (t === 0x41 || t === 0x42) return [t, lie, ...body];
    if (t === 0x43 || t === 0x44) return [t, ...u16(random() < 0.25 ? below(65536) : body.length), ...body];
    return [t, ...(t === 0x4C ? [] : [one(types)]), ...u16(random() < 0.3 ? below(65536) : below(4)), ...body];
  };
  const ATTR = [0, 1, 2, 4, 5, 7, 8, 0x20, 0x21, 0x55, 0xF7, 0x0114, 0x0271, 0x0276, 0x027C, 0x0505, 0x4000, 0x4003, 0x6000, 0x8001, 0x8002, 0xD003, 0xE001, 0xFF01, 0xFF02, 0xFFF1, 0xFFF2];
  const CLUSTER = [0, 1, 3, 4, 5, 6, 8, 9, 0x0A, 0x0C, 0x12, 0x19, 0x20, 0x101, 0x102, 0x201, 0x202, 0x204, 0x300, 0x400, 0x402, 0x405, 0x406, 0x500, 0x502, 0x702, 0x0B01, 0x0B04, 0xE000, 0xE001, 0xE004, 0xED00, 0xEF00, 0xFC00, 0xFC03, 0xFC11, 0xFC80, 0xFCC0, 0xFF66];
  const point = () => { const d = bytes(one([1, 1, 2, 4, 4, 8, below(64)])); return [random() < 0.7 ? 1 + below(40) : byte(), one([0, 1, 2, 3, 4, 5, 9]), ...(random() < 0.15 ? bytes(2) : [0, d.length]), ...d]; };
  // What devices answer about the network, and announce, as the stick hands it on (ZDO, AF): some start like a real one
  const ZDO = [0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x88, 0x8A, 0xA1, 0xA2, 0xB0, 0xB1, 0xB2, 0xB4, 0xB6, 0xC0, 0xC1, 0xC4, 0xC9, 0xCA, 0xFF];
  const zdo = () => { const af = random() < 0.2; return `mt ${af ? '44' : '45'} ${(af ? one([0x80, 0x81, 0x82]) : one(ZDO)).toString(16)} ${Buffer.from([...(random() < 0.5 ? [...u16(one([0, 0x1234, 0xFFFF, below(65536)])), 0, ...u16(below(65536)), one([0, 1, 3, 255])] : []), ...bytes(below(one([4, 30, 240])))].slice(0, 250)).toString('hex') || '00'}`; };
  const next = () => {
    const cluster = one(random() < 0.8 ? own_clusters : CLUSTER), maker = random() < 0.3 ? u16(one([0x115F, 0x100B, 0x1002, 0x1286, 0x1209])) : null, tuya = cluster === 0xEF00 && random() < 0.8, own = tuya || random() < 0.35;
    const cmd = tuya ? one([1, 2, 5, 6, 0x0B, 0x10, 0x11, 0x24, 0x25]) : own ? one([0, 1, 2, 3, 4, 5, 6, 7, 8, 0x0A, 0x20, 0x21, 0x40, 0xFD, byte()]) : one([0x0A, 0x0A, 0x0A, 1, 1, 4, 7, 9, 0x0B, 0x0D, 0x16, 0, 2, 6, byte()]);
    let body = tuya ? [0, byte(), ...Array.from({ length: 1 + below(3) }, point).flat()] : own ? bytes(below(50))
      : cmd === 0x0A ? Array.from({ length: 1 + below(4) }, () => [...u16(one(ATTR)), ...typed()]).flat() : cmd === 1 ? Array.from({ length: 1 + below(4) }, () => [...u16(one(ATTR)), 0, ...typed()]).flat() : bytes(below(30));
    if (random() < 0.15) body = body.slice(0, below(body.length + 1));
    return [cluster, [(own ? 1 : 0) | (maker ? 4 : 0) | (random() < 0.5 ? 0x18 : 8), ...(maker ?? []), byte(), cmd, ...body].slice(0, 200)];
  };
  return { next, zdo };
}

let shown = 0;
async function one(k) {
  const dir = join(root, `${k}`), port = ports + k, log = openSync(`${dir}.log`, 'a', 0o600), last = [];   // the log holds the token: never printed
  const stick = spawn('python3', ['-I', join(here, 'fake_stick.py'), `${dir}.stick`, `--is=${DEVICES[k][0]}`], { stdio: ['pipe', 'ignore', 'inherit'] });
  await sleep(700);
  const hub = spawn(exe, [dir], { env: { ...process.env, ZHAC_HTTP_PORT: String(port), ZHAC_RADIO: `${dir}.stick` }, stdio: ['ignore', log, log] });
  let over, token;
  hub.once('exit', (code, sig) => { over = code ?? sig; });
  const call = async (method, path, body) => (await fetch(`http://127.0.0.1:${port}${path}`, { method, headers: { ...(token && { 'X-Api-Key': token }), 'Content-Type': 'application/json' }, body: body && JSON.stringify(body), signal: AbortSignal.timeout(10000) })).json();
  const plug = async () => { const v = await call('GET', '/api/devices'); return (v.devices ?? v).find((d) => d.nwk < 0xFFF0); };
  const say = (line) => { last.push(line); stick.stdin.write(line + '\n'); };
  const hex = (b) => Buffer.from(b).toString('hex') || '00';
  try {
    if (!await until(async () => over !== undefined || await call('GET', '/api/status'), 60000) || over !== undefined) return `does not start: ${over}`;
    token = (await call('POST', '/api/auth/setup', { password: Math.random().toString(36).slice(2) + 'Aa1!' })).token;
    await until(async () => (await call('GET', '/api/status')).zigbee_ok, 40000);
    await call('POST', '/api/permit_join', { duration: 60 });
    const model = DEVICES[k][0].split(',')[1];
    if (!await until(async () => JSON.stringify(await plug() ?? '').includes(model), 40000)) return 'never joined under its name';
    const { next, zdo } = frames(seed * 64 + k, DEVICES[k][1]);
    for (let i = 0; i < count && over === undefined; i++) { const [cluster, zcl] = next(); say(`zcl ${cluster} ${hex(zcl)}`); await sleep(i % 8 ? 0 : 12); }
    await sleep(1000);
    if (over !== undefined) return `ended with ${over}; the last frames: ${last.slice(-6).join(' | ')}`;
    const values = Object.keys((await plug())?.attrs ?? {}).length;
    shown += values;
    if (!k) say('report 1');   // and an ordinary one, from a plug that is a plug
    if (!k && !await until(async () => (await plug()).attrs.state === 1, 10000)) return 'is not heard any more';
    for (let i = 0; i < count / 2 && over === undefined; i++) { say(zdo()); if (i % 8 === 0) await sleep(12); }
    await sleep(1000);
    return over === undefined && await until(() => call('GET', '/api/devices'), 10000) ? '' : `ended with ${over} on what devices say about the network; the last: ${last.slice(-6).join(' | ')}`;
  } catch (e) { return `${over ?? ''} ${e.message}; the last frames: ${last.slice(-4).join(' | ')}`; }
  finally { hub.kill('SIGKILL'); stick.kill(); }
}

let failed = 0, k = 0;
console.log(`     ${DEVICES.length} devices, ${count} frames each, frames ${seed}`);
await Promise.all(Array.from({ length: 4 }, async () => { while (k < DEVICES.length) { const i = k++, bad = await one(i); if (bad) failed++; console.log(`${bad ? 'FAIL' : 'ok  '} ${DEVICES[i][0]} ${bad}`); } }));
if (shown < count / 10) { failed++; console.log(`FAIL only ${shown} values from all of them: do the frames reach the converters?`); }
if (process.env.KEEP) console.log(root); else rmSync(root, { recursive: true });
process.exit(failed ? 1 : 0);
