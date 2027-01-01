// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Every command and route gets the arguments its handler reads, with right and with nonsensical values: the hub may
// refuse them all, it must go on. Most use with a program built by SANITIZE=address,undefined (../CMakeLists.txt).
//   node nonsense.mjs <zhacd> [how many each, 40] [the number an earlier run printed, for the same values]
// Some commands call out: run it without a network.
import { spawn } from 'node:child_process';
import { mkdtempSync, openSync, readdirSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url)), src = join(here, '../../main'), root = mkdtempSync(join(tmpdir(), 'zhacd-nonsense-'));
const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), each = Number(process.argv[3] ?? 40), seed = Number(process.argv[4] ?? Date.now() % 1e6);
let a = seed;   // mulberry32
const random = () => { a = (a + 0x6D2B79F5) | 0; let t = Math.imul(a ^ (a >>> 15), 1 | a); t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t; return ((t ^ (t >>> 14)) >>> 0) / 2 ** 32; };
const one = (list) => list[Math.floor(random() * list.length)];
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const until = async (fn, ms) => { for (const end = Date.now() + ms; Date.now() < end; await sleep(100)) { try { const v = await fn(); if (v) return v; } catch { /* not yet */ } } return null; };

// ── what there is to call, from the contract and the sources ──
const api = JSON.parse(readFileSync(join(here, '../../api/api.json'), 'utf8')), ws = readFileSync(join(src, 'ws_bridge.cpp'), 'utf8');
const files = readdirSync(src).filter((f) => f.endsWith('.cpp')).map((f) => readFileSync(join(src, f), 'utf8'));
const names = (text) => [...new Set([...text.matchAll(/\["([a-z_0-9]+)"\]/g)].map((m) => m[1]))];
const keysOf = (cmd) => { const fn = ws.match(new RegExp(`"${cmd.replaceAll('.', '\\.')}"\\)[^{\\n]*\\{ *(\\w+)\\(`))?.[1], at = fn ? ws.search(new RegExp(`^(static )?void ${fn}\\([^;]*?\\{`, 'm')) : -1; return at < 0 ? [] : names(ws.slice(at, ws.indexOf('\n}', at))); };
// Not these: sign-in locks this computer out, and a wanted crash is no finding.
const commands = api.ws_commands.map((c) => c.name).filter((c) => !/^(auth|debug\.crash)$/.test(c)).map((name) => ({ name, keys: keysOf(name) }));
const routes = api.rest.filter((r) => !/auth|token|^\/ws|^\/\*/.test(r.path)).map((r) => ({ ...r, keys: names(files.find((f) => f.includes(`"${r.path}"`)) ?? '') }));
const ends = /restart|reboot|reset|erase|factory|delete|token|disconnect|import|password/;   // these last: the others need what they take away

// ── values ──
const good = { ieee: [], id: [1, 1, 0], name: ['r1', 's1', 'g1'], key: ['state'], value: ['ON', 'OFF', 1], dsl: ['ON A#b="c" DO publish a b ENDON', 'ON A#b DO'], src: ['return 1', 'zhac.log(1'], enabled: [true, false], endpoint: [1], cluster: [6], duration: [0, 60], url: ['http://127.0.0.1:9/x', 'https://127.0.0.1/x'] };
const odd = [null, true, false, 0, -1, 1, 7, 255, 256, 65535, 65536, 2 ** 31, 2 ** 32, -(2 ** 31) - 1, 2 ** 53, 1.5, -1e308, 1e-300, '', ' ', 'x', '0', '-1', '99999999999999999999', 'NaN', 'state', '0x00124b0000000001', 'ї'.repeat(24), 'я'.repeat(33), '\u0000a', '😀'.repeat(16), '%s%n%x', '"\\', '../../etc/x', 'a'.repeat(31), 'a'.repeat(32), 'a'.repeat(64), 'a'.repeat(300), 'a'.repeat(5000), [], {}, [[[[[[1]]]]]], [null], [1, 'x', {}], { a: { b: 1 } }];
const WORDS = ['ON', 'ON', 'IF', 'FOR', 'AND', 'OR', 'DO', 'DO', 'ENDON', 'ENDON', ';', ';', 'Home#mode="away"', 'Event#go', 'Event#*/go', 'Event#a/go="1"', 'Time#Cron="*/5 0-23/2 1,2,31 * 1-5"', 'Time#Cron="60 99 * * *"', 'Time#Cron=', 'Time#Sunrise-30', 'Time#Sunset+1h', 'Time#Sunset..Sunrise', 'Time#08:00..25:61', 'Time#',
  'System#Boot', 'Offline#plug', 'Mqtt#a/+/b="1"', 'Mqtt#', 'plug#state="ON"', 'plug#state', 'plug#temperature>21.5', 'plug#x<=-1e9', '#', '=', '==', '!=', '>=', '<', '"', "'", '(', ')', '%value%', '%value%*2+(1', '%value%/0', '(%value%-1)*-3.5e2', '10s', '999999999h', '-1m', '0', '1e400', 'publish', 'publish a/b', 'event go', 'log hi', 'hub.event * go',
  'zigbee.set plug state ON', 'zigbee.set plug state %value%', 'zigbee.set plug', 'zigbee.toggle plug state', 'gpio.set 1 on', 'gpio.toggle', 'pwm.set 1 50', 'script.run s1', 'http.get http://127.0.0.1:9/', 'http.post http://127.0.0.1:9/ {"a":%value%}', 'sound.play siren 3', 'sound.stop', 'strip.set red', 'strip.off', 'ї', 'x'.repeat(70), '\n', '\t', '--'];
const dsl = () => random() < 0.3 ? one(good.dsl) : Array.from({ length: 1 + Math.floor(random() * 14) }, (_, i) => i === 0 && random() < 0.8 ? 'ON' : one(WORDS)).join(random() < 0.9 ? ' ' : '');
const value = (key) => key === 'dsl' ? (random() < 0.9 ? dsl() : one(odd)) : good[key]?.length && random() < 0.6 ? one(good[key]) : one(odd);
const args = (keys, i) => { if (i === 0) return {}; const o = {}; for (const k of keys) if (random() < 0.7) o[k] = value(k); if (random() < 0.1) o[one(['x', 'я', ''])] = one(odd); return o; };

let stick, hub, port, token, over, failed = 0, sent = 0, answered = 0, starts = 0;
const last = [];
const password = Math.random().toString(36).slice(2) + 'Aa1!';
const call = async (method, path, body, raw) => {
  const r = await fetch(`http://127.0.0.1:${port}${path}`, { method, headers: { ...(token && { 'X-Api-Key': token }), ...(body !== undefined && { 'Content-Type': 'application/json' }) }, body: raw ? body : body === undefined ? undefined : JSON.stringify(body), signal: AbortSignal.timeout(20000) });
  return { status: r.status, text: await r.text() };
};
const start = async () => {
  starts++;
  over = undefined;
  port = 20000 + Math.floor(Math.random() * 20000);
  const log = openSync(join(root, 'log'), 'a', 0o600);   // holds the token: never printed
  hub = spawn(exe, [join(root, 'data')], { env: { ...process.env, ZHAC_HTTP_PORT: String(port), ZHAC_RADIO: join(root, 'stick') }, stdio: ['ignore', log, log] });
  hub.once('exit', (code, sig) => { over = code ?? sig; });
  const s = await until(async () => over !== undefined ? { gone: true } : JSON.parse((await call('GET', '/api/status')).text), 60000);
  if (!s || s.gone) throw new Error(`the hub does not start: ${over}`);
  const j = JSON.parse((await call('POST', s.auth_setup_required ? '/api/auth/setup' : '/api/auth/login', { password })).text);
  token = j.token ?? token;
};
// Ended: with 75 because it was told to, with anything else because something broke.
const alive = async () => {
  if (over === undefined) return true;
  if (over !== 75) { failed++; console.log(`FAIL the hub ended with ${over} after:\n     ${last.slice(-4).map((l) => l.slice(0, 300)).join('\n     ')}`); }
  await start();
  return false;
};
const socket = () => new Promise((done) => {
  const w = new WebSocket(`ws://127.0.0.1:${port}/ws`), t = setTimeout(() => done(null), 5000);
  w.onopen = () => w.send(JSON.stringify({ id: 1, cmd: 'auth', args: { token } }));
  w.onmessage = () => { clearTimeout(t); w.onmessage = () => { answered++; }; done(w); };
  w.onerror = () => { clearTimeout(t); done(null); };
});

try {
  console.log(`     ${commands.length} commands, ${routes.length} routes, values ${seed}`);
  stick = spawn('python3', ['-I', join(here, 'fake_stick.py'), join(root, 'stick')], { stdio: ['pipe', 'ignore', 'inherit'] });
  await sleep(500);
  await start();
  const furnish = async () => {   // something to work on
    await until(async () => JSON.parse((await call('GET', '/api/status')).text).zigbee_ok, 30000);
    await call('POST', '/api/permit_join', { duration: 60 });
    const d = await until(async () => { const v = JSON.parse((await call('GET', '/api/devices')).text); return (v.devices ?? v).find((x) => x.nwk < 0xFFF0); }, 30000);
    good.ieee = d ? [d.ieee] : ['0x00124b0000000001'];
    await call('POST', '/api/rules', { name: 'r1', dsl: 'ON A#b="c" DO publish a b ENDON' });
    await call('POST', '/api/scripts/s1', 'return 1', true);
    await call('POST', '/api/groups', { name: 'g1' });
    return !!d;
  };
  if (!await furnish()) { failed++; console.log('FAIL no device to work on'); }
  const w0 = await socket();
  for (const junk of ['', '{', '[]', 'null', '"x"', '{"id":1}', '{"cmd":5}', '{"id":{},"cmd":"ping"}', '{"id":1,"cmd":"' + 'a'.repeat(3000) + '"}', '['.repeat(3000), '\u0000\u0001', new Uint8Array([0, 255, 128])]) { last.push(`junk ${String(junk).slice(0, 40)}`); w0?.send(junk); await sleep(20); await alive(); }
  for (let i = 0; i < each * 50 && over === undefined; i++) { last.push(dsl()); w0?.send(JSON.stringify({ id: ++sent, cmd: 'rule.check', args: { dsl: last.at(-1) } })); if (i % 16 === 0) await sleep(15); }
  await sleep(300);
  await alive();
  w0?.close();

  for (const late of [false, true]) {
    let w = await socket();
    for (let i = 0; i < each; i++) for (const c of commands.filter((x) => ends.test(x.name) === late)) {
      if (late && i >= 6) continue;   // most of them start the hub again
      const text = JSON.stringify({ id: ++sent, cmd: c.name, args: args(c.keys, i) });
      last.push(text);
      if (!w || w.readyState !== WebSocket.OPEN) w = await socket();
      w?.send(text);
      if (sent % 16 === 0 || late) await sleep(late ? 60 : 15);
      if (!await alive()) w = await socket();
    }
    w?.close();
    for (let i = 0; i < Math.ceil(each / 4); i++) for (const r of routes.filter((x) => ends.test(x.path) === late)) {
      if (late && i >= 3) continue;
      const path = r.path.replace('*', () => one(['1', '0', 's1', 'r1', '-1', 'x'.repeat(200), '%00', '..%2f..%2fx', '%D1%8F'])), body = r.method === 'GET' ? undefined : random() < 0.1 ? one(['', '{', '[1,', 'x'.repeat(9000)]) : JSON.stringify(args(r.keys, i));
      last.push(`${r.method} ${path} ${body ?? ''}`);
      sent++;
      try { await call(r.method, path, body, true); answered++; } catch { /* it may have ended the hub */ }
      await alive();
    }
  }
  await sleep(1500);
  await alive();
  const ok = await call('GET', '/api/devices').catch(() => null);
  if (ok?.status !== 200) { token = undefined; await start(); if ((await call('GET', '/api/devices')).status !== 200) { failed++; console.log('FAIL does not answer at the end'); } }
  if (answered < sent / 4) { failed++; console.log('FAIL too few answers: is it signed in?'); }
  console.log(failed ? `${failed} FAILED` : `ok   ${sent} calls, ${answered} answers, ${starts - 1} restarts it was told to do`);
} catch (e) { failed++; console.log('FAIL', e.stack, '\n     after', last.slice(-3).map((l) => l.slice(0, 300)).join('\n     ')); }
finally { hub?.kill('SIGKILL'); stick?.kill(); if (process.env.KEEP) console.log(root); else rmSync(root, { recursive: true }); }
process.exit(failed ? 1 : 0);
