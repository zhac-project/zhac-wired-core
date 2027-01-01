// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The power goes out while the hub saves. Between two moments when its data is safe the kernel may have written any of
// the changed 4 KB pages and not the others, so such mixtures are made and the hub is started on each:
//   node powercut.mjs <zhacd> [how many, 80] [the number an earlier run printed, for the same cuts]
// A few times the disk refuses a page in the middle of a save; the moments after that are always among those tried.
// It must start, know its password, and have every rule in a version not older than the last one it said was saved.
import { execFileSync, spawn } from 'node:child_process';
import { closeSync, existsSync, mkdirSync, mkdtempSync, openSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), wanted = Number(process.argv[3] ?? 80), seed = Number(process.argv[4] ?? Date.now() % 1e6);
const top = mkdtempSync(join(tmpdir(), 'zhacd-cut-')), snaps = join(top, 'snaps'), lib = join(top, 'snap.so');
const FILES = ['storage.bin', 'journal'], PAGE = 4096, RULES = 12;
const password = Math.random().toString(36).slice(2) + 'Aa1!';
// The k-th cut is the same for the same seed (mulberry32).
const dice = (k) => { let a = seed * 4096 + k; return () => { a = (a + 0x6D2B79F5) | 0; let t = Math.imul(a ^ (a >>> 15), 1 | a); t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t; return ((t ^ (t >>> 14)) >>> 0) / 2 ** 32; }; };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let nextPort = 27000 + Math.floor(Math.random() * 800);

class Hub {
  constructor(dir, env = {}) { this.dir = dir; this.env = env; this.log = `${dir}.log`; this.start(); }
  start() {
    this.port = nextPort++;
    this.over = undefined;
    const out = openSync(this.log, 'w', 0o600);
    this.child = spawn(exe, [this.dir], { env: { ...process.env, ...this.env, ZHAC_HTTP_PORT: String(this.port) }, stdio: ['ignore', out, out] });
    closeSync(out);
    this.done = new Promise((r) => this.child.once('exit', (code, sig) => { this.over = `${code ?? sig}`; r(); }));
  }
  async call(method, path, body) {
    const r = await fetch(`http://127.0.0.1:${this.port}${path}`, { method, body: body && JSON.stringify(body), signal: AbortSignal.timeout(8000),
      headers: { ...(this.token && { 'X-Api-Key': this.token }), ...(body && { 'Content-Type': 'application/json' }) } });
    const text = await r.text();
    if (!r.ok) throw new Error(`${method} ${path}: ${r.status} ${text.slice(0, 80)}`);
    return JSON.parse(text);
  }
  async up() {
    let last;
    for (let i = 0; i < 150; i++, await sleep(100)) {
      if (this.over === '75') this.start();   // another program has this port
      if (this.over) throw new Error(`the hub ended: ${this.over}`);
      try { return await this.call('GET', '/api/status'); } catch (e) { last = e.cause?.code ?? e.message; }
    }
    const errors = readFileSync(this.log, 'utf8').split('\n').filter((l) => l.startsWith('E ') || l.startsWith('zhacd:'));
    throw new Error(`no answer on port ${this.port} (${last}); its log: ${errors.slice(-4).join(' / ') || 'no errors'}`);
  }
  async stop(sig) { this.child.kill(sig); await this.done; }
}

// Different lengths, so that the records move through the storage's pages.
const dsl = (rule, version) => `ON Cut#r${rule}="v${version}" DO ${Array(1 + (version + rule) % 4).fill(`publish cut/${rule} ${'x'.repeat(40)}`).join('; ')} ENDON`;
const version = (text) => Number(text.match(/="v(\d+)"/)?.[1] ?? -1);
const numbers = () => readdirSync(snaps).filter((f) => f.endsWith('storage.bin')).length;

const saved = [];          // [copies made so far, rule, version]: the hub said this version is saved
const sent = Array(RULES).fill(0);
const refused = [];        // the last safe moment before a page was refused
let failed = 0;
try {
  mkdirSync(snaps);
  execFileSync(process.env.CC ?? 'cc', ['-shared', '-fPIC', '-O2', '-o', lib, join(dirname(fileURLToPath(import.meta.url)), 'snap.c')]);
  const live = join(top, 'live');
  const hub = new Hub(live, { LD_PRELOAD: lib, SNAP_DIR: snaps });
  await hub.up();
  hub.token = (await hub.call('POST', '/api/auth/setup', { password })).token;
  const ids = [];
  for (let r = 0; r < RULES; r++) ids.push((await hub.call('POST', '/api/rules', { name: `cut${r}`, dsl: dsl(r, 0) })).id);
  const first = numbers();
  for (let v = 1; v <= 25; v++)
    for (let r = 0; r < RULES; r++) {
      sent[r] = v;
      const flag = join(snaps, 'fail'), fail = r === 5 && v % 6 === 0;
      if (fail) writeFileSync(flag, '');
      let ok = true;
      try { await hub.call('PUT', `/api/rules/${ids[r]}`, { name: `cut${r}`, dsl: dsl(r, v) }); } catch (e) { if (!fail) throw e; ok = false; }
      if (fail) {
        if (existsSync(flag)) throw new Error('no page was refused');
        const says = (await hub.call('GET', '/api/status')).save_error;
        if (ok || !says) { failed++; console.log(`FAIL a refused page: the hub answered ${ok ? 'saved' : 'not saved'}, its status says ${says}`); }
        refused.push(numbers() - 1);
      }
      if (ok) saved.push([numbers(), r, v]);
    }
  if ((await hub.call('GET', '/api/status')).save_error) { failed++; console.log('FAIL the status still says that saving fails'); }
  await hub.stop('SIGKILL');
  const total = numbers();
  console.log(`     ${total} safe moments, ${saved.length} changes, cuts ${seed}`);
  if (total - first < 100) throw new Error('too few safe moments: is snap.c loaded?');

  const read = (n, f) => { const p = join(snaps, `${String(n).padStart(5, '0')}.${f}`); return existsSync(p) ? readFileSync(p) : null; };
  const one = async (k) => {
    const random = dice(k);
    const n = k < refused.length * 5 ? refused[k % refused.length] : first + Math.floor(random() * (total - first - 1)), dir = join(top, `cut${k}`), mixed = [];
    mkdirSync(dir);
    for (const f of FILES) {
      const a = read(n, f), b = read(n + 1, f);
      if (!b) continue;
      const out = Buffer.from(b);
      for (let at = 0; at < b.length; at += PAGE) {
        const old = a?.subarray(at, at + PAGE) ?? Buffer.alloc(0), now = b.subarray(at, at + PAGE);
        if (old.equals(now) || random() < 0.5) continue;
        out.fill(0, at, at + now.length);
        old.copy(out, at);
        mixed.push(`${f}:${at / PAGE}`);
      }
      writeFileSync(join(dir, f), out, { mode: 0o600 });
    }
    const h = new Hub(dir), bad = [];
    try {
      await h.up();
      h.token = (await h.call('POST', '/api/auth/login', { password })).token;
      const rules = JSON.stringify(await h.call('GET', '/api/rules'));
      const got = [...rules.matchAll(/Cut#r(\d+)=\\"v(\d+)\\"/g)];
      for (let r = 0; r < RULES; r++) {
        const least = Math.max(0, ...saved.filter(([at, rule]) => at <= n + 1 && rule === r).map(([, , v]) => v));
        const has = got.filter((g) => Number(g[1]) === r).map((g) => Number(g[2]));
        if (has.length !== 1 || has[0] < least || has[0] > sent[r]) bad.push(`rule ${r}: has [${has}], saved ${least}`);
      }
    } catch (e) { bad.push(e.message); }
    await h.stop('SIGKILL');
    if (bad.length) { failed++; console.log(`FAIL cut after ${n}, old pages ${mixed.join(' ') || 'none'}: ${bad.slice(0, 3).join('; ')}`); }
    rmSync(dir, { recursive: true });
  };
  let k = 0;
  await Promise.all(Array.from({ length: 6 }, async () => { while (k < wanted) await one(k++); }));
  console.log(failed ? `${failed} of ${wanted} FAILED` : `ok   ${wanted} power cuts, nothing lost`);
} finally {
  if (process.env.KEEP) console.log(top); else rmSync(top, { recursive: true });
}
process.exit(failed ? 1 : 0);
