// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A part of the hub that hangs: the hub ends itself after three minutes, to be started again. One hub per part, all at the
// same time, and one in which nothing hangs. Takes four minutes.
//   node hang.mjs <zhacd>
import { execFileSync, spawn } from 'node:child_process';
import { mkdtempSync, openSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), root = mkdtempSync(join(tmpdir(), 'zhacd-hang-')), lib = join(root, 'hang.so');
const base = 28000 + Math.floor(Math.random() * 800);
let failed = 0;
const check = (what, ok, more = '') => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : ' ' + more}`); if (!ok) failed++; };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const answers = (port) => fetch(`http://127.0.0.1:${port}/api/status`, { signal: AbortSignal.timeout(5000) }).then((r) => r.ok, () => false);

execFileSync(process.env.CC ?? 'cc', ['-shared', '-fPIC', '-O2', '-o', lib, join(dirname(fileURLToPath(import.meta.url)), 'hang.c')]);
const parts = { httpd: 'the web server task has not answered', TaskEventBus: 'the event pump has not answered', TaskLua: 'TaskLua has not answered', TaskSupervisor: 'TaskSupervisor has not answered', nothing: '' };
const hubs = Object.entries(parts).map(([part, says], i) => {
  const dir = join(root, part), port = base + i, log = openSync(`${dir}.log`, 'a', 0o600);   // holds the token: never printed
  const hub = spawn(exe, [dir], { env: { ...process.env, ZHAC_HTTP_PORT: String(port), LD_PRELOAD: lib, HANG: part, HANG_FILE: join(root, 'now') }, stdio: ['ignore', log, log] });
  return { part, says, port, hub, log: `${dir}.log`, end: new Promise((r) => hub.on('exit', (code, signal) => r(code ?? signal))) };
});
try {
  for (const h of hubs) for (let n = 0; !(await answers(h.port)) && n < 100; n++) await sleep(200);
  await sleep(6000);   // every part has shown by now that it runs
  writeFileSync(join(root, 'now'), '');
  const from = Date.now(), late = sleep(230_000).then(() => 'nothing');
  await Promise.all(hubs.filter((h) => h.says).map(async (h) => {
    const code = await Promise.race([h.end, late]), s = Math.round((Date.now() - from) / 1000);
    check(`${h.part}: the hub ends and says why`, code === 75 && s > 170 && readFileSync(h.log, 'latin1').includes(h.says), `after ${s} s: ${code}`);
  }));
  const fine = hubs.find((h) => !h.says);
  check('a hub in which nothing hangs goes on', fine.hub.exitCode === null && await answers(fine.port));
} catch (e) { check('no surprise', false, e.stack); }
finally { for (const h of hubs) h.hub.kill('SIGKILL'); if (process.env.KEEP) console.log(root); else rmSync(root, { recursive: true }); }
process.exit(failed ? 1 : 0);
