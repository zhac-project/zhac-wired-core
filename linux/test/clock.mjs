// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A board without a battery for its clock, after a power cut: the system has the time it saved hours ago. No schedule may
// run on that; a browser can lend the hub its time; the network's is taken when it comes. And the computers whose clock is
// right from the start, each in its own way. clock.c plays them all.
//   node clock.mjs <zhacd>
import { execFileSync, spawn } from 'node:child_process';
import { mkdtempSync, openSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), here = dirname(fileURLToPath(import.meta.url)), root = mkdtempSync(join(tmpdir(), 'zhacd-clock-')), lib = join(root, 'clock.so');
let port = 21000 + Math.floor(Math.random() * 800), failed = 0, token;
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
const hubs = [], pass = Math.random().toString(36).slice(2) + 'Aa1!';
const start = async (name) => {
  port++;
  const dir = join(root, `hub-${name}`), file = `${dir}-${port}.log`, log = openSync(file, 'a', 0o600);   // holds the token: never printed
  const hub = spawn(exe, [dir], { env: { ...process.env, TZ: 'UTC', ZHAC_HTTP_PORT: String(port), LD_PRELOAD: lib, CLOCK_DIR: root }, stdio: ['ignore', log, log] });
  hubs.push(hub);
  token = undefined;
  await until(() => call('GET', '/api/status'), 30000);
  for (const how of ['login', 'setup']) token ??= (await call('POST', `/api/auth/${how}`, { password: pass }).catch(() => ({}))).token;
  return { set: async () => (await call('GET', '/api/status')).clock_set, says: (t) => readFileSync(file, 'latin1').includes(t),
    stop: () => new Promise((r) => { hub.on('exit', r); hub.kill('SIGTERM'); }) };
};
// The computer: which of clock.c's files there are, with what in them.
const computer = (files) => { for (const f of ['behind', 'synced', 'local', 'refused', 'rtc0', 'rtc1']) { rmSync(join(root, f), { force: true }); if (f in files) writeFileSync(join(root, f), String(files[f])); } };
const boot = () => writeFileSync(join(root, 'boot_id'), `${crypto.randomUUID()}\n`);
// What the hub takes for the time, in seconds from ours; the page shows it to the minute.
const off = async () => { const v = (await call('GET', '/api/status')).local_time; return v ? (Date.parse(v.replace(' UTC', 'Z').replace(' ', 'T')) - Date.now()) / 1000 : NaN; };
const right = async (hub) => (await hub.set()) === true && Math.abs(await off()) < 120;
const now = () => Math.floor(Date.now() / 1000);

try {
  execFileSync(process.env.CC ?? 'cc', ['-shared', '-fPIC', '-O2', '-o', lib, join(here, 'clock.c')]);
  const power_cut = { behind: '', rtc0: 1000 };   // the chip's own clock: no battery, so from 1970
  boot();
  computer(power_cut);
  let hub = await start('a');
  check('does not take the saved time for the right one', (await hub.set()) === false);
  check('lets the schedules wait', await until(() => hub.says('scheduled rules wait'), 5000));
  const lent = now() - 86400, lends = async () => (await ws('time.set', { epoch: lent })).data?.set;
  check("takes a browser's time", (await lends()) === true && (await hub.set()) === true);
  check('and goes by it', Math.abs((await off()) + 86400) < 120, String(await off()));
  check('lets the schedules run', await until(() => hub.says('scheduled rules running'), 5000));
  await hub.stop();
  hub = await start('a');
  check('still goes by it after a restart of the hub alone', Math.abs((await off()) + 86400) < 120, String(await off()));
  computer({ synced: '', rtc0: 1000 });
  check("takes the network's when it comes", await right(hub), String(await off()));
  check("and no browser's after that", (await lends()) === false && await right(hub));
  await hub.stop();
  computer({ rtc0: 1000 });   // the network is gone for hours: the kernel trusts its clock no longer
  hub = await start('a');
  check('still trusts it after a restart of the hub alone', await right(hub), String(await off()));
  await hub.stop();
  boot();
  computer(power_cut);
  hub = await start('a');
  check('but not after the next power cut', (await hub.set()) === false);
  boot();
  computer({ ...power_cut, refused: '' });
  hub = await start('c');
  check('nor in an older Docker', (await hub.set()) === false);
  computer({ rtc0: now() });
  check('until a battery clock is there, whose driver was late', await until(() => hub.set(), 15000));
  for (const [name, files] of Object.entries({
    'kept by a time client': { synced: '' },
    'kept, with a battery clock in local time': { local: '', rtc0: now() + 7200 },
    'with a battery, without a network': { rtc0: now() - 600 },
    'with the battery at the second clock': { rtc0: 1000, rtc1: now() },
  })) {
    boot();
    computer(files);
    hub = await start(name.length);
    check(`trusts a clock ${name}`, (await right(hub)) && !hub.says('scheduled rules wait'), String(await off()));
  }
} catch (e) { check('no surprise', false, e.stack); }
finally { for (const h of hubs) h.kill('SIGKILL'); if (process.env.KEEP) console.log(root); else rmSync(root, { recursive: true }); }
process.exit(failed ? 1 : 0);
