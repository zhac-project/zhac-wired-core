#!/usr/bin/env node
// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A stand-in for nmcli with one Wi-Fi interface, for wifi.mjs. What it knows is in the file FAKE_NM: the networks around
// ({ssid, signal, security, password, hidden}), the stored profiles, the active one, and the calls that shall fail once.
// Every call goes to FAKE_NM.calls. A question does not write the state: it could undo what another call just changed.
// It takes only the words the hub uses, so a call it does not know fails the test.
import { appendFileSync, readFileSync, renameSync, writeFileSync } from 'node:fs';

const file = process.env.FAKE_NM, args = process.argv.slice(2);
const nm = JSON.parse(readFileSync(file, 'utf8'));
const save = () => { writeFileSync(`${file}.${process.pid}`, JSON.stringify(nm, null, 1)); renameSync(`${file}.${process.pid}`, file); };
const before = JSON.stringify(nm);
const end = (code, text = '') => { if (JSON.stringify(nm) !== before) save(); (code ? process.stderr : process.stdout).write(text); process.exit(code); };
appendFileSync(`${file}.calls`, `${args.join(' ').replace(/password \S+/, 'password ***')}\n`);
if (nm.fail?.some((f) => args.join(' ').includes(f))) { nm.fail = []; end(1, 'Error: told to fail\n'); }

const opt = {};
while (args[0]?.startsWith('-')) { const o = args.shift(); opt[o] = ['-t'].includes(o) ? true : args.shift(); }
const terse = (s) => s.replace(/([\\:])/g, '\\$1');
const cmd = args.splice(0, args[0] === 'device' && args[1] === 'wifi' ? 3 : 2).join(' ');
const pairs = (list) => Object.fromEntries(list.reduce((o, w, i) => (i % 2 ? o.at(-1).push(w) : o.push([w]), o), []));
const active = nm.profiles[nm.active], ap = active?.mode === 'ap';

if (cmd === 'device wifi list') {
  const a = pairs(args);
  if (a.ifname !== 'wlan9' || opt['-f'] !== 'IN-USE,SIGNAL,SECURITY,SSID') end(2, 'Error: bad list\n');
  if (ap) end(0, `*:100::${active.ssid}\n`);   // as an access point it cannot look around
  end(0, nm.around.map((n, i) => `${active?.ssid === n.ssid && nm.around.findIndex((x) => x.ssid === n.ssid) === i ? '*' : ' '}:${n.signal}:${n.security}:${n.hidden ? '' : terse(n.ssid)}\n`).join(''));
}
if (cmd === 'device wifi connect') {
  const ssid = args.shift(), a = pairs(args), n = nm.around.find((x) => x.ssid === ssid && (!x.hidden || a.hidden === 'yes'));
  if (ap) end(1, 'Error: the access point is still up\n');
  if (!n) end(10, `Error: No network with SSID '${ssid}' found.\n`);
  nm.profiles[a.name] = { ssid };
  if ((n.password ?? '') !== (a.password ?? '')) end(4, 'Error: Connection activation failed: Secrets were required, but not provided.\n');
  nm.active = a.name;
  end(0, 'Device activated\n');
}
if (cmd === 'device show') {
  if (args[0] !== 'wlan9') end(10, 'Error: no such device\n');
  if (opt['-g'] === 'GENERAL.CONNECTION') end(0, `${nm.active ?? ''}\n`);
  if (opt['-f'] === 'IP4.ADDRESS') end(0, active ? `IP4.ADDRESS[1]:${ap ? '192.168.4.1' : '192.168.7.5'}/24\n` : '');
}
if (cmd === 'connection add') {
  const a = pairs(args);
  nm.profiles[a['con-name']] = { ssid: a.ssid, mode: a['802-11-wireless.mode'], open: !Object.keys(a).some((k) => k.includes('security')), ip: a['ipv4.addresses'], kept: a.save !== 'no' };
  end(0);
}
if (cmd === 'connection modify') {
  const [, id, ...rest] = args, a = pairs(rest), p = nm.profiles[id];
  if (!p) end(10, 'Error: unknown connection\n');
  delete nm.profiles[id];
  nm.profiles[a['connection.id']] = { ...p, retries: a['connection.autoconnect-retries'] ?? p.retries };
  if (nm.active === id) nm.active = a['connection.id'];
  end(0);
}
const p = nm.profiles[args[1]];
if (args[0] === 'id' && !p) end(10, `Error: ${args[1]} - no such connection profile.\n`);
if (cmd === 'connection show') end(0, opt['-g'] === '802-11-wireless.ssid' ? `${p.ssid}\n` : `connection.id:${args[1]}\n`);
if (cmd === 'connection up') { if (p.gone) end(4, 'Error: Connection activation failed\n'); nm.active = args[1]; end(0); }
if (cmd === 'connection delete') { delete nm.profiles[args[1]]; if (nm.active === args[1]) nm.active = null; end(0); }
end(2, `Error: not known here: ${cmd}\n`);
