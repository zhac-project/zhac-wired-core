#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Read or write a ZHAC full backup (.zhacbak) on a computer.

  zhac_backup.py info FILE
  zhac_backup.py decrypt FILE OUTDIR [--table TABLE]
        write <partition>.bin into OUTDIR. With TABLE, the partition table of the hub that gets them (read it with
        esptool --port PORT read-flash 0xC000 0xC00 TABLE), also print the esptool command that writes them onto
        that hub over USB (when the web restore cannot be used): each at that table's own offset, matched by name
        and size as the hub's restore does. Hubs differ (6 MB or 7 MB firmware slots, 16 or 128 KB zb_storage), so
        there are no fixed offsets. A partition the hub lacks, or one too small, refuses the command; scripts of
        another size are left out; a larger NVS partition gets the file padded so the write erases the rest.
  zhac_backup.py encrypt OUTFILE NAME=PATH... [--fw V] [--host H] [--chip C] [--nwk-fc N] [--created T]

The password comes from ZHAC_BACKUP_PASSWORD, else a prompt; never from the command line (shell history).
Format: main/backup_format.h (change both together). Needs Python 3.8+ and the `cryptography` package.
"""
import getpass
import hashlib
import os
import struct
import sys
import time

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

HEADER_LEN = 228
TAG_LEN = 16
KDF_ITER = 100000
MAGIC = b"ZHACBK01"
# CONFIG_PARTITION_TABLE_OFFSET (sdkconfig.defaults, both targets) and the table's largest size.
TABLE_READ = "read-flash 0xC000 0xC00"
# main/backup_format.h kPartNames: what a hub's restore writes, nothing else.
PARTS = ("nvs", "zb_storage", "zhac_data", "scripts")
# Hubs flashed before 2026-10-25 have no zhac_data in their table: the firmware registers it here at run time
# (main.cpp data_partition_register), where the table leaves the space free. (type data, offset, size)
ZHAC_DATA = (1, 0xE40000, 0x100000)


def _str(b):
    return b.split(b"\0", 1)[0].decode("utf-8", "replace")


def parse(b):
    if len(b) < HEADER_LEN or b[:8] != MAGIC or struct.unpack_from("<H", b, 8)[0] != HEADER_LEN:
        raise SystemExit("not a ZHAC full backup")
    n, it = struct.unpack_from("<HI", b, 10)
    if not 1 <= n <= 4:
        raise SystemExit("bad header: %d partitions" % n)
    created, fc = struct.unpack_from("<II", b, 44)
    parts = [(_str(b[148 + 20 * i:164 + 20 * i]), struct.unpack_from("<I", b, 164 + 20 * i)[0]) for i in range(n)]
    return {"kdf_iter": it, "salt": b[16:32], "nonce": b[32:44], "created": created, "nwk_fc": fc,
            "key_check": b[52:68], "chip": _str(b[68:84]), "fw": _str(b[84:116]), "host": _str(b[116:148]),
            "parts": parts}


def pack(h):
    def s(v, n):
        v = v.encode()[:n - 1]
        return v + b"\0" * (n - len(v))
    b = MAGIC + struct.pack("<HHI", HEADER_LEN, len(h["parts"]), h["kdf_iter"]) + h["salt"] + h["nonce"]
    b += struct.pack("<II", h["created"], h["nwk_fc"]) + h["key_check"]
    b += s(h["chip"], 16) + s(h["fw"], 32) + s(h["host"], 32)
    for name, size in h["parts"]:
        b += s(name, 16) + struct.pack("<I", size)
    return b + b"\0" * (HEADER_LEN - len(b))


def key_for(pw, h):
    key = hashlib.pbkdf2_hmac("sha256", pw, h["salt"], h["kdf_iter"], 32)
    return key, hashlib.sha256(b"ZHAC backup key check" + key).digest()[:16]


def password(confirm=False):
    pw = os.environ.get("ZHAC_BACKUP_PASSWORD")
    if pw is None:
        pw = getpass.getpass("Backup password: ")
        if confirm and getpass.getpass("Again: ") != pw:
            raise SystemExit("the passwords differ")
    pw = pw.encode()
    if not 8 <= len(pw) <= 63:
        raise SystemExit("the password must be 8 to 63 bytes")
    return pw


def cmd_info(path):
    with open(path, "rb") as f:
        h = parse(f.read(HEADER_LEN))
    when = time.strftime("%Y-%m-%d %H:%M UTC", time.gmtime(h["created"])) if h["created"] else "clock not set"
    print("hub %s (%s), firmware %s, made %s, NWK frame counter %d" % (h["host"], h["chip"], h["fw"], when, h["nwk_fc"]))
    for name, size in h["parts"]:
        print("  %-10s %8d bytes" % (name, size))


def read_table(path):
    """A hub's partition table, as read from its flash: {name: (type, offset, size)}. Only a whole one: IDF closes
    the entries with their MD5 (CONFIG_PARTITION_TABLE_MD5, both targets), so a misread is refused."""
    with open(path, "rb") as f:
        raw = f.read()
    parts = {}
    for i in range(0, len(raw) - 31, 32):
        e = raw[i:i + 32]
        if e[:2] == b"\xAA\x50":
            kind, _, off, size = struct.unpack_from("<BBII", e, 2)
            parts.setdefault(_str(e[12:28]), (kind, off, size))
        elif parts and e[:16] == b"\xEB\xEB" + b"\xFF" * 14 and e[16:] == hashlib.md5(raw[:i]).digest():
            return parts
        else:
            break
    raise SystemExit("%s is not a hub's partition table: read it with esptool --port PORT %s %s"
                     % (path, TABLE_READ, path))


def usb_plan(h, table):
    """[(name, offset, padding)] to write onto the hub with this table, and notes. The hub's own restore rules
    (backup_format.h fits, skipped): an NVS partition may be larger on the hub, scripts (SPIFFS) only the same size,
    else left out. Only data partitions: an app partition is never written."""
    plan, notes, seen = [], [], set()
    for name, size in h["parts"]:
        if name not in PARTS or name in seen:
            raise SystemExit("%s: not a partition a hub restores, or twice in the file: no write command" % name)
        seen.add(name)
        entry = table.get(name)
        if entry is None and name == "zhac_data" and not any(
                o < ZHAC_DATA[1] + ZHAC_DATA[2] and ZHAC_DATA[1] < o + s for _, o, s in table.values()):
            entry = ZHAC_DATA
        kind, off, hub = entry or (None, 0, 0)
        if kind != 1:
            raise SystemExit("this hub has no %s data partition: no write command" % name)
        if name == "scripts" and hub != size:
            notes.append("scripts left out: %d KB in the backup, %d KB on this hub (another flash layout); "
                         "copy the scripts by hand" % (size // 1024, hub // 1024))
        elif hub < size:
            raise SystemExit("%s: %d KB in the backup, %d KB on this hub: no write command"
                             % (name, size // 1024, hub // 1024))
        else:
            plan.append((name, off, hub - size))
    return plan, notes


def cmd_decrypt(path, out, table=None):
    with open(path, "rb") as f:
        data = f.read()
    h = parse(data)
    total = sum(size for _, size in h["parts"])
    if len(data) != HEADER_LEN + total + TAG_LEN:
        raise SystemExit("the file is cut short or has extra bytes")
    plan, notes = usb_plan(h, read_table(table)) if table else (None, [])
    key, check = key_for(password(), h)
    if check != h["key_check"]:
        raise SystemExit("wrong password")
    try:
        plain = AESGCM(key).decrypt(h["nonce"], data[HEADER_LEN:], data[:HEADER_LEN])
    except InvalidTag:
        raise SystemExit("the file is damaged")
    os.makedirs(out, exist_ok=True)
    off = 0
    for name, size in h["parts"]:
        with open(os.path.join(out, name + ".bin"), "wb") as f:
            f.write(plain[off:off + size])
        off += size
    print("wrote %d partitions to %s" % (len(h["parts"]), out))
    if plan is None:
        print("to write them onto a hub over USB, read that hub's partition table and decrypt again with it:")
        print("  esptool --port PORT %s table.bin" % TABLE_READ)
        print("  zhac_backup.py decrypt FILE OUTDIR --table table.bin")
        return
    for n in notes:
        print(n)
    args = []
    for name, at, pad in plan:
        p = os.path.join(out, name + ".bin")
        with open(p, "ab") as f:   # the rest of a larger partition erased, as the hub's restore does
            f.write(b"\xFF" * pad)
        args.append("0x%X %s" % (at, p))
    if args:
        print("over USB, with the old hub off for good (the network keys are in these files -- keep them private):")
        print("  esptool --port PORT write-flash " + " ".join(args))


def cmd_encrypt(out, args):
    opts = {"fw": "", "host": "zhac", "chip": "", "nwk-fc": "0", "created": str(int(time.time()))}
    parts = []
    i = 0
    while i < len(args):
        a = args[i]
        if a.startswith("--") and a[2:] in opts and i + 1 < len(args):
            opts[a[2:]] = args[i + 1]
            i += 2
            continue
        name, _, p = a.partition("=")
        with open(p, "rb") as f:
            parts.append((name, f.read()))
        i += 1
    if not 1 <= len(parts) <= 4 or any(len(d) == 0 or len(d) % 4096 for _, d in parts):
        raise SystemExit("1 to 4 partitions, each a non-empty multiple of 4096 bytes")
    h = {"kdf_iter": KDF_ITER, "salt": os.urandom(16), "nonce": os.urandom(12), "created": int(opts["created"]),
         "nwk_fc": int(opts["nwk-fc"]), "key_check": b"", "chip": opts["chip"], "fw": opts["fw"],
         "host": opts["host"], "parts": [(n, len(d)) for n, d in parts]}
    key, h["key_check"] = key_for(password(confirm=True), h)
    hdr = pack(h)
    with open(out, "wb") as f:
        f.write(hdr + AESGCM(key).encrypt(h["nonce"], b"".join(d for _, d in parts), hdr))


def main(argv):
    if len(argv) >= 2 and argv[0] == "info":
        return cmd_info(argv[1])
    if len(argv) == 3 and argv[0] == "decrypt":
        return cmd_decrypt(argv[1], argv[2])
    if len(argv) == 5 and argv[0] == "decrypt" and argv[3] == "--table":
        return cmd_decrypt(argv[1], argv[2], argv[4])
    if len(argv) >= 3 and argv[0] == "encrypt":
        return cmd_encrypt(argv[1], argv[2:])
    sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
