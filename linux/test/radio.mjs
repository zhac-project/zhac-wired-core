// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Linux hub with a Zigbee stick, a made-up one (fake_stick.py): makes a network, takes in a plug, switches it,
// hears it, comes back after a restart -- and never touches a network that is not its own.
//   node radio.mjs <zhacd>
import { spawn } from 'node:child_process';
import { chmodSync, createWriteStream, mkdtempSync, readdirSync, readFileSync, readlinkSync, rmSync, statSync, symlinkSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { fileURLToPath } from 'node:url';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf');
const root = mkdtempSync(join(tmpdir(), 'zhacd-radio-'));
let failed = 0;
const started = [];
const check = (what, ok, more = '') => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : ' ' + more}`); if (!ok) failed++; };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const until = async (fn, ms = 15000) => { for (const end = Date.now() + ms; Date.now() < end; await sleep(100)) { try { const v = await fn(); if (v) return v; } catch { /* not yet */ } } return null; };

async function stick(...args) {
  const port = join(root, `stick${started.length}`);
  const p = spawn('python3', ['-I', join(dirname(fileURLToPath(import.meta.url)), 'fake_stick.py'), port, ...args], { stdio: ['pipe', 'pipe', 'inherit'] });
  started.push(p);
  const s = { port, events: [], tell: (line) => p.stdin.write(line + '\n') };
  s.did = (key, value) => s.events.some((e) => key in e && (value === undefined || e[key] === value));
  s.clear = () => { s.events.length = 0; };
  const lines = createInterface({ input: p.stdout });
  await new Promise((r) => lines.once('line', r));
  lines.on('line', (l) => s.events.push(JSON.parse(l)));
  return s;
}

let nextPort = 22000 + Math.floor(Math.random() * 800);
class Hub {
  constructor(name, stick) { Object.assign(this, { dir: join(root, name), stick, port: nextPort++, log: join(root, name + '.log') }); }
  async call(method, path, body) {
    const r = await fetch(`http://127.0.0.1:${this.port}${path}`, { method, headers: { ...(this.token && { 'X-Api-Key': this.token }), ...(body && { 'Content-Type': 'application/json' }) },
      body: body && JSON.stringify(body), signal: AbortSignal.timeout(20000) });
    try { return await r.json(); } catch { return null; }
  }
  async start() {
    const out = createWriteStream(this.log, { flags: 'a', mode: 0o600 });   // holds the hub's token: never printed
    await new Promise((r) => out.once('open', r));
    this.over = null;
    this.stick.tell('port');
    await until(() => this.stick.did('port'), 3000);
    this.stick.events = this.stick.events.filter((e) => !e.port);
    this.p = spawn(exe, [this.dir], { env: { ...process.env, ZHAC_HTTP_PORT: String(this.port), ZHAC_RADIO: this.stick.port }, stdio: ['ignore', out, out] });
    started.push(this.p);
    this.done = new Promise((r) => this.p.once('exit', (code, sig) => { this.over = { code, sig }; r(this.over); }));
    await until(() => this.over || this.status(), 60000);
    this.password ??= Math.random().toString(36).slice(2) + 'Aa1!';
    this.token ??= (await this.call('POST', '/api/auth/setup', { password: this.password }))?.token;
    return !this.over;
  }
  stop() { this.p.kill('SIGTERM'); return this.done; }
  status() { return this.call('GET', '/api/status'); }
  async device() { const d = await this.call('GET', '/api/devices'); return (Array.isArray(d) ? d : d?.devices)?.find((v) => v.nwk < 0xFFF0); }
  ask(cmd, args) {   // over a web socket, signed in as the page does
    return new Promise((done) => {
      const ws = new WebSocket(`ws://127.0.0.1:${this.port}/ws`);
      const end = (v) => { ws.close(); done(v); };
      setTimeout(() => end(null), 5000);
      ws.onopen = () => ws.send(JSON.stringify({ id: 1, cmd: 'auth', args: { token: this.token } }));
      ws.onerror = () => end(null);
      ws.onmessage = (m) => { const j = JSON.parse(m.data); if (j.id === 1) ws.send(JSON.stringify({ id: 2, cmd, args })); if (j.id === 2) end(j); };
    });
  }
}
const text = (d) => JSON.stringify(d) ?? '';
const shows = (hub, state) => until(async () => (await hub.device())?.attrs?.state === state, 8000);

try {
  const s = await stick(), hub = new Hub('home', s);
  check('starts with an empty stick', await hub.start(), text(hub.over));
  const up = await until(async () => { const v = await hub.status(); return v.zigbee_ok && v.zigbee_channel ? v : null; }, 30000);
  check('makes a network', up && s.did('formed') && s.did('formed', up.zigbee_channel), text(await hub.status())?.match(/"radio_error":"[^"]*"/)?.[0]);
  check('without the children of the one before', s.did('fresh', true));
  check('gives it a key of its own', s.events.some((e) => e.key_set));
  check('leaves it closed', s.events.filter((e) => 'open' in e).at(-1)?.open === 0);
  check('registers its endpoints', [1, 11, 110].every((e) => s.did('endpoint', e)));

  check('opens the network', (await hub.call('POST', '/api/permit_join', { duration: 60 }))?.ok !== false && s.did('open', 60));
  const plug = await until(async () => { const d = await hub.device(); return /TRADFRI control outlet/.test(text(d)) ? d : null; }, 20000);
  check('takes the plug in and knows what it is', !!plug, text(await hub.device()).slice(0, 300));
  check('binds it', await until(() => s.did('bound', 6), 15000), text(s.events).slice(-300));
  await hub.call('POST', '/api/permit_join', { duration: 0 });
  check('closes the network again', await until(() => s.events.filter((e) => 'open' in e).at(-1)?.open === 0, 3000));

  const ieee = plug?.ieee, set = (state) => hub.call('POST', '/api/device_state', { ieee, key: 'state', value: state });
  await set('ON');
  check('switches it on', await until(() => s.did('plug', 'on'), 8000), text(s.events).slice(-200));
  check('shows it on', await shows(hub, 1), text(await hub.device()).slice(0, 600));
  s.tell('report 0');
  check('hears it switched off by hand', await shows(hub, 0));

  const odd = (await hub.ask('diagnostics.unhandled.get', {}))?.data?.entries;
  check('a frame nobody decodes was seen just now, not in 1970', odd?.length && odd.every((e) => e.age_s < 300), text(odd));

  s.tell('move');
  await sleep(500);
  await set('ON');
  check('finds it under a new address', await until(() => s.events.filter((e) => e.plug).at(-1)?.plug === 'on', 12000));

  await hub.stop();
  s.clear();
  check('starts again', await hub.start());
  check('takes its network up again', await until(async () => (await hub.status()).zigbee_ok, 20000));
  check('without making a new one', !s.did('formed') && !s.did('erased') && !s.did('changed'), text(s.events).slice(0, 300));
  check('still has the plug', /TRADFRI/.test(text(await hub.device())));
  await set('OFF');
  check('and switches it', await until(() => s.did('plug', 'off'), 8000));
  const map = await until(async () => { const m = (await hub.ask('net.map.passive'))?.data; return m?.nodes?.some((n) => n.via) ? m : null; }, 8000);
  check('draws the map: the plug it hears itself, and a device behind a router', map?.links.some((l) => l.dst === ieee) &&
    map.nodes.filter((n) => n.via).map((n) => `${n.ieee} ${n.via}`).join() === '0x0111223344556677 0x0011223344556677', text(map).slice(0, 900));

  const foreign = await stick('--network', '--other');
  await hub.stop();
  hub.stick = foreign;
  await hub.start();
  check("says so when somebody else's stick is put in", (await hub.status()).radio_error === 'stick_foreign_network' && foreign.events.length === 0, text((await hub.status()).radio_error));
  await hub.stop();
  hub.stick = await stick('--other');
  await hub.start();
  check('and when an empty one is', (await hub.status()).radio_error === 'stick_other' && hub.stick.events.length === 0, text((await hub.status()).radio_error));
  await hub.stop();
  hub.stick = s;
  await hub.start();
  check('and goes on with its own', await until(async () => (await hub.status()).zigbee_ok, 20000));

  // The computer died, the stick did not: its full backup on a new hub.
  const pw = Buffer.from('a backup password'), full = async (h, path, body, type) => fetch(`http://127.0.0.1:${h.port}/api/backup/${path}`,
    { method: 'POST', body, headers: { 'X-Api-Key': h.token, 'Content-Type': type }, signal: AbortSignal.timeout(20000) });
  const file = Buffer.from(await (await full(hub, 'full', JSON.stringify({ password: String(pw) }), 'application/json')).arrayBuffer());
  await hub.stop();
  s.clear();
  const spare = new Hub('spare', s);
  await spare.start();
  check('a new hub leaves the stick alone', (await spare.status()).radio_error === 'stick_foreign_network');
  await full(spare, 'restore', Buffer.concat([Buffer.from([pw.length, 0]), pw, file]), 'application/octet-stream');
  check('takes the full backup', (await Promise.race([spare.done, sleep(10000)]))?.code === 75);
  spare.token = hub.token;
  await spare.start();
  check("then the stick's network is its own", await until(async () => (await spare.status()).zigbee_ok, 20000) && !s.did('formed') && !s.did('erased'), text((await spare.status())?.radio_error));
  await spare.call('POST', '/api/device_state', { ieee, key: 'state', value: 'ON' });
  check('and it switches the plug', await until(() => s.did('plug', 'on'), 8000), text(s.events).slice(-200));
  await spare.stop();
  await hub.start();
  await until(async () => (await hub.status()).zigbee_ok, 20000);

  await hub.ask('device.delete', { ieee });
  check('tells the plug to leave when it is deleted', await until(() => s.did('told_to_leave'), 8000));
  check('and forgets it', await until(async () => !(await hub.device()), 8000));

  await hub.stop();
  s.clear();
  const other = new Hub('other', s);
  check('another hub starts on that stick', await other.start());
  const no = await other.status();
  check('and refuses it', no.radio_error === 'stick_foreign_network' && !no.zigbee_ok, text(no.radio_error));
  check('without touching anything', s.events.length === 0, text(s.events).slice(0, 300));
  await other.ask('zigbee.reset');
  check('until its owner resets the network', (await Promise.race([other.done, sleep(8000)]))?.code === 75);
  await other.start();
  check('then it makes its own', await until(async () => (await other.status()).zigbee_ok && s.did('erased') && s.did('formed'), 30000));
  await other.stop();
  await hub.start();
  check('and the first hub leaves that one alone', (await hub.status()).radio_error === 'stick_foreign_network');
  await hub.stop();

  await other.start();
  await until(async () => (await other.status()).zigbee_ok, 20000);
  await other.stop();
  s.tell('wipe');
  s.clear();
  await other.start();
  check('says so when its stick has lost the network', (await other.status()).radio_error === 'stick_empty' && s.events.length === 0, text((await other.status()).radio_error));
  await other.stop();

  const z = await stick('--network'), late = new Hub('late', z);
  await late.start();
  check('a stick from another system is left alone', (await late.status()).radio_error === 'stick_foreign_network' && z.events.length === 0, text(z.events));
  z.tell('die');
  await sleep(300);
  rmSync(z.port);
  await sleep(1000);
  const used = await stick('--used');
  symlinkSync(readlinkSync(used.port), z.port);
  check('and starts again when another is put in its place', (await Promise.race([late.done, sleep(15000)]))?.code === 75);
  late.stick = used;
  await late.start();
  check('leaves a stick alone when only a mark of the other system is left', (await late.status()).radio_error === 'stick_foreign_network' && used.events.length === 0, text(used.events));
  await late.stop();

  if (process.getuid()) {   // root can write everywhere
    const files = () => readdirSync(late.dir).map((f) => join(late.dir, f)).filter((f) => statSync(f).isFile());
    for (const f of files()) chmodSync(f, 0o400);
    chmodSync(late.dir, 0o500);
    late.stick = await stick();
    await late.start();
    await until(async () => (await late.status()).radio_error, 20000);
    check('makes no network it could not remember', !late.stick.did('formed') && !late.stick.did('erased') && (await late.status()).radio_error === 'radio_init_failed', text(late.stick.events).slice(0, 300));
    await late.stop();
    chmodSync(late.dir, 0o700);
  }

  const old = new Hub('old', await stick('--product=0'));
  await old.start();
  check('refuses firmware that is too old', (await old.status()).radio_error === 'stick_firmware' && old.stick.events.length === 0);
  await old.stop();

  const t = await stick('--product=2'), pulled = new Hub('pulled', t);   // Z-Stack 3.0.x
  await pulled.start();
  await until(async () => (await pulled.status()).zigbee_ok, 30000);
  await pulled.call('POST', '/api/permit_join', { duration: 60 });
  await until(async () => /TRADFRI/.test(text(await pulled.device())));
  t.tell('vanish');
  await pulled.call('POST', '/api/device_state', { ieee: (await pulled.device())?.ieee, key: 'state', value: 'ON' });
  check('sees that a device does not answer', await until(() => /nobody answered for its address/.test(readFileSync(pulled.log, 'latin1')), 15000));
  t.tell('freeze');
  check('notices that the stick hangs', await until(async () => (await pulled.status()).zigbee_ok === false, 25000));
  await pulled.stop();

  const u = await stick();
  pulled.stick = u;
  rmSync(pulled.dir, { recursive: true });
  delete pulled.password;
  delete pulled.token;
  await pulled.start();
  await until(async () => (await pulled.status()).zigbee_ok, 30000);
  u.tell('die');
  check('notices the stick is gone', await until(async () => (await pulled.status()).zigbee_ok === false, 10000));
  check('and keeps running', !pulled.over && !!(await pulled.status()));
  await pulled.stop();

  const q = await stick('--silent'), mute = new Hub('mute', q);
  check('starts with a stick that says nothing', await mute.start());
  check('and says so', await until(async () => (await mute.status()).radio_error === 'stick_silent', 5000), text((await mute.status())?.radio_error));
} finally {
  for (const p of started) p.kill('SIGKILL');
  if (process.env.KEEP) console.log(root); else rmSync(root, { recursive: true });
}
console.log(failed ? `${failed} FAILED` : 'all passed');
process.exit(failed ? 1 : 0);
