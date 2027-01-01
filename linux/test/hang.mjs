// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A part of the hub that hangs: the hub ends itself after three minutes, to be started again, and knows then why. A script
// that hangs at every start is held back the third time. And a hub that is fine is left alone, also one that somebody
// paused for more than three minutes. One hub for each, all at the same time. Takes four minutes.
//   node hang.mjs <zhacd>
import { execFileSync, spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, openSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), root = mkdtempSync(join(tmpdir(), 'zhacd-hang-')), lib = join(root, 'hang.so');
let port = 28000 + Math.floor(Math.random() * 800), failed = 0;
const check = (what, ok, more = '') => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : ' ' + more}`); if (!ok) failed++; };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const hubs = [];

// The part of hang.c's `part` hangs from `now` on.
async function start(name, part = '', env = {}) {
  const h = { port: port++, log: join(root, `${name}-${hubs.length}.log`) }, log = openSync(h.log, 'a', 0o600);   // holds the token: never printed
  h.p = spawn(exe, [join(root, name)], { env: { ...process.env, ZHAC_HTTP_PORT: String(h.port), LD_PRELOAD: lib, HANG: part, HANG_FILE: join(root, 'now'), ...env }, stdio: ['ignore', log, log] });
  hubs.push(h);
  h.end = new Promise((r) => h.p.on('exit', (code, signal) => r(code ?? signal)));
  h.ends = (s) => Promise.race([h.end, sleep(s * 1000).then(() => 'nothing')]);
  h.says = (t) => readFileSync(h.log, 'latin1').includes(t);
  h.call = (path, o) => fetch(`http://127.0.0.1:${h.port}${path}`, { ...o, signal: AbortSignal.timeout(5000) }).then((r) => r.json(), () => null);
  for (let n = 0; h.p.exitCode === null && !(await h.call('/api/status')) && n < 100; n++) await sleep(200);
  return h;
}
const why = async (h) => {
  const { token } = await h.call('/api/auth/setup', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ password: Math.random().toString(36).slice(2) + 'Aa1!' }) });
  return h.call('/api/status', { headers: { 'X-Api-Key': token } });
};

try {
  execFileSync(process.env.CC ?? 'cc', ['-shared', '-fPIC', '-O2', '-o', lib, join(dirname(fileURLToPath(import.meta.url)), 'hang.c')]);
  const parts = { httpd: 'the web server task', TaskEventBus: 'the event pump', TaskLua: 'TaskLua', TaskSupervisor: 'TaskSupervisor' };
  const hanging = await Promise.all(Object.keys(parts).map((part) => start(part, part)));
  const fine = await start('fine'), paused = await start('paused'), slow = await start('slow', 'end');
  await sleep(6000);   // every part has shown by now that it runs
  writeFileSync(join(root, 'now'), '');
  const from = Date.now(), after = () => Math.round((Date.now() - from) / 1000);
  paused.p.kill('SIGSTOP');
  slow.p.kill('SIGTERM');

  await Promise.all([
    ...Object.entries(parts).map(async ([part, name], i) => {
      const code = await hanging[i].ends(230), s = after();
      check(`${part}: the hub ends and says why`, code === 75 && s > 170 && hanging[i].says(`${name} has not answered`), `after ${s} s: ${code}`);
      if (part !== 'httpd') return;
      const again = await start(part);
      check('a hub that ended so counts it', again.says('started after 1 restart(s) in a row for a stall'));
    }),
    (async () => {
      const code = await slow.ends(100), s = after();
      check('a hub that cannot end properly ends a minute later', code === 75 && s > 50, `after ${s} s: ${code}`);
    })(),
    (async () => {
      await sleep(195_000);
      paused.p.kill('SIGCONT');
      await sleep(25_000);
      check('a hub that was paused goes on', paused.p.exitCode === null && !!(await paused.call('/api/status')), String(paused.p.exitCode));
    })(),
    (async () => {   // the hub looks every 4 seconds, so it ends after 72: later than the minute for which a start counts as one
      mkdirSync(join(root, 'script', 'scripts'), { recursive: true });
      writeFileSync(join(root, 'script', 'scripts', 'bad.lua'), 'zhac.on_boot(function() ("a"):rep(2000):find(".-.-.-.-b") end)\n');
      for (const time of ['first', 'second']) {
        const h = await start('script', '', { LOOK: '4' });
        check(`a script that hangs, ${time} time: the hub ends`, (await h.ends(100)) === 75 && h.says('TaskLua has not answered'));
      }
      const h = await start('script', '', { LOOK: '4' });
      await sleep(3000);
      const s = await why(h);
      check('the third time it holds the scripts back and says so', s?.scripts_held !== undefined && s.reset_reason === 'task_wdt', JSON.stringify([s?.scripts_held, s?.reset_reason]));
    })(),
  ]);
  check('a hub in which nothing hangs goes on', fine.p.exitCode === null && !!(await fine.call('/api/status')));
} catch (e) { check('no surprise', false, e.stack); }
finally { for (const h of hubs) h.p.kill('SIGKILL'); if (process.env.KEEP) console.log(root); else rmSync(root, { recursive: true }); }
process.exit(failed ? 1 : 0);
