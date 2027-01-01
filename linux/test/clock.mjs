// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A board without a battery for its clock, after a power cut: the system has the time it saved hours ago (clock.c plays
// it). No schedule may run on that; a browser can lend the hub its time; the network's is taken when it comes.
//   node clock.mjs <zhacd>
import { execFileSync, spawn } from 'node:child_process';
import { existsSync, mkdtempSync, openSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), here = dirname(fileURLToPath(import.meta.url)), root = mkdtempSync(join(tmpdir(), 'zhacd-clock-')), lib = join(root, 'clock.so');
let port = 20000 + Math.floor(Math.random() * 12000), failed = 0, token;
const check = (what, ok, more = '') => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : ' ' + more}`); if (!ok) failed++; };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const until = async (fn, ms = 15000) => { for (const end = Date.now() + ms; Date.now() < end; await sleep(50)) { try { const v = await fn(); if (v) return v; } catch { /* not yet */ } } return null; };
const call = async (method, path, body) => (await fetch(`http://127.0.0.1:${port}${path}`, { method, headers: { ...(token && { 'X-Api-Key': token }), 'Content-Type': 'application/json' }, body: body && JSON.stringify(body), signal: AbortSignal.timeout(10000) })).json();
const ws = (cmd, args) => new Promise((done, fail) => {
  const w = new WebSocket(`ws://127.0.0.1:${port}/ws`);
  w.onopen = () => w.send(JSON.stringify({ id: 1, cmd: 'auth', args: { token } }));
  w.onmessage = (m) => { const v = JSON.parse(m.data); if (v.id === 1) w.send(JSON.stringify({ id: 2, cmd, args })); if (v.id === 2) { w.close(); done(v); } };
  w.onerror = () => fail(new Error('no WebSocket'));
});
const hubs = [];
const start = async (name) => {
  port++;
  const dir = join(root, name), log = openSync(`${dir}.log`, 'a', 0o600);   // holds the token: never printed
  const hub = spawn(exe, [dir], { env: { ...process.env, TZ: 'UTC', ZHAC_HTTP_PORT: String(port), LD_PRELOAD: lib, CLOCK_DIR: root }, stdio: ['ignore', log, log] });
  hubs.push(hub);
  token = undefined;
  await until(() => call('GET', '/api/status'), 30000);
  token = (await call('POST', '/api/auth/setup', { password: Math.random().toString(36).slice(2) + 'Aa1!' })).token;
  return { set: async () => (await call('GET', '/api/status')).clock_set, says: (t) => readFileSync(`${dir}.log`, 'latin1').includes(t) };
};
// What the hub takes for the time, in seconds from ours; the page shows it to the minute.
const off = async () => { const v = (await call('GET', '/api/status')).local_time; return v ? (Date.parse(v.replace(' UTC', 'Z').replace(' ', 'T')) - Date.now()) / 1000 : NaN; };

try {
  execFileSync('cc', ['-shared', '-fPIC', '-O2', '-o', lib, join(here, 'clock.c')]);
  let hub = await start('a');
  check('does not take the saved time for the right one', (await hub.set()) === false);
  check('lets the schedules wait', await until(() => hub.says('scheduled rules wait'), 5000));
  const lent = Math.floor(Date.now() / 1000) - 86400;
  check("takes a browser's time", (await ws('time.set', { epoch: lent })).data?.set === true && (await hub.set()) === true);
  check('and goes by it', Math.abs((await off()) + 86400) < 120, String(await off()));
  check('lets the schedules run', await until(() => hub.says('scheduled rules running'), 5000));
  writeFileSync(join(root, 'synced'), '');
  check("takes the network's when it comes", Math.abs(await off()) < 120, String(await off()));
  check("and no browser's after that", (await ws('time.set', { epoch: lent })).data?.set === false && Math.abs(await off()) < 120);
  hub = await start('b');
  check('trusts a clock that is kept from the start', (await hub.set()) === true && Math.abs(await off()) < 120 && !hub.says('scheduled rules wait'));
  const rtc = '/sys/class/rtc/rtc0/since_epoch';
  if (existsSync(rtc) && Math.abs(readFileSync(rtc, 'utf8') - Date.now() / 1000) < 120) {   // not on every machine
    renameSync(join(root, 'synced'), join(root, 'battery'));
    hub = await start('c');
    check('trusts a clock with a battery without a network', (await hub.set()) === true && Math.abs(await off()) < 120);
  }
} catch (e) { check('no surprise', false, e.stack); }
finally { for (const h of hubs) h.kill('SIGKILL'); if (process.env.KEEP) console.log(root); else rmSync(root, { recursive: true }); }
process.exit(failed ? 1 : 0);
