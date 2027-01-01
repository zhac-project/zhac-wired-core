// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Wi-Fi of the Linux hub, with fake_nmcli.mjs in place of NetworkManager.
//   node wifi.mjs <zhacd>        on a computer with a network: the page's Wi-Fi card
// Where there is no default route the same command tests the set-up access point instead (about 80 s), for example:
//   docker run --rm --network none -v /:/host:ro -v /tmp:/host/tmp debian:stable-slim chroot /host node <here>/wifi.mjs <zhacd>
import { spawn } from 'node:child_process';
import { existsSync, chmodSync, createWriteStream, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

const exe = resolve(process.argv[2] ?? 'build/zhacd.elf');
const dir = mkdtempSync(join(tmpdir(), 'zhacd-wifi-')), nm = join(dir, 'nm.json');
const port = 20000 + Math.floor(Math.random() * 12000), base = `http://127.0.0.1:${port}`;
let hub, token, failed = 0;
const check = (what, ok, more = '') => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok ? '' : ' ' + JSON.stringify(more)}`); if (!ok) failed++; };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const until = async (fn, ms = 15000) => { for (const end = Date.now() + ms; Date.now() < end; await sleep(150)) { try { const v = await fn(); if (v) return v; } catch { /* not yet */ } } return null; };
const call = async (path, body) => (await fetch(base + path, { method: body ? 'POST' : 'GET', headers: { ...(token && { 'X-Api-Key': token }), 'Content-Type': 'application/json' }, body: body && JSON.stringify(body), signal: AbortSignal.timeout(8000) })).json();
const ask = (cmd, args) => new Promise((done) => {
  const ws = new WebSocket(`ws://127.0.0.1:${port}/ws`), end = (v) => { ws.close(); done(v); };
  setTimeout(() => end(null), 8000);
  ws.onopen = () => ws.send(JSON.stringify({ id: 1, cmd: 'auth', args: { token } }));
  ws.onerror = () => end(null);
  ws.onmessage = (m) => { const j = JSON.parse(m.data); if (j.id === 1) ws.send(JSON.stringify({ id: 2, cmd, args })); if (j.id === 2) end(j); };
});
const system = () => JSON.parse(readFileSync(nm, 'utf8'));
const calls = () => (existsSync(`${nm}.calls`) ? readFileSync(`${nm}.calls`, 'utf8').split('\n').slice(0, -1) : []);
const wifi = async () => (await ask('wifi.status')).data;
const start = async (env) => {
  const out = createWriteStream(join(dir, 'hub.log'), { flags: 'a', mode: 0o600 });   // holds a token: never printed
  await new Promise((r) => out.once('open', r));
  hub = spawn(exe, [join(dir, 'data')], { env: { ...process.env, PATH: `${dir}/bin:${process.env.PATH}`, FAKE_NM: nm, ZHAC_HTTP_PORT: String(port), ...env }, stdio: ['ignore', out, out] });
  hub.done = new Promise((r) => hub.once('exit', r));
  return until(async () => (await fetch(`${base}/api/status`)).ok);
};

mkdirSync(join(dir, 'bin'));
writeFileSync(join(dir, 'bin/nmcli'), `#!/bin/sh\nexec '${process.execPath}' '${resolve(import.meta.dirname, 'fake_nmcli.mjs')}' "$@"\n`);
chmodSync(join(dir, 'bin/nmcli'), 0o755);
const around = [
  { ssid: 'home', signal: 90, security: 'WPA2', password: 'Right-pw-71' }, { ssid: 'home', signal: 40, security: 'WPA2', password: 'Right-pw-71' },
  { ssid: 'caf:e \\ "x"', signal: 50, security: '' }, { ssid: 'attic', signal: 30, security: 'WPA2', password: 'p', hidden: true }];
const fresh = (more) => writeFileSync(nm, JSON.stringify({ around, profiles: {}, active: null, ...more }));
const change = (fn) => { const s = system(); fn(s); writeFileSync(nm, JSON.stringify(s)); };
const online = readFileSync('/proc/net/route', 'utf8').split('\n').some((l) => l.split('\t')[1] === '00000000');

try {
  fresh();
  check('starts', await start());
  token = (await call('/api/auth/setup', { password: Math.random().toString(36).slice(2) + 'Aa1!' })).token;
  check('without ZHAC_WIFI the page has no Wi-Fi', !(await call('/api/status')).wifi_hosted);
  await ask('wifi.connect', { ssid: 'home', pass: 'Right-pw-71' });
  await sleep(1500);
  check('and the system is left alone', calls().length === 0, calls());
  hub.kill('SIGTERM');
  await hub.done;

  // ZHAC_WIFI names lo, the one interface every computer has. The stand-in calls it wlan9.
  // The hub before it was cut off while it changed from one network to another.
  fresh({ profiles: { 'from the card': { ssid: 'old' }, ...(online && { 'zhac-wifi-old': { ssid: 'before' }, 'zhac-wifi-new': { ssid: 'after' } }) }, active: online ? 'from the card' : null });
  writeFileSync(join(dir, 'bin/nmcli'), readFileSync(join(dir, 'bin/nmcli'), 'utf8').replace('exec', 'for a; do shift; [ "$a" = lo ] && a=wlan9; set -- "$@" "$a"; done\nexec'));
  check('starts with Wi-Fi', await start({ ZHAC_WIFI: 'lo' }));
  check('the page has the Wi-Fi card', (await call('/api/status')).wifi_hosted === true);

  if (online) {
    check('keeps the network it had when it was cut off changing it', await until(() => { const p = system().profiles; return p['zhac-wifi']?.ssid === 'before' && !p['zhac-wifi-old'] && !p['zhac-wifi-new']; }), system().profiles);
    const nets = (await ask('wifi.scan')).data.networks;
    check('lists each network once, without hidden ones', nets.length === 2 && nets[0].ssid === 'home' && nets[0].rssi === -30 && nets[0].auth === 'wpa' &&
      nets[1].ssid === 'caf:e \\ "x"' && nets[1].auth === 'open', nets);
    await ask('wifi.connect', { ssid: 'home', pass: 'Other-pw-72' });
    check('says that the password is wrong', await until(async () => (await wifi()).error === 'password'), await wifi());
    check('and leaves nothing behind', !Object.values(system().profiles).some((p) => p.ssid === 'home'), system().profiles);
    await ask('wifi.connect', { ssid: 'nowhere', pass: 'x' });
    check('says that a network is not there', await until(async () => (await wifi()).error === 'not_found'), await wifi());
    await ask('wifi.connect', { ssid: 'home', pass: 'Right-pw-71' });
    const w = await until(async () => { const s = await wifi(); return s.mode === 'sta' && s.ssid === 'home' && s; });
    check('joins', w && w.ip === '192.168.7.5' && w.rssi === -30 && w.error === '' && w.ap_ssid === '', w ?? await wifi());
    check('and keeps it for ever', await until(() => system().profiles['zhac-wifi']?.retries === '0'), system().profiles);
    await ask('wifi.connect', { ssid: 'caf:e \\ "x"', pass: '' });
    check('joins an open network with odd letters', await until(async () => (await wifi()).ssid === 'caf:e \\ "x"' && system().profiles['zhac-wifi']?.ssid === 'caf:e \\ "x"'), await wifi());
    await ask('wifi.connect', { ssid: 'attic', pass: 'p' });
    check('joins a hidden network', await until(() => system().profiles['zhac-wifi']?.ssid === 'attic'), calls().slice(-6));
    await ask('wifi.connect', { ssid: 'home', pass: 'Other-pw-72' });
    check('a failed try goes back to the network it had', await until(() => system().active === 'zhac-wifi' && calls().at(-1).includes('connection up id zhac-wifi')), calls().slice(-3));
    await ask('wifi.disconnect');
    check('forgets', await until(() => !system().profiles['zhac-wifi'] && !system().active), system().profiles);
    check('opens no access point while there is a network', !calls().some((c) => c.includes('zhac-setup') && !c.includes('delete')));
  } else {
    const ap = await until(async () => { const s = await wifi(); return s.ap_ssid && s; }, 45000);
    check('without a network the access point opens', /^ZHAC-[0-9A-F]{4}$/.test(ap?.ap_ssid), ap);
    const p = system().profiles['zhac-setup'];
    check('open, at 192.168.4.1, and not stored', p?.mode === 'ap' && p.open && p.ip === '192.168.4.1/24' && !p.kept, p);
    const nets = (await ask('wifi.scan')).data.networks;
    check('still lists the networks around', nets.length === 2 && nets[0].ssid === 'home', nets);
    await ask('wifi.connect', { ssid: 'home', pass: 'Other-pw-72' });
    check('goes away to try a network', await until(() => calls().some((c) => c.includes('wifi connect home'))) && !calls().at(-1).includes('still up'));
    const back = await until(async () => { const s = await wifi(); return s.ap_ssid && s.error && s; });
    check('comes back when that failed, and says why', back?.error === 'password', back);
    change((s) => { s.fail = ['connection delete id zhac-setup']; });
    await ask('wifi.connect', { ssid: 'home', pass: 'Right-pw-71' });
    check('says that it is still open when it did not close', await until(async () => { const s = await wifi(); return s.error && s.ap_ssid; }), await wifi());
    change((s) => { s.profiles['zhac-wifi'] = { ssid: 'router of last year', gone: true }; });
    await ask('wifi.connect', { ssid: 'home', pass: 'Other-pw-72' });
    check('comes back also on a hub that had a network before', await until(async () => { const s = await wifi(); return s.ap_ssid && s.error === 'password'; }) && !!system().profiles['zhac-setup'], system().profiles);
    hub.kill('SIGTERM');
    await hub.done;
    check('goes with the hub', !system().profiles['zhac-setup'], system().profiles);
    change((s) => { delete s.profiles['zhac-wifi']; });
    await start({ ZHAC_WIFI: 'lo' });
    await until(async () => (await wifi()).ap_ssid, 45000);
    await ask('wifi.connect', { ssid: 'home', pass: 'Right-pw-71' });
    check('joins and is gone', await until(async () => { const s = await wifi(); return s.mode === 'sta' && s.ssid === 'home' && !s.ap_ssid; }), await wifi());
    check('and nothing of it is left', !system().profiles['zhac-setup'], system().profiles);
  }
  check('the password is not in the log', !/-pw-7/.test(readFileSync(join(dir, 'hub.log'), 'utf8')));
} finally {
  hub?.kill('SIGKILL');
  if (process.env.KEEP) console.log(dir); else rmSync(dir, { recursive: true });
}
console.log(failed ? `${failed} FAILED` : 'all passed');
process.exit(failed ? 1 : 0);
