#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
"""A Zigbee stick that is not there: speaks the protocol of TI's coordinator firmware on a pseudo-terminal and has one
device, a mains plug, that joins when the network opens. For radio.mjs.

First argument: where the port appears, a link as in /dev/serial/by-id. First line of the output: "ready". Then a JSON line for everything the hub changes on the stick or says to the plug.
Lines on the input: "report 0|1", "move" (the plug comes back under a new short address), "vanish" (it stops
answering), "leave", "restart" (the stick starts again by itself), "port" (closed and free for the next program: a pseudo-terminal
stays reserved for its first one, a real port does not), "wipe" (its memory is empty after new firmware), "freeze" (it
stops answering, still plugged in), "die" (pulled out), "zcl CLUSTER HEX" (the plug sends this frame), "mt HEX HEX HEX" (the stick
itself says this: two command bytes, the rest).
--network: a network of somebody else is on the stick.   --used: only the mark of another system.   --silent: it answers nothing.   --other: another
stick, with an address of its own.   --product=N: its firmware, 1 (the default) Z-Stack 3.x.0, 2 3.0.x, 0 1.2.
--is=MAKER,MODEL: the plug calls itself this."""
import json, os, pty, select, struct, sys, threading, tty

STICK = bytes.fromhex('1807060504030201' if '--other' in sys.argv else '0807060504030201')   # as on the wire, low byte first
PLUG = bytes.fromhex('a8a7a6a5a4a3a201')
OTHERS = {0x9001: bytes.fromhex('7766554433221100'), 0x9002: bytes.fromhex('7766554433221101')}   # a router, and a device behind it: only in the stick's tables
ATTRS = {0x0000: {0x0000: (0x20, b'\x03'), 0x0001: (0x20, b'\x21'), 0x0004: (0x42, b'IKEA of Sweden'),
                  0x0005: (0x42, b'TRADFRI control outlet'), 0x0007: (0x30, b'\x01'), 0x4000: (0x42, b'2.0.024')}}
for i, name in enumerate(next((a[5:].split(',') for a in sys.argv if a.startswith('--is=')), [])):
    ATTRS[0][4 + i] = 0x42, name.encode()
PRODUCT = next((int(a[10:]) for a in sys.argv if a.startswith('--product=')), 1)
NIB, STARTUP, USE_EXT, KEY, PAN, CHANNELS = 0x21, 0x03, 0x47, 0x62, 0x83, 0x84

nv, up, joined, answering, on, nwk, open_ = {}, False, False, True, False, 0x4A21, False
endpoints, frozen = set(), '--silent' in sys.argv
lock = threading.RLock()
master = slave = None


def new_port():
    global master, slave
    master, slave = pty.openpty()
    tty.setraw(slave)
    os.symlink(os.ttyname(slave), sys.argv[1] + '.new')
    os.replace(sys.argv[1] + '.new', sys.argv[1])
    threading.Thread(target=port, args=(master,), daemon=True).start()


def say(**what):
    print(json.dumps(what), flush=True)


def send(cmd0, cmd1, data=b''):
    f = bytes([len(data), cmd0, cmd1]) + data
    x = 0
    for b in f:
        x ^= b
    os.write(master, b'\xfe' + f + bytes([x]))


def later(seconds, fn, *a):
    def run():
        with lock:
            fn(*a)
    t = threading.Timer(seconds, run)
    t.daemon = True
    t.start()


def make_nib(pan, ext, channel):
    n = bytearray(116)
    n[24] = channel
    n[36:38] = struct.pack('<H', pan)
    n[57:65] = ext
    return bytes(n)


def network():
    n = nv.get(NIB)
    return (struct.unpack_from('<H', n, 36)[0], n[57:65], n[24]) if n else (0xFFFF, bytes(8), 0)


def restart():
    global up
    up = False
    endpoints.clear()
    if nv.get(STARTUP, b'\0')[0] & 1:
        nv.clear()
        say(erased=True)
    send(0x41, 0x80, bytes([0, 2, 1, 2, 7, 1]))


def form():
    global up
    fresh = bool(nv[STARTUP][0] & 2)      # else the children of the network before stay in its table
    nv[STARTUP] = b'\0'
    mask = struct.unpack('<I', nv[CHANNELS])[0]
    channel = next(c for c in range(11, 27) if mask >> c & 1)
    nv[NIB] = make_nib(struct.unpack('<H', nv[PAN])[0], nv.get(USE_EXT, STICK), channel)   # no id given: its own address
    up = True
    say(formed=channel, fresh=fresh, key_set=len(nv.get(KEY, b'')) == 16)
    send(0x45, 0xC0, b'\x09')


def join():
    global joined
    if not open_ or joined:
        return
    joined = True
    send(0x45, 0xCA, struct.pack('<H', nwk) + PLUG + b'\0\0')
    send(0x45, 0xC1, struct.pack('<HH', nwk, nwk) + PLUG + b'\x8e')


def incoming(cluster, zcl, dst_ep=1):
    send(0x44, 0x81, struct.pack('<HHHBBBBBIBB', 0, cluster, nwk, 1, dst_ep, 0, 180, 0, 0, 0, len(zcl)) + zcl + struct.pack('<HB', nwk, 30))


def value(cluster, attr):
    if (cluster, attr) == (6, 0):
        return 0x10, bytes([on])
    return ATTRS.get(cluster, {}).get(attr)


def typed(t, v):
    return bytes([t]) + (bytes([len(v)]) if t == 0x42 else b'') + v


def report():
    incoming(6, bytes([0x18, 0x77, 0x0A, 0, 0]) + typed(*value(6, 0)))


def to_plug(cluster, src_ep, zcl):
    global on
    control, seq, cmd, body = zcl[0], zcl[1], zcl[2], zcl[3:]
    if control & 4:
        control, seq, cmd, body = zcl[0], zcl[3], zcl[4], zcl[5:]
    if control & 3 == 1:
        if cluster == 6 and cmd in (0, 1, 2):
            on = {0: False, 1: True, 2: not on}[cmd]
            say(plug='on' if on else 'off')
            incoming(cluster, bytes([0x18, seq, 0x0B, cmd, 0]), src_ep)
            report()
        else:
            say(command=[cluster, cmd, body.hex()])
        return
    if cmd == 0x00:
        out = b''
        for i in range(0, len(body), 2):
            v = value(cluster, struct.unpack_from('<H', body, i)[0])
            out += body[i:i + 2] + (b'\0' + typed(*v) if v else b'\x86')
        incoming(cluster, bytes([0x18, seq, 0x01]) + out, src_ep)
    elif cmd in (0x02, 0x06):
        if cmd == 0x06:
            say(reporting=cluster)
        incoming(cluster, bytes([0x18, seq, cmd + (2 if cmd == 2 else 1), 0]), src_ep)


def data_request(d):
    dst, dst_ep, src_ep, cluster, trans, options, radius, n = struct.unpack_from('<HBBHBBBB', d)
    zcl = d[10:10 + n]
    there = joined and answering and dst == nwk
    later(0.02, lambda: (send(0x44, 0x80, bytes([0 if there else 0xE9, src_ep, trans])), there and to_plug(cluster, src_ep, zcl)))


def zdo(cmd, d):
    """The answer of the plug, or of the stick about itself; None: nobody answers."""
    if cmd == 0x00:
        return b'\0' + PLUG + struct.pack('<HBB', nwk, 0, 0) if joined and answering and d[:8] == PLUG else None
    dst = struct.unpack_from('<H', d)[0]
    head = struct.pack('<H', dst)
    if cmd == 0x31 and dst == 0:
        rows = [(PLUG, nwk, 1), (OTHERS[0x9001], 0x9001, 2)] if joined else []
        return head + bytes([0, len(rows), 0, len(rows)]) + b''.join(
            network()[1] + ieee + struct.pack('<HBBBB', a, 1 | 1 << 2 | relation << 4, 0, 1, 180) for ieee, a, relation in rows)
    if cmd == 0x32 and dst == 0:    # its routes, two at a time: one it is still looking for, a dead one, and one in use
        rows = [struct.pack('<HBH', *r) for r in ((0x2222, 1, 0xFFFE), (0x9002, 3, nwk), (0x9002, 0, 0x9001))] if joined else []
        page = rows[d[2]:d[2] + 2]
        return head + bytes([0, len(rows), d[2], len(page)]) + b''.join(page)
    if not joined or not answering or dst != nwk:
        return None
    if cmd == 0x02:
        return head + b'\0' + head + bytes([1, 0x40, 0x8E]) + struct.pack('<HBHHHB', 0x117C, 82, 82, 11264, 82, 0)
    if cmd == 0x05:
        return head + b'\0' + head + b'\x02\x01\xf2'
    if cmd == 0x04:
        if d[4] == 1:
            desc = struct.pack('<BHHBB4HB2H', 1, 0x0104, 0x010A, 0, 4, 0, 3, 4, 6, 2, 5, 25)
        else:
            desc = struct.pack('<BHHBBBH', 242, 0xA1E0, 0x0061, 0, 0, 1, 33)
        return head + b'\0' + head + bytes([len(desc)]) + desc
    if cmd == 0x21:
        say(bound=struct.unpack_from('<H', d, 11)[0])
        return head + b'\0'
    if cmd == 0x34:
        say(told_to_leave=True)
        later(0.05, leave)
        return head + b'\0'
    return head + b'\x84'


def leave():
    global joined
    joined = False
    send(0x45, 0xC9, struct.pack('<H', nwk) + PLUG + b'\0\0\0')


def command(sub, cmd, d):
    global up, open_
    def answer(data=b'\0'):
        send(0x60 | sub, cmd, data)
    if sub == 1:
        if cmd == 0x01:
            return answer(b'\x79\x05')
        if cmd == 0x02:
            return answer(struct.pack('<BBBBBI', 2, PRODUCT, 2, 7, 1, 20240710))
        if cmd == 0x04:
            return answer(STICK)
        item = struct.unpack_from('<H', d)[0]
        if cmd == 0x13:
            return answer(struct.pack('<H', len(nv.get(item, b''))))
        if cmd == 0x1C:
            v = nv.get(item, b'')
            return answer(bytes([0, len(v)]) + v if v else b'\x01\x00')
        say(changed=item)
        if cmd == 0x07:
            fresh = item not in nv
            if fresh:
                nv[item] = d[5:5 + d[4]]
            return answer(b'\x09' if fresh else b'\0')
        if cmd == 0x1D:
            nv[item] = d[6:]
            return answer()
        if cmd == 0x12:
            nv.pop(item, None)
            return answer()
    if sub == 15:
        if cmd == 0x05:
            say(commissioning=d[0])
            answer()
            return later(0.3, form) if d[0] == 4 else None
        return answer()
    if sub == 7 and cmd == 0x41:
        who = struct.unpack_from('<H', d)[0]
        return answer((PLUG if who == nwk else OTHERS.get(who, bytes(8))) if joined else bytes(8))
    if sub == 4:
        if cmd == 0x00:
            if d[0] in endpoints:
                return answer(b'\xb8')      # has it already, as a CC2538 says it
            endpoints.add(d[0])
            say(endpoint=d[0])
            return answer()
        if cmd == 0x01:
            answer()
            return data_request(d)
        return answer()
    if sub == 5:
        pan, ext, channel = network()
        if cmd == 0x50:
            return answer(struct.pack('<HBHH', 0, 9 if up else 0, pan if up else 0xFFFF, 0) + ext + bytes(8) + bytes([channel if up else 0]))
        if cmd == 0x40:
            say(started=True)
            up = NIB in nv
            answer()
            return send(0x45, 0xC0, b'\x09') if up else None
        if cmd == 0x36:
            open_ = d[3] > 0
            say(open=d[3])
            answer()
            send(0x45, 0xCB, d[3:4])
            return later(0.3, join) if open_ else None
        if cmd == 0x4B:
            say(group=struct.unpack_from('<H', d, 1)[0])
            return answer()
        answer()
        a = zdo(cmd, d)
        return later(0.02, send, 0x45, cmd | 0x80, a) if a else None
    send(0x60, 0x00, bytes([2, 0x20 | sub, cmd]))       # not known


def port(fd):
    buf = b''
    while fd == master:
        if not select.select([fd], [], [], 0.1)[0]:
            continue
        buf += os.read(fd, 4096)
        while True:
            at = buf.find(b'\xfe')
            buf = buf[at:] if at >= 0 else b''
            if len(buf) < 5 or len(buf) < buf[1] + 5:
                break
            f, buf = buf[:buf[1] + 5], buf[buf[1] + 5:]
            if frozen:
                continue
            with lock:
                if f[2] == 0x41:
                    restart()
                else:
                    command(f[2] & 0x1F, f[3], f[4:-1])


if '--network' in sys.argv:
    nv[NIB] = make_nib(0x1A62, bytes.fromhex('dddddddddddddddd'), 11)
if '--used' in sys.argv:
    nv[0x60] = b'\x55'
new_port()
print('ready', flush=True)
for line in sys.stdin:
    word, *rest = line.split()
    with lock:
        if word == 'report':
            on = rest == ['1']
            report()
        elif word == 'move':
            nwk = 0x5B32
            send(0x45, 0xC1, struct.pack('<HH', nwk, nwk) + PLUG + b'\x8e')
        elif word == 'zcl':
            incoming(int(rest[0]), bytes.fromhex(''.join(rest[1:])))
        elif word == 'mt':
            send(int(rest[0], 16), int(rest[1], 16), bytes.fromhex(''.join(rest[2:])))
        elif word == 'vanish':
            answering = False
        elif word == 'leave':
            leave()
        elif word == 'restart':
            restart()
        elif word == 'wipe':
            nv.clear()
            up = False
        elif word == 'freeze':
            frozen = True
        elif word == 'port':
            new_port()
            say(port=True)
        elif word == 'die':
            break
