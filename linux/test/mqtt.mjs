// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Linux hub and an MQTT broker, a made-up one in this program: announces the plug to Home Assistant, publishes its
// state, switches it on a command, starts a rule on a message -- and shrugs off what a broker should never deliver.
//   node mqtt.mjs <zhacd> [how many odd messages, 1500] [the number an earlier run printed, for the same ones]
import { spawn } from 'node:child_process';
import { mkdtempSync, openSync, rmSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { fileURLToPath } from 'node:url';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), count = Number(process.argv[3] ?? 1500), seed = Number(process.argv[4] ?? Date.now() % 1e6);
const here = dirname(fileURLToPath(import.meta.url)), root = mkdtempSync(join(tmpdir(), 'zhacd-mqtt-')), port = 20000 + Math.floor(Math.random() * 12000);
let failed = 0;
const check = (what, ok, more = '') => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : ' ' + more}`); if (!ok) failed++; };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const until = async (fn, ms = 15000) => { for (const end = Date.now() + ms; Date.now() < end; await sleep(50)) { try { const v = await fn(); if (v) return v; } catch { /* not yet */ } } return null; };

// ── the broker: one client, QoS 0 out ──
const topics = new Map(), asked = [];   // topic -> its last text; what the hub subscribed to
let client, connects = 0;
const packet = (type, body) => { const len = []; let n = body.length; do { len.push((n % 128) | (n > 127 ? 128 : 0)); n = n >> 7; } while (n); return Buffer.concat([Buffer.from([type, ...len]), body]); };
const str = (s) => { const b = Buffer.from(s); return Buffer.concat([Buffer.from([b.length >> 8, b.length & 255]), b]); };
const publish = (topic, payload) => client?.write(packet(0x30, Buffer.concat([str(topic), Buffer.from(payload)])));
const broker = createServer((s) => {
  let b = Buffer.alloc(0);
  s.on('error', () => {});
  s.on('data', (d) => {
    b = Buffer.concat([b, d]);
    for (;;) {
      let n = 0, at = 1;
      do { if (at >= b.length) return; n += (b[at] & 127) << 7 * (at - 1); } while (b[at++] & 128);
      if (b.length < at + n) return;
      const type = b[0] >> 4, qos = b[0] >> 1 & 3, p = b.subarray(at, at + n);
      b = b.subarray(at + n);
      if (type === 1) { client = s; connects++; s.write(packet(0x20, Buffer.from([0, 0]))); }
      if (type === 3) { const t = p.readUInt16BE(0); topics.set(p.toString('utf8', 2, 2 + t), p.toString('utf8', 2 + t + (qos ? 2 : 0))); if (qos) s.write(packet(0x40, p.subarray(2 + t, 4 + t))); }
      if (type === 8) { asked.push(p.toString('utf8', 4, 4 + p.readUInt16BE(2))); s.write(packet(0x90, Buffer.from([p[0], p[1], 0]))); }
      if (type === 12) s.write(packet(0xD0, Buffer.alloc(0)));
    }
  });
});
await new Promise((r) => broker.listen(0, '127.0.0.1', r));

const events = [];
const stick = spawn('python3', ['-I', join(here, 'fake_stick.py'), join(root, 'stick')], { stdio: ['pipe', 'pipe', 'inherit'] });
createInterface({ input: stick.stdout }).on('line', (l) => { if (l[0] === '{') events.push(JSON.parse(l)); });
await sleep(600);
const log = openSync(join(root, 'log'), 'a', 0o600);   // holds the token: never printed
const hub = spawn(exe, [join(root, 'data')], { env: { ...process.env, ZHAC_HTTP_PORT: String(port), ZHAC_RADIO: join(root, 'stick') }, stdio: ['ignore', log, log] });
let over, token;
hub.once('exit', (code, sig) => { over = code ?? sig; });
const call = async (method, path, body) => (await fetch(`http://127.0.0.1:${port}${path}`, { method, headers: { ...(token && { 'X-Api-Key': token }), 'Content-Type': 'application/json' }, body: body && JSON.stringify(body), signal: AbortSignal.timeout(10000) })).json();
const plugged = (state) => until(() => events.filter((e) => e.plug).at(-1)?.plug === state, 8000);

try {
  await until(() => over !== undefined || call('GET', '/api/status'), 60000);
  token = (await call('POST', '/api/auth/setup', { password: Math.random().toString(36).slice(2) + 'Aa1!' })).token;
  await until(async () => (await call('GET', '/api/status')).zigbee_ok, 40000);
  await call('POST', '/api/permit_join', { duration: 60 });
  const plug = await until(async () => { const v = await call('GET', '/api/devices'); return (v.devices ?? v).find((d) => d.nwk < 0xFFF0 && JSON.stringify(d).includes('TRADFRI')); }, 40000);
  const id = BigInt(plug.ieee).toString(16).toUpperCase().padStart(16, '0');

  await call('POST', '/api/settings', { broker_url: `mqtt://127.0.0.1:${broker.address().port}`, mqtt_enabled: true, mqtt_root_topic: 'home', ha_discovery: true });
  check('connects to the broker', await until(() => connects, 20000));
  check('listens to its own topics', await until(() => asked.includes('home/#')), asked.join(' '));
  check('says that it is there', await until(() => topics.get('home/availability') === 'online'));
  check('announces the plug to Home Assistant', await until(() => [...topics.keys()].some((t) => /\/config$/.test(t) && t.includes(id) || t.toUpperCase().includes(id) && /config$/i.test(t))), [...topics.keys()].slice(0, 6).join(' '));
  publish(`home/devices/${id}/state/set`, 'ON');
  check('switches it on a command', await plugged('on'));
  publish(`home/devices/${id}/set`, '{"state":"OFF"}');
  check('and off with a JSON one', await plugged('off'));
  stick.stdin.write('report 1\n');
  check('publishes what it hears', await until(() => [...topics].some(([t, v]) => t.toUpperCase().includes(id) && /state/.test(t) && /^(1|ON|"ON"|true)$|"state":\s*("ON"|1|true)/i.test(v))), JSON.stringify([...topics].filter(([t]) => t.toUpperCase().includes(id) && !/config/.test(t))).slice(0, 300));
  await call('POST', '/api/rules', { name: 'm', dsl: 'ON Mqtt#home/bell DO publish home/answer %value% ENDON' });
  publish('home/bell', 'ring');
  check('starts a rule on a message', await until(() => [...topics].some(([t, v]) => t === 'home/answer' && v === 'ring')));

  let a = seed;   // mulberry32
  const random = () => { a = (a + 0x6D2B79F5) | 0; let t = Math.imul(a ^ (a >>> 15), 1 | a); t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t; return ((t ^ (t >>> 14)) >>> 0) / 2 ** 32; };
  const one = (l) => l[Math.floor(random() * l.length)], KEYS = ['state', 'power_on_behavior', 'x'.repeat(40), 'ї', '', 'state/left', '_raw', '..'];
  const PATHS = [() => `home/devices/${id}/${one(KEYS)}/set`, () => `home/devices/${id}/set`, () => `home/devices/${one([id.toLowerCase(), '0x' + id, id.slice(1), id + '0', 'FFFFFFFFFFFFFFFF', ''])}/${one(KEYS)}/set`, () => 'home/' + one(['bell', '', 'a/'.repeat(60), 'x'.repeat(300), 'bridge/state', 'devices']), () => one(['homeassistant/status', 'home', 'other/x', '/', 'home/devices/' + id])];
  const TEXTS = ['ON', 'toggle', 'online', '', ' ', '0', '-1e400', 'null', '{}', '{"state":"ON"}', '{"state":', '{"state":{"a":[1,2,{"b":null}]}}', '{"":1}', `{"${'k'.repeat(90)}":1}`, '{"state":"' + '\\u0000'.repeat(40) + '"}', '['.repeat(900), '{"a":'.repeat(300) + '1' + '}'.repeat(300), 'x'.repeat(1022), 'x'.repeat(1023), 'x'.repeat(1024), '"'.repeat(600), '\\'.repeat(511), 'я'.repeat(511), 'y'.repeat(4500), 'z'.repeat(9000), Buffer.from([0, 255, 192, 128, 10])];
  for (let i = 0; i < count && over === undefined; i++) { publish(one(PATHS)(), one(TEXTS)); if (i % 8 === 0) await sleep(10); }
  await sleep(2000);
  check(`goes on after ${count} odd messages (${seed})`, over === undefined, String(over));
  publish(`home/devices/${id}/state/set`, 'OFF');
  await plugged('off');
  publish(`home/devices/${id}/state/set`, 'ON');
  check('and still takes commands', await plugged('on'), JSON.stringify(events.slice(-3)));
  const before = connects;
  client.destroy();
  check('comes back when the broker was away', await until(() => connects > before, 30000), String(connects));
} catch (e) { check('no surprise', false, `${over ?? ''} ${e.stack}`); }
finally { hub.kill('SIGKILL'); stick.kill(); if (process.env.KEEP) console.log(root); else rmSync(root, { recursive: true }); }
process.exit(failed ? 1 : 0);
