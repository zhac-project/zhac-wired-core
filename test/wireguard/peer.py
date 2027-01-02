# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
# peer.py <hub binary> [long]   the world around the hub: its WireGuard server (written from the protocol paper, not from the
# library), the LAN and the internet. Every packet the hub sends on Ethernet is seen here, so a leak in clear text is seen too.
import base64, hashlib, hmac, os, socket, struct, subprocess, sys, threading, time
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.exceptions import InvalidTag

H = lambda d: hashlib.blake2s(d).digest()
mac = lambda k, d: hashlib.blake2s(d, key=k, digest_size=16).digest()
hm = lambda k, d: hmac.new(k, d, hashlib.blake2s).digest()
def kdf(n, k, d):
    t0, out, t = hm(k, d), [], b""
    for i in range(1, n + 1): t = hm(t0, t + bytes([i])); out.append(t)
    return out
aead = lambda k, n, d, a, f: getattr(ChaCha20Poly1305(k), f)(b"\0" * 4 + struct.pack("<Q", n), d, a)
pub = lambda k: k.public_key().public_bytes_raw()
dh = lambda k, p: k.exchange(X25519PublicKey.from_public_bytes(p))
HUB, SRV = X25519PrivateKey.from_private_bytes(b"\1" * 32), X25519PrivateKey.from_private_bytes(b"\2" * 32)
b64 = lambda b: base64.b64encode(b).decode()

def csum(b):
    if len(b) % 2: b += b"\0"
    s = sum(struct.unpack(f"!{len(b)//2}H", b))
    while s >> 16: s = (s & 0xffff) + (s >> 16)
    return ~s & 0xffff
A = socket.inet_aton
def ip(src, dst, proto, body):
    h = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(body), 7, 0, 64, proto, 0, A(src), A(dst))
    return h[:10] + struct.pack("!H", csum(h)) + h[12:] + body
def l4(src, dst, proto, body, at):
    c = csum(A(src) + A(dst) + struct.pack("!BBH", 0, proto, len(body)) + body)
    return ip(src, dst, proto, body[:at] + struct.pack("!H", c) + body[at + 2:])
ping = lambda src, dst: (lambda b: ip(src, dst, 1, b[:2] + struct.pack("!H", csum(b)) + b[4:]))(struct.pack("!BBHHH", 8, 0, 0, 1, 1) + b"zhac")
syn = lambda src, dst, port=80: l4(src, dst, 6, struct.pack("!HHIIBBHHH", 40000, port, 1000, 0, 0x50, 2, 8192, 0, 0), 16)
def parse(p):
    src, dst, proto, b = socket.inet_ntoa(p[12:16]), socket.inet_ntoa(p[16:20]), p[9], p[20:struct.unpack("!H", p[2:4])[0]]
    if proto == 6: f = b[13] & 0x3f; return (src, dst, {2: "syn", 0x12: "synack"}.get(f, f"tcp{f:x}"), struct.unpack("!H", b[2:4])[0])
    if proto == 1: return (src, dst, {8: "ping", 0: "pong"}.get(b[0], f"icmp{b[0]}"), 0)
    return (src, dst, "udp", struct.unpack("!H", b[2:4])[0])

class Peer:
    def __init__(s, hub, psk=b"\0" * 32):
        s.psk, s.answer, s.clear, s.inside, s.hs, s.sess, s.n, s.bad = psk, True, [], [], 0, None, 0, 0
        s.ts, s.replies, s.ports = [], b"", set()
        s.k = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.k.bind(("127.0.0.1", 0))
        s.p = subprocess.Popen([hub, str(s.k.getsockname()[1])], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open("hub.log", "a"), text=True)
        _, s.at = s.k.recvfrom(9); assert s.p.stdout.readline().strip() == "started"
        threading.Thread(target=s.run, daemon=True).start()
    def cmd(s, c): s.p.stdin.write(c + "\n"); s.p.stdin.flush(); return s.p.stdout.readline().strip()
    def lan(s, p): s.k.sendto(p, s.at)
    def udp(s, m): s.lan(l4("198.51.100.7", "192.168.7.10", 17, struct.pack("!HHHH", 51820, s.port, 8 + len(m), 0) + m, 6))
    def run(s):
        while True:
            p, _ = s.k.recvfrom(4096)
            src, dst, kind, port = parse(p)
            if kind == "udp" and dst == "198.51.100.7" and port == 51820: s.port = struct.unpack("!H", p[20:22])[0]; s.ports.add(s.port); s.wg(p[28:])
            else: s.clear.append(parse(p))
    def wg(s, m):
        if m[0] == 1: s.handshake(m)
        elif m[0] == 4 and s.sess:
            for sess in s.sess[-2:]:
                if m[4:8] == sess[0]:
                    d = aead(sess[1], struct.unpack("<Q", m[8:16])[0], m[16:], b"", "decrypt")
                    s.inside.append(parse(d) if d else "keepalive"); return
            s.bad += 1
        else: s.bad += 1
    def handshake(s, m):
        S = pub(SRV); assert len(m) == 148 and hmac.compare_digest(m[116:132], mac(H(b"mac1----" + S), m[:116])), "mac1"
        C = H(b"Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s"); h = H(H(C + b"WireGuard v1 zx2c4 Jason@zx2c4.com") + S)
        E = m[8:40]; C, = kdf(1, C, E); h = H(h + E)
        C, k = kdf(2, C, dh(SRV, E)); I = aead(k, 0, m[40:88], h, "decrypt"); h = H(h + m[40:88])
        assert I == pub(HUB), "whose key?"
        C, k = kdf(2, C, dh(SRV, I)); s.ts.append(aead(k, 0, m[88:116], h, "decrypt")); h = H(h + m[88:116])
        s.hs += 1
        if not s.answer: return
        e = X25519PrivateKey.generate(); Er = pub(e); idx = os.urandom(4)
        C, = kdf(1, C, Er); h = H(h + Er); C, = kdf(1, C, dh(e, E)); C, = kdf(1, C, dh(e, I))
        C, t, k = kdf(3, C, s.psk); h = H(h + t)
        r = b"\2\0\0\0" + idx + m[4:8] + Er + aead(k, 0, b"", h, "encrypt"); r += mac(H(b"mac1----" + I), r) + b"\0" * 16
        rx, tx = kdf(2, C, b""); s.sess = (s.sess or []) + [(idx, rx, tx, m[4:8])]; s.n = 0; s.udp(r)
    def tun(s, p):   # into the tunnel, towards the hub
        idx, rx, tx, to = s.sess[-1]; p += b"\0" * (-len(p) % 16)
        s.udp(b"\4\0\0\0" + to + struct.pack("<Q", s.n) + aead(tx, s.n, p, b"", "encrypt")); s.n += 1
    def close(s): s.p.stdin.close(); return s.p.wait(5)

def wait(f, t=5):
    end = time.time() + t
    while time.time() < end:
        if f(): return True
        time.sleep(.02)
    return False
fails = 0
def check(ok, what):
    global fails; fails += not ok; print(("ok   " if ok else "FAIL ") + what, flush=True)
def conf(allowed="10.8.0.0/24", address="10.8.0.5/24", psk=None, server=None):
    return "set [Interface]|PrivateKey = %s|Address = %s|DNS = 1.1.1.1||[Peer]|PublicKey = %s|%sAllowedIPs = %s|Endpoint = 198.51.100.7:51820|PersistentKeepalive = 25|" % (
        b64(b"\1" * 32), address, b64(server or pub(SRV)), f"PresharedKey = {b64(psk)}|" if psk else "", allowed)
hub = sys.argv[1]; open("hub.log", "w").close()

if "long" in sys.argv:   # a new key after 2 minutes, a server that goes silent and one that comes back
    w = Peer(hub); w.cmd(conf()); check(wait(lambda: w.hs == 1), "handshake")
    t = time.time(); check(wait(lambda: w.hs >= 2, 150), f"a new key by itself"); print("     after %.0f s" % (time.time() - t))
    w.inside.clear(); w.tun(ping("10.8.0.9", "10.8.0.5")); check(wait(lambda: ("10.8.0.5", "10.8.0.9", "pong", 0) in w.inside), "the tunnel still answers")
    w.answer = False; w.sess = None; t = time.time()
    check(wait(lambda: w.cmd("status").startswith("connecting"), 420), "a silent server shows"); print("     after %.0f s" % (time.time() - t))
    w.clear.clear(); w.cmd("dial 10.8.0.1 1883"); check(not w.clear, "meanwhile nothing for the tunnel leaves in clear text")
    w.answer = True; t = time.time(); check(wait(lambda: w.cmd("status").startswith("up"), 200), "the server is back"); print("     after %.0f s" % (time.time() - t))
    check(all(a < b for a, b in zip(w.ts, w.ts[1:])), "every handshake's time is later than the one before"); check(w.cmd("bad") == "0", "esp_netif"); w.close(); sys.exit(fails)

w = Peer(hub); check(w.cmd("status").startswith("none"), "no file: none")
check(w.cmd("set hello") == "private_key", "a wrong file is refused")
check(w.cmd(conf()) == "ok" and wait(lambda: w.hs == 1), "handshake from the hub, right keys")
w.cmd("status"); check(wait(lambda: w.cmd("status") == "up 10.8.0.5 198.51.100.7 51820", 25), "up: " + w.cmd("status"))
w.tun(ping("10.8.0.9", "10.8.0.5")); check(wait(lambda: ("10.8.0.5", "10.8.0.9", "pong", 0) in w.inside), "ping through the tunnel")
w.tun(syn("10.8.0.9", "10.8.0.5")); check(wait(lambda: ("10.8.0.5", "10.8.0.9", "synack", 40000) in w.inside), "the web server answers through the tunnel")
w.lan(ping("192.168.7.50", "192.168.7.10")); check(wait(lambda: ("192.168.7.10", "192.168.7.50", "pong", 0) in w.clear), "ping from the LAN")
w.inside.clear(); w.clear.clear(); w.cmd("dial 10.8.0.1 1883"); check(("10.8.0.5", "10.8.0.1", "syn", 1883) in w.inside and not w.clear, "the hub calls 10.8.0.1: in the tunnel only")
w.inside.clear(); w.cmd("dial 203.0.113.77 443"); check(("192.168.7.10", "203.0.113.77", "syn", 443) in w.clear and not [x for x in w.inside if x != "keepalive"], "the hub calls the internet: past the tunnel")
w.inside.clear(); w.clear.clear(); w.tun(ping("10.9.9.9", "10.8.0.5")); w.tun(ping("10.8.0.9", "192.168.7.50")); time.sleep(.7)
check(not [x for x in w.inside + w.clear if x != "keepalive"], "an address the file doesn't allow gets no answer; nothing is passed on to the LAN")
w.cmd("cable out"); w.cmd("cable in"); w.inside.clear(); w.tun(ping("10.8.0.9", "10.8.0.5")); check(wait(lambda: ("10.8.0.5", "10.8.0.9", "pong", 0) in w.inside), "after the cable was pulled")
check(w.cmd("saved") == "1 1", "saved: file and clock")
w.clear.clear(); check(w.cmd("remove") == "1" and wait(lambda: w.cmd("status").startswith("none")), "removed"); time.sleep(.3)
w.inside.clear(); w.tun(ping("10.8.0.9", "10.8.0.5")); time.sleep(.5); check(not w.inside and w.cmd("saved").startswith("0"), "and gone: no answer, not in flash")
check(w.cmd("bad") == "0", "esp_netif never meets the library's object"); check(w.close() == 0, "clean exit")

w = Peer(hub, psk=b"\3" * 32); w.cmd(conf("0.0.0.0/0", psk=b"\3" * 32)); check(wait(lambda: w.hs == 1), "all addresses allowed, with a shared key")
time.sleep(.3); w.tun(ping("203.0.113.5", "10.8.0.5")); check(wait(lambda: ("10.8.0.5", "203.0.113.5", "pong", 0) in w.inside), "a visitor from any address is answered through the tunnel")
w.clear.clear(); w.cmd("dial 203.0.113.77 443"); check(("192.168.7.10", "203.0.113.77", "syn", 443) in w.clear, "the hub's own way to the internet stays Ethernet")
w.cmd(conf("10.8.0.0/24")); w.psk = b"\0" * 32; check(wait(lambda: w.hs >= 2), "another file: a new handshake"); time.sleep(.3)
w.inside.clear(); w.tun(ping("10.8.0.9", "10.8.0.5")); check(wait(lambda: ("10.8.0.5", "10.8.0.9", "pong", 0) in w.inside), "and the new tunnel answers"); w.close()

w = Peer(hub, psk=b"\4" * 32); w.cmd(conf()); wait(lambda: w.hs == 1); time.sleep(.5); w.clear.clear()
check(w.cmd("status").startswith("connecting"), "a wrong shared key: connecting"); w.cmd("dial 10.8.0.1 1883"); check(not w.clear, "and nothing for the tunnel leaves in clear text"); w.close()

w = Peer(hub); w.cmd(conf("192.168.7.0/24", "192.168.7.77/24")); wait(lambda: w.hs == 1); time.sleep(.3)
w.lan(ping("192.168.7.50", "192.168.7.10")); check(wait(lambda: ("192.168.7.10", "192.168.7.50", "pong", 0) in w.clear), "a tunnel with the LAN's numbers: the LAN still works")
w.tun(ping("192.168.7.60", "192.168.7.77")); check(wait(lambda: ("192.168.7.77", "192.168.7.60", "pong", 0) in w.inside), "and so does the tunnel"); w.close()
w = Peer(hub); w.cmd(conf("192.168.7.0/24", "192.168.7.10/24")); wait(lambda: w.hs == 1); time.sleep(.3); w.inside.clear(); w.lan(syn("192.168.7.50", "192.168.7.10"))
check(wait(lambda: ("192.168.7.10", "192.168.7.50", "synack", 40000) in w.clear), "a tunnel address that is the hub's own on the LAN: the page still opens from the LAN"); w.close()

w = Peer(hub); w.cmd(conf("10.8.0.0/24, 198.51.100.0/24")); check(wait(lambda: w.hs == 1), "the server's own address among the allowed ones: the handshake still leaves on Ethernet"); time.sleep(.3)
w.tun(ping("10.8.0.9", "10.8.0.5")); check(wait(lambda: ("10.8.0.5", "10.8.0.9", "pong", 0) in w.inside), "and the tunnel answers"); w.close()
bad = [l for l in open("hub.log") if "ERROR" in l or ("runtime error" in l and "/components/lwip/" not in l)]   # lwIP's own unaligned write
check(not bad, "no memory or arithmetic error " + "".join(bad[:3])); sys.exit(fails)
