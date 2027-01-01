// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Linux hub as a person meets it: first start, password, page, rule, script, restart, power cut.
//   node smoke.mjs <zhacd>        everything lives in a temporary folder; no radio, no network needed
import { spawn, spawnSync } from 'node:child_process';
import { createSocket } from 'node:dgram';
import { chmodSync, createWriteStream, mkdirSync, mkdtempSync, readFileSync, rmSync, statSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf');
const dir = mkdtempSync(join(tmpdir(), 'zhacd-'));
const port = 20000 + Math.floor(Math.random() * 800);
const base = `http://127.0.0.1:${port}`;
const log = join(dir, 'hub.log');
let hub, token, failed = 0;

const check = (what, ok, more = '') => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : ' ' + more}`); if (!ok) failed++; };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const call = async (method, path, body, headers = {}) => {
  const r = await fetch(base + path, { method, headers: { ...(token && { 'X-Api-Key': token }), ...(body && { 'Content-Type': 'application/json' }), ...headers },
    body: body && (typeof body === 'string' ? body : JSON.stringify(body)), signal: AbortSignal.timeout(8000) });
  const text = await r.text();
  let json; try { json = JSON.parse(text); } catch { /* not JSON */ }
  return { status: r.status, text, json };
};
const until = async (fn, ms = 15000) => { for (const end = Date.now() + ms; Date.now() < end; await sleep(100)) { try { const v = await fn(); if (v) return v; } catch { /* not up yet */ } } return null; };
const logHas = (re) => until(() => re.test(readFileSync(log, 'utf8')), 8000);

// One command over a web socket of its own, signed in as the page does.
const ask = (cmd) => new Promise((done) => {
  const ws = new WebSocket(`ws://127.0.0.1:${port}/ws`);
  const end = (v) => { ws.close(); done(v); };
  setTimeout(() => end(null), 5000);
  ws.onopen = () => ws.send(JSON.stringify({ id: 1, cmd: 'auth', args: { token } }));
  ws.onerror = () => end(null);
  ws.onmessage = (m) => {
    const j = JSON.parse(m.data);
    if (j.id === 1) ws.send(JSON.stringify({ id: 2, cmd }));
    if (j.id === 2) end(j);
  };
});

// What the hub tells the network about itself, by mDNS: "_http._tcp, zhac=1, port, address". (It answers questions from
// other computers only, so this one cannot ask.)
const announced = new Promise((done) => {
  const s = createSocket({ type: 'udp4', reuseAddr: true });
  s.on('error', () => done(null));
  s.on('message', (m, from) => { if (m.readUInt16BE(2) === 0x8400 && m.includes('zhac=1') && m.includes(Buffer.from([0, 0, 0, 0, port >> 8, port & 255]))) { s.close(); done(from.address); } });
  s.bind(5353, () => { try { s.addMembership('224.0.0.251'); } catch { done(null); } });
  s.unref();
});

async function start() {
  const out = createWriteStream(log, { flags: 'a', mode: 0o600 });   // holds the token of a hub without a password: never printed
  await new Promise((r) => out.once('open', r));
  hub = spawn(exe, [dir], { env: { ...process.env, ZHAC_HTTP_PORT: String(port) }, stdio: ['ignore', out, out] });
  hub.done = new Promise((r) => hub.once('exit', (code, sig) => r({ code, sig })));
  hub.done.then((e) => { hub.over = e; });
  return until(() => (hub.over ? true : call('GET', '/api/status').then((r) => r.status === 200)));
}
const stop = async (sig) => { hub.kill(sig); return hub.done; };

try {
  const t0 = Date.now();
  check('starts and answers', (await start()) && !hub.over, JSON.stringify(hub.over));
  console.log(`     first answer after ${Date.now() - t0} ms`);
  const page = await call('GET', '/');
  check('serves the web page', page.status === 200 && /<script[^>]+src="([^"]+)"/.test(page.text), page.text.slice(0, 80));
  const scripts = await Promise.all([...page.text.matchAll(/<script[^>]+src="([^"]+)"/g)].map(async (m) => await call('GET', m[1])));
  check('serves its scripts', scripts.every((r) => r.status === 200 && !r.text.startsWith('<')) && scripts.some((r) => r.text.length > 10000));
  check('keeps strangers out', (await call('GET', '/api/devices')).status === 401);

  const password = Math.random().toString(36).slice(2) + 'Aa1!';
  token = (await call('POST', '/api/auth/setup', { password })).json?.token;
  check('takes the first password', !!token);
  check('lists devices', (await call('GET', '/api/devices')).status === 200);

  const src = 'zhac.log("smoke-script-ran")\n';
  check('saves a script', (await call('POST', '/api/scripts/smoke', src, { 'Content-Type': 'text/plain' })).json?.ok);
  check('gives the script back', (await call('GET', '/api/scripts/smoke')).text.includes('smoke-script-ran'));
  const rule = await call('POST', '/api/rules', { name: 'smoke', dsl: 'ON System#Boot DO script.run smoke ENDON' });
  check('saves a rule', rule.json?.ok, rule.text);
  check('refuses a wrong rule', !(await call('POST', '/api/rules', { name: 'bad', dsl: 'ON Nothing DO' })).json?.ok);

  const reply = await ask('status.get');
  check('answers on the web socket', reply && reply.ok !== false, JSON.stringify(reply)?.slice(0, 120));

  const { ip } = (await call('GET', '/api/status')).json;
  if (ip) check('tells the network its name and port', (await Promise.race([announced, sleep(9000)])) === ip);

  const other = spawn(exe, [join(dir, 'second')], { env: { ...process.env, ZHAC_HTTP_PORT: String(port + 1) }, stdio: 'ignore' });
  check('lets a second hub run beside it', await until(async () => (await fetch(`http://127.0.0.1:${port + 1}/api/status`)).ok, 5000));
  other.kill('SIGTERM');
  const third = spawn(exe, [join(dir, 'third')], { env: { ...process.env, ZHAC_HTTP_PORT: String(port) }, stdio: 'ignore' });
  const without = await Promise.race([new Promise((r) => third.once('exit', r)), sleep(5000)]);
  check('asks to be started again when its port is taken', without === 75, String(without));
  third.kill('SIGKILL');

  const rss = Number(readFileSync(`/proc/${hub.pid}/status`, 'utf8').match(/VmRSS:\s+(\d+)/)[1]) / 1024;
  const threads = readFileSync(`/proc/${hub.pid}/status`, 'utf8').match(/Threads:\s+(\d+)/)[1];
  check('stays under 64 MB', rss < 64, `${rss.toFixed(1)} MB`);
  console.log(`     ${rss.toFixed(1)} MB resident, ${threads} threads`);

  const first = readFileSync(log, 'utf8').match(/[IWE] \((\d+)\)/);
  check('its log counts from its start', Number(first?.[1]) < 5000, first?.[0]);
  const second = (folder) => spawnSync(exe, [folder], { encoding: 'utf8', timeout: 5000 }).stderr;
  check('one hub for one folder', /another zhacd uses this folder/.test(second(dir)));
  const shut = join(dir, 'shut');
  mkdirSync(shut);
  chmodSync(shut, 0o500);
  const says = second(shut);
  check('says what is wrong with a folder it cannot write', process.getuid() === 0 || /^zhacd: the data folder cannot be written: Permission denied\n$/.test(says), says);

  const end = await stop('SIGTERM');
  check('stops when asked', end.code === 0, JSON.stringify(end));
  token = undefined;
  check('starts again', (await start()) && !hub.over);
  token = (await call('POST', '/api/auth/login', { password })).json?.token;
  check('remembers the password', !!token);
  check('remembers the rule', (await call('GET', '/api/rules')).text.includes('System#Boot'));
  check('ran the rule and its script at the start', await logHas(/smoke-script-ran/));

  check('takes a setting', (await call('POST', '/api/settings', { timezone: 'EET-2EEST,M3.5.0/3,M10.5.0/4' })).json?.ok);
  await stop('SIGKILL');
  check('starts after a kill', (await start()) && !hub.over);
  check('kept the setting', (await call('GET', '/api/status')).json?.timezone?.startsWith('EET'));

  await ask('system.restart');
  const again = await Promise.race([hub.done, sleep(8000)]);
  check('asks to be started again on "Restart hub"', again?.code === 75, JSON.stringify(again));
  const why = async () => { await start(); return (await call('GET', '/api/status')).json?.reset_reason; };
  check('and knows that it was', await why() === 'sw');
  await stop('SIGTERM');
  check('a hub that was stopped starts like new', await why() === 'power_on');
  const crash = await stop('SIGSEGV');
  check('after a crash it knows that too', crash.sig === 'SIGSEGV' && await why() === 'panic', JSON.stringify(crash));
  check('private files only', (statSync(join(dir, 'storage.bin')).mode & 0o077) === 0);
} finally {
  if (hub && !hub.over) hub.kill('SIGKILL');
  if (process.env.KEEP) console.log(dir); else rmSync(dir, { recursive: true });
}
console.log(failed ? `${failed} FAILED` : 'all passed');
process.exit(failed ? 1 : 0);
