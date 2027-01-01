// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Two hubs on one computer, each with its page on a port of its own, in one group: events both ways, also after a restart
// and on another port. Needs an IPv4 address other than 127.0.0.1; no radio.
//   node hubs.mjs <zhacd>
import { spawn } from 'node:child_process';
import { closeSync, mkdtempSync, openSync, rmSync } from 'node:fs';
import { networkInterfaces, tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf'), top = mkdtempSync(join(tmpdir(), 'zhacd-hubs-'));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const until = async (f, ms = 15000) => { for (const end = Date.now() + ms; Date.now() < end; await sleep(150)) { const v = await f().catch(() => null); if (v) return v; } return null; };
let port = 30000 + Math.floor(Math.random() * 800), failed = 0;
const check = (what, ok, more = '') => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : ' ' + more}`); if (!ok) failed++; };
const ip = Object.values(networkInterfaces()).flat().find((a) => a.family === 'IPv4' && !a.internal)?.address;

class Hub {
  constructor(name) { this.name = name; this.dir = join(top, name); }
  async start(at = port++) {
    this.port = at;
    const out = openSync(`${this.dir}.log`, 'a', 0o600);   // holds the token of a hub without a password: never printed
    this.child = spawn(exe, [this.dir], { env: { ...process.env, ZHAC_HTTP_PORT: String(at) }, stdio: ['ignore', out, out] });
    closeSync(out);
    this.done = new Promise((r) => this.child.once('exit', r));
    if (!await until(() => this.call('/api/status'))) throw new Error(`hub ${this.name} does not answer`);
  }
  async call(path, body) {
    return (await fetch(`http://127.0.0.1:${this.port}${path}`, { method: body ? 'POST' : 'GET', body: body && JSON.stringify(body), signal: AbortSignal.timeout(8000),
      headers: { ...(this.token && { 'X-Api-Key': this.token }), ...(body && { 'Content-Type': 'application/json' }) } })).json();
  }
  ask(cmd, args) {
    return new Promise((done) => {
      const ws = new WebSocket(`ws://127.0.0.1:${this.port}/ws`), end = (v) => { clearTimeout(t); ws.close(); done(v); }, t = setTimeout(() => end(null), 8000);
      ws.onopen = () => ws.send(JSON.stringify({ id: 1, cmd: 'auth', args: { token: this.token } }));
      ws.onerror = () => end(null);
      ws.onmessage = (m) => { const j = JSON.parse(m.data); if (j.id === 1) ws.send(JSON.stringify({ id: 2, cmd, args })); if (j.id === 2) end(j); };
    });
  }
  async rule(dsl) { await this.ask('rule.create', { name: dsl.split(' ')[1], dsl }); return (await this.ask('rule.list')).data.find((r) => r.dsl === dsl)?.id; }
  async runs(id) { return (await this.ask('rules.status')).data.find((r) => r.id === id)?.runs ?? 0; }
  async stop() { this.child.kill('SIGTERM'); await this.done; }
}

const a = new Hub('a'), b = new Hub('b');
try {
  if (!ip) { check('two hubs in one group', !process.env.CI, 'not tried: this computer has no network'); process.exit(failed); }
  await Promise.all([a.start(), b.start()]);
  for (const h of [a, b]) h.token = (await h.call('/api/auth/setup', { password: Math.random().toString(36).slice(2) + 'Aa1!' })).token;
  await a.call('/api/hubs', { op: 'create', name: 'a' });
  const { code } = await a.call('/api/hubs', { op: 'code' });
  await b.call('/api/hubs', { op: 'join', code, name: 'b' });
  const sees = (h, name, at) => until(async () => (await h.call('/api/hubs')).hubs.find((x) => x.name === name && x.up && x.ip === `${ip}:${at}`), 8000);
  let found = await sees(a, 'b', b.port);
  console.log(`     mDNS ${found ? 'showed the hubs to each other' : 'does not work here: the address is typed in'}`);
  if (!found) await a.call('/api/hubs', { op: 'add', ip: `${ip}:${b.port}` });
  found = await sees(a, 'b', b.port) && await sees(b, 'a', a.port);
  check('both know each other, each on its port', found, JSON.stringify([await a.call('/api/hubs'), await b.call('/api/hubs')]));

  const send = { a: await a.rule('ON Event#go DO hub.event b hi ENDON'), b: await b.rule('ON Event#go DO hub.event * yo ENDON') };
  const take = { a: await a.rule('ON Event#b/yo DO log it came ENDON'), b: await b.rule('ON Event#a/hi DO log it came ENDON') };
  check('the rules are taken', send.a && send.b && take.a && take.b, JSON.stringify([send, take]));
  const goes = async (from, to, n) => {
    await from.ask('rule.run', { id: send[from.name] });
    return until(async () => (await to.runs(take[to.name])) === n, 9000);
  };
  check('an event from a to b', await goes(a, b, 1));
  check('and from b to all', await goes(b, a, 1));
  await a.stop();
  await a.start(a.port);
  check('a started again: its event arrives', await goes(a, b, 2));
  await b.stop();
  await b.start();
  check('b started on another port: the event finds it', await goes(a, b, 1), JSON.stringify(await a.call('/api/hubs')));
} catch (e) {
  check('the test ran', false, e.stack);
} finally {
  for (const h of [a, b]) h.child?.kill('SIGKILL');
}
if (!failed) rmSync(top, { recursive: true, force: true }); else console.log(`see ${top}`);
process.exit(failed ? 1 : 0);
