// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The memory card died: the full backup of one hub, put on a new one. No radio, no network needed.
//   node backup.mjs <zhacd>
import { execFileSync, spawn } from 'node:child_process';
import { closeSync, cpSync, existsSync, mkdtempSync, openSync, readdirSync, readFileSync, rmSync, statSync, truncateSync, writeFileSync } from 'node:fs';
import { connect } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), top = mkdtempSync(join(tmpdir(), 'zhacd-bak-'));
const tool = join(dirname(fileURLToPath(import.meta.url)), '../../tools/zhac_backup.py');
const secret = () => Math.random().toString(36).slice(2) + 'Aa1!';
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let port = 26000 + Math.floor(Math.random() * 800), failed = 0;   // each test has a thousand of its own, below 32768: above that any outgoing connection may have one
const check = (what, ok, more = '') => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : ' ' + more}`); if (!ok) failed++; };

class Hub {
  constructor(name) { this.dir = join(top, name); this.start(); }
  start() {
    this.port = port++;
    this.over = undefined;
    const out = openSync(`${this.dir}.log`, 'a', 0o600);   // holds the token of a hub without a password: never printed
    this.child = spawn(exe, [this.dir], { env: { ...process.env, ZHAC_HTTP_PORT: String(this.port) }, stdio: ['ignore', out, out] });
    closeSync(out);
    this.done = new Promise((r) => this.child.once('exit', (code, sig) => { this.over = code ?? sig; r(this.over); }));
    return this;
  }
  async raw(path, body, type) {
    return fetch(`http://127.0.0.1:${this.port}${path}`, { method: body ? 'POST' : 'GET', body, signal: AbortSignal.timeout(20000),
      headers: { ...(this.token && { 'X-Api-Key': this.token }), ...(body && { 'Content-Type': type ?? 'application/json' }) } });
  }
  async call(path, body) { const r = await this.raw(path, body && JSON.stringify(body)); return { status: r.status, json: await r.json().catch(() => null) }; }
  script(name, src) { return this.raw(`/api/scripts/${name}`, src, 'text/plain'); }
  async up() {
    for (let i = 0; i < 150 && this.over === undefined; i++, await sleep(100)) { try { return (await this.call('/api/status')).json; } catch { /* not yet */ } }
    throw new Error(`the hub does not answer (${this.over})`);
  }
  async sign(how, password) { this.token = undefined; const r = await this.call(`/api/auth/${how}`, { password }); this.token = r.json?.token; return r.status; }
  async stop(sig = 'SIGTERM') { this.child.kill(sig); return this.done; }
  restore(password, file) {
    const pw = Buffer.from(password);
    return this.raw('/api/backup/restore', Buffer.concat([Buffer.from([pw.length & 255, pw.length >> 8]), pw, file]), 'application/octet-stream');
  }
  // What the owner would miss: rules and scripts, as text.
  async holds() {
    const list = (await this.call('/api/scripts')).json, names = (list.scripts ?? list).map((s) => s.name ?? s).sort(), scripts = {};
    for (const n of names) scripts[n] = await (await this.raw(`/api/scripts/${n}`)).text();
    const rules = (await this.call('/api/rules')).json;
    return JSON.stringify([(rules.rules ?? rules).map((r) => [r.name, r.dsl ?? r.text]), scripts]);
  }
}

try {
  const mine = secret(), other = secret(), pw = secret();
  const a = new Hub('old');
  await a.up();
  await a.sign('setup', mine);
  check('offers the full backup', (await a.call('/api/status')).json.full_backup === true);
  for (let r = 0; r < 5; r++) await a.call('/api/rules', { name: `rule ${r}`, dsl: `ON Old#r${r}="x" DO publish old/${r} y ENDON` });
  await a.script('small', 'zhac.log("one")\n');
  await a.script('a-name-of-24-characters-', `-- ${'й'.repeat((16384 - 4) / 2)}\n`);   // the longest name, the largest script
  const want = await a.holds();
  check('has rules and scripts to lose', want.includes('rule 4') && want.includes('zhac.log') && want.length > 8000, want.slice(0, 200));

  const r = await a.raw('/api/backup/full', JSON.stringify({ password: pw }));
  const file = Buffer.from(await r.arrayBuffer());
  check('gives the backup', r.status === 200 && file.subarray(0, 8).toString() === 'ZHACBK01' && /filename="zhac-full-.*\.zhacbak"/.test(r.headers.get('content-disposition')),
    `${r.status} ${file.subarray(0, 100)}`);
  check('nothing in it can be read', !file.includes('zhac.log') && !file.includes('Old#r'));
  check('goes on working', (await a.holds()) === want);
  await a.stop();

  const b = new Hub('new');
  await b.up();
  await b.sign('setup', other);
  await b.call('/api/rules', { name: 'rule of the new one', dsl: 'ON New#x="1" DO publish new/x y ENDON' });
  await b.script('of-the-new-one', 'zhac.log("new")\n');
  const before = await b.holds();
  const no = async (what, answer, error, status) => {
    const got = await answer.then(async (x) => `${x.status} ${(await x.json()).error}`, (e) => e.message);
    check(what, got === `${status} ${error}` && !existsSync(join(b.dir, 'restore.bin')) && (await b.holds()) === before, got);
  };
  await no('refuses a wrong password', b.restore(secret(), file), 'wrong_password', 400);
  const bad = Buffer.from(file);
  bad[bad.length - 5000] ^= 1;
  await no('refuses a damaged file', b.restore(pw, bad), 'damaged', 400);
  await no('refuses half a file', b.restore(pw, file.subarray(0, file.length / 2)), 'incomplete', 400);

  await no('forgets an upload that breaks off', new Promise((done) => {
    const head = Buffer.from([pw.length, 0]), body = Buffer.concat([head, Buffer.from(pw), file]);
    const s = connect(b.port, '127.0.0.1', () => {
      s.write(`POST /api/backup/restore HTTP/1.1\r\nHost: 127.0.0.1:${b.port}\r\nX-Api-Key: ${b.token}\r\nContent-Type: application/octet-stream\r\nContent-Length: ${body.length}\r\n\r\n`);
      s.write(body.subarray(0, body.length / 2), async () => {
        let there = false;
        for (let i = 0; i < 100 && !(there = existsSync(join(b.dir, 'restore.bin'))); i++) await sleep(100);
        s.destroy();
        await sleep(500);
        done({ status: there, json: () => ({ error: 'begun' }) });
      });
    });
  }), 'begun', true);

  // A board keeps the Zigbee network in its own storage, this hub in the stick.
  const parts = { nvs: 0x10000, zb_storage: 0x20000, zhac_data: 0x100000, scripts: 0xB0000 }, board = join(top, 'board.zhacbak');
  for (const [n, size] of Object.entries(parts)) writeFileSync(join(top, n), Buffer.alloc(size, 0xFF));
  let made = true;
  try { execFileSync('python3', ['-c', 'import cryptography'], { stdio: 'ignore' }); } catch { made = false; }
  if (made) {
    execFileSync('python3', [tool, 'encrypt', board, ...Object.keys(parts).map((n) => `${n}=${join(top, n)}`), '--chip', 'esp32p4'], { env: { ...process.env, ZHAC_BACKUP_PASSWORD: pw }, input: `${pw}\n${pw}\n`, stdio: ['pipe', 'ignore', 'inherit'] });
    await no("refuses a board's backup", b.restore(pw, readFileSync(board)), 'other_kind', 409);
  } else check("refuses a board's backup", !process.env.CI, 'not tried: tools/zhac_backup.py needs python3-cryptography');

  // Put into the folder by hand, more than the hub takes and with names it does not.
  for (let i = 0; i < 20; i++) writeFileSync(join(b.dir, 'scripts', `by-hand-${i}.lua`), 'zhac.log("by hand")\n');
  for (const n of ['my script', '._small']) writeFileSync(join(b.dir, 'scripts', `${n}.lua`), '-- not a name of the hub\n');
  const yes = await b.restore(pw, file);
  check('takes the backup', yes.status === 200 && (await yes.json()).ok === true);
  check('asks to be started again', (await Promise.race([b.done, sleep(10000)])) === 75, String(b.over));
  cpSync(b.dir, join(top, 'staged'), { recursive: true });

  const same = async (h) => {
    await h.up();
    if ((await h.sign('login', mine)) !== 200) return 'the old password is not known';
    if ((await h.holds()) !== want) return 'other rules or scripts';
    return existsSync(join(h.dir, 'restore.bin')) ? 'the copy is still there' : '';
  };
  let e = await same(b.start());
  check('is the old hub after the restart', e === '', e);
  const left = readdirSync(join(b.dir, 'scripts')).sort().join(' ');
  check('with its scripts and no others', left === 'a-name-of-24-characters-.lua small.lua', left);
  check("does not know the new hub's password any more", (await b.sign('login', other)) === 401);
  await b.stop();
  e = await same(b.start());
  check('and after one more', e === '', e);
  await b.stop('SIGKILL');

  // The card has lost a part of the waiting copy: the hub goes on with what it had.
  cpSync(join(top, 'staged'), join(top, 'short'), { recursive: true });
  truncateSync(join(top, 'short', 'restore.bin'), Math.floor(statSync(join(top, 'short', 'restore.bin')).size / 2));
  const c = new Hub('short');
  await c.up().catch(() => {});
  check('a copy that cannot be read is given up', c.over === undefined && (await c.sign('login', other)) === 200 && !existsSync(join(c.dir, 'restore.bin')), String(c.over));
  await c.stop('SIGKILL');

  // Stopped dead while it puts the backup in place: the next start does it again.
  const cuts = [];
  let before_it = 0;
  const killed = [];
  for (let i = 0; i < 24; i++) cpSync(join(top, 'staged'), join(top, `cut${i}`), { recursive: true });   // it blocks: not between start and stop
  for (let i = 0; i < 24; i++) {
    const h = new Hub(`cut${i}`);
    await sleep(i * 2);
    await h.stop('SIGKILL');
    before_it += existsSync(join(h.dir, 'restore.bin'));
    killed.push(h);
  }
  await Promise.all(killed.map(async (h, i) => {
    const bad = await same(h.start()).catch((x) => x.message);
    if (bad) cuts.push(`after ${i * 2} ms: ${bad}`);
    await h.stop('SIGKILL');
  }));
  check(`stopped dead 24 times, ${before_it} of them before it was done`, cuts.length === 0 && before_it > 2, cuts.slice(0, 3).join('; '));
} catch (e) { check('no surprise', false, e.stack); }
finally { if (process.env.KEEP) console.log(top); else rmSync(top, { recursive: true }); }
process.exit(failed ? 1 : 0);
