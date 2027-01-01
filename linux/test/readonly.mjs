// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A memory card at the end of its life becomes read-only. The hub starts with what was saved last, a save cut off by a
// power cut included, works, says that it saves nothing, and leaves the folder as it is:
//   node readonly.mjs <zhacd>        not as root, who can write everywhere
import { execFileSync, spawn } from 'node:child_process';
import { chmodSync, closeSync, existsSync, mkdirSync, mkdtempSync, openSync, readdirSync, readFileSync, rmdirSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { crc32 } from 'node:zlib';

if (process.getuid() === 0) { console.log('not tried: root can write into a read-only folder'); process.exit(0); }
const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), top = mkdtempSync(join(tmpdir(), 'zhacd-ro-')), dir = join(top, 'data'), run = join(top, 'run');
const port = 31000 + Math.floor(Math.random() * 900), password = Math.random().toString(36).slice(2) + 'Aa1!', PAGE = 4096;
let hub, log, token, starts = 0, failed = 0;
const check = (what, ok, more = '') => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : ' ' + more}`); if (!ok) failed++; };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const call = async (method, path, body) => {
  const r = await fetch(`http://127.0.0.1:${port}${path}`, { method, body: body && JSON.stringify(body), signal: AbortSignal.timeout(8000),
    headers: { ...(token && { 'X-Api-Key': token }), ...(body && { 'Content-Type': 'application/json' }) } });
  const text = await r.text();
  return { ok: r.ok, text, json: JSON.parse(text) };
};
async function start(env = {}) {
  log = join(top, `${starts++}.log`);
  const out = openSync(log, 'w', 0o600);
  hub = spawn(exe, [dir], { env: { ...process.env, ...env, RUNTIME_DIRECTORY: run, ZHAC_HTTP_PORT: String(port) }, stdio: ['ignore', out, out] });
  closeSync(out);
  hub.done = new Promise((r) => hub.once('exit', (code, sig) => { hub.over = `${code ?? sig}`; r(hub.over); }));
  for (let i = 0; i < 150 && !hub.over; i++, await sleep(100)) try { return await call('GET', '/api/status'); } catch { /* not yet */ }
  throw new Error(`the hub does not start: ${readFileSync(log, 'utf8').split('\n').filter((l) => l.startsWith('zhacd:')).join(' / ')}`);
}
// One command over a web socket of its own, signed in as the page does.
const ask = (cmd) => new Promise((done) => {
  const ws = new WebSocket(`ws://127.0.0.1:${port}/ws`);
  const end = (v) => { ws.close(); done(v); };
  setTimeout(() => end(null), 5000);
  ws.onerror = () => end(null);
  ws.onopen = () => ws.send(JSON.stringify({ id: 1, cmd: 'auth', args: { token } }));
  ws.onmessage = (m) => { const j = JSON.parse(m.data); if (j.id === 1) ws.send(JSON.stringify({ id: 2, cmd })); if (j.id === 2) end(j); };
});
const stop = (sig) => { hub.kill(sig); return hub.done; };
const rule = (name) => call('POST', '/api/rules', { name, dsl: `ON Card#${name}=1 DO publish card/${name} 1 ENDON` });
const has = async (name) => (await call('GET', '/api/rules')).text.includes(`Card#${name}`);
const shut = (yes) => { for (const f of readdirSync(dir)) if (statSync(join(dir, f)).isFile()) chmodSync(join(dir, f), yes ? 0o400 : 0o600); chmodSync(dir, yes ? 0o500 : 0o700); };

try {
  mkdirSync(run);
  // A first start that cannot make its files leaves nothing that the next one would take for a hub's storage.
  mkdirSync(join(dir, 'journal'), { recursive: true });
  check('a first start that cannot save stops', await start().then(() => false, (e) => e.message.includes('storage.bin:')));
  check('  and leaves no empty storage', !existsSync(join(dir, 'storage.bin')));
  await hub.done;
  rmdirSync(join(dir, 'journal'));
  rmSync(join(dir, 'storage.bin'), { force: true });
  await start();
  token = (await call('POST', '/api/auth/setup', { password })).json.token;
  await rule('first');
  await stop('SIGTERM');
  const old = readFileSync(join(dir, 'storage.bin'));
  await start();
  await rule('second');
  await stop('SIGTERM');

  // The power went when "second" was whole in the journal and nowhere else.
  const now = readFileSync(join(dir, 'storage.bin')), pages = [];
  for (let at = 0; at < now.length; at += PAGE) {
    if (old.subarray(at, at + PAGE).equals(now.subarray(at, at + PAGE))) continue;
    const head = Buffer.alloc(4);
    head.writeUInt32LE(at);
    pages.push(head, now.subarray(at, at + PAGE));
  }
  const body = Buffer.concat(pages), head = Buffer.alloc(16);
  head.write('ZHACJRN1');
  head.writeUInt32LE(body.length, 8);
  head.writeUInt32LE(crc32(body), 12);
  const cut = () => { writeFileSync(join(dir, 'storage.bin'), old); writeFileSync(join(dir, 'journal'), Buffer.concat([head, body])); };

  // The page that was being written cannot be read any more: the journal has it.
  const lib = join(top, 'torn.so');
  execFileSync(process.env.CC ?? 'cc', ['-shared', '-fPIC', '-O2', '-o', lib, join(dirname(fileURLToPath(import.meta.url)), 'torn.c')]);
  cut();
  token = undefined;
  await start({ LD_PRELOAD: lib, TORN_AT: String(pages[0].readUInt32LE(0)) });
  token = (await call('POST', '/api/auth/login', { password })).json.token;
  check('a page the power cut made unreadable comes back from the journal', await has('second'));
  await stop('SIGTERM');

  cut();
  shut(true);
  const files = () => readdirSync(dir).filter((f) => f !== 'scripts').map((f) => `${f} ${crc32(readFileSync(join(dir, f)))}`).join('\n'), before = files();

  for (const round of ['starts from a folder it cannot write', 'and once more']) {
    token = undefined;
    check(round, (await start()).ok);
    token = (await call('POST', '/api/auth/login', { password })).json.token;
    check('  knows the password and what was saved, the save cut off too', !!token && await has('first') && await has('second'));
    check('  what was only in memory is gone', !await has('third'));
    const says = (await call('GET', '/api/status')).json.save_error;
    check('  says that it saves nothing', says === 'Permission denied', says);
    check('  takes a change for as long as it runs', (await rule('third')).ok && await has('third') && (await call('POST', '/api/settings', { timezone: 'EET-2EEST,M3.5.0/3,M10.5.0/4' })).ok);
    await sleep(2500);   // the rule is written by a task of its own
    check('  works on, nothing is tried again and again', (await call('GET', '/api/status')).ok && !hub.over && !/save failed|flush failed|not saved/.test(readFileSync(log, 'utf8')), hub.over);
    const reset = await ask('system.storage_reset');
    check('  refuses to erase what it cannot erase', reset?.ok === false && /cannot be written/.test(reset.err) && await has('first'), JSON.stringify(reset));
    const moved = await call('POST', '/api/network/import/preview', {});
    check('  refuses to take over a network it would forget', /cannot be written/.test(moved.json.error), moved.text);
    const lines = readFileSync(log, 'utf8').split('\n').filter((l) => l.startsWith('zhacd:') && l.includes('written'));
    check('  one line about it in the log', lines.length === 1, `${lines.length}: ${lines[0]}`);
    check('  ends when asked', await stop('SIGTERM') === '0', hub.over);
  }
  await start();
  await stop('SIGABRT');
  token = undefined;
  await start();
  token = (await call('POST', '/api/auth/login', { password })).json.token;
  const why = (await call('GET', '/api/status')).json.reset_reason;
  check('knows after a crash that it crashed', why === 'panic', why);
  await stop('SIGTERM');
  check('the folder is as it was', files() === before);

  chmodSync(join(dir, 'journal'), 0);
  check('a journal that cannot be read stops it: the storage may be half written', await start().then(() => false, (e) => e.message.includes('journal:')));

  shut(false);
  token = undefined;
  const again = await start();
  token = (await call('POST', '/api/auth/login', { password })).json.token;
  check('writable again: everything is there and it saves', !again.json.save_error && await has('second') && (await rule('fourth')).ok);
  await stop('SIGTERM');
} catch (e) {
  failed++;
  console.log(`FAIL ${e.message}`);
  hub?.kill('SIGKILL');
} finally {
  try { shut(false); } catch { /* not made yet */ }
  if (process.env.KEEP) console.log(top); else rmSync(top, { recursive: true });
}
process.exit(failed ? 1 : 0);
