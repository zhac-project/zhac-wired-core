#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Writes the ok-* and gen-* seeds of the fuzz targets into test/fuzz/seeds/<target>/.

    python3 test/fuzz/gen_seeds.py

regress-* seeds (a fuzz finding's input, committed by hand) are never touched. Python standard library only, except
that tools/zhac_backup.py (whose pack() writes the backup header) imports `cryptography`, as test/host/backup does.
"""
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SEEDS = os.path.join(HERE, "seeds")
LIMIT = 65536   # all seeds of a target together (the replay driver enforces it)


def load_backup_tool():
    sys.dont_write_bytecode = True   # no tools/__pycache__ from a seed run
    spec = importlib.util.spec_from_file_location("zhac_backup", os.path.join(HERE, "..", "..", "tools", "zhac_backup.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def le16(x): return struct.pack("<H", x)
def le32(x): return struct.pack("<I", x)


# ---- ota_header: [file_len LE16][file][events] -----------------------------------------------------------------

def ota_file(prefix=0, payload=100, tail=0, hlen=56, total=0, hver=0x0100):
    """test/host/device_ota/harness.cpp ota_file()."""
    v = bytearray(b"\xA5" * (prefix + hlen + payload + tail))
    v[prefix:prefix + 4] = le32(0x0BEEF11E)
    v[prefix + 4:prefix + 6] = le16(hver)
    v[prefix + 6:prefix + 8] = le16(hlen)
    v[prefix + 8:prefix + 10] = le16(0)          # field control
    v[prefix + 10:prefix + 12] = le16(0x117C)    # manufacturer
    v[prefix + 12:prefix + 14] = le16(0x2101)    # image type
    v[prefix + 14:prefix + 18] = le32(0x23086631)  # file version
    v[prefix + 18:prefix + 20] = le16(2)         # stack version
    v[prefix + 52:prefix + 56] = le32(total or hlen + payload)
    return bytes(v)


def query(manuf=0x117C, image_type=0x2101, version=0x23086630):
    """A Query Next Image frame: frame control, sequence, command 1, no hardware version, then the payload."""
    return b"\x01\x00\x01\x00" + le16(manuf) + le16(image_type) + le32(version)


def ev_query(**kw): return b"\x00" + query(**kw)
def ev_start(**kw): return b"\x01" + query(**kw)
def ev_block(off): return b"\x02" + le32(off)
def ev_end(status): return bytes([3, status])
def ev_tick(sec): return b"\x04" + le16(sec)
EV_CANCEL, EV_FAIL = b"\x05", b"\x06"


def ota(file, events=b""):
    return le16(len(file)) + file + events


def ota_seeds():
    f = ota_file()
    return {
        "ok-file": ota(f, ev_query() + ev_start() + ev_block(64) + ev_block(128) + ev_block(156) + ev_end(0)),
        "ok-query": ota(b"", ev_query()),
        "gen-prefix": ota(ota_file(3), ev_query(version=0x23086640)),
        "gen-tail": ota(ota_file(0, 100, 40)),
        "gen-hlen69": ota(ota_file(0, 100, 0, 69)),
        "gen-past-end": ota(ota_file(5, 100, 0, 56, 157)),
        "gen-bad-version": ota(ota_file(0, 100, 0, 56, 0, 0x0200)),
        "gen-silent": ota(f, ev_query() + ev_start() + ev_tick(601)),
        "gen-cancel": ota(b"", EV_CANCEL + EV_FAIL),
    }


# ---- backup_header: [selector][body] ---------------------------------------------------------------------------

SIZES = (0x10000, 0x20000, 0x100000, 0x200000)
NAMES = ("nvs", "zb_storage", "zhac_data", "scripts")


def sample_header(tool, **over):
    """test/host/backup/harness.cpp sample_header()."""
    h = {"kdf_iter": 100000, "salt": bytes(0x10 + i for i in range(16)), "nonce": bytes(0x40 + i for i in range(12)),
         "created": 1795000000, "nwk_fc": 0x01020304, "key_check": bytes(0xA0 + i for i in range(16)),
         "chip": "esp32p4", "fw": "v2026111903-4-gee80888", "host": "zhac", "parts": list(zip(NAMES, SIZES))}
    h.update(over)
    return tool.pack(h)


def stage(n=4):
    """backup_format.h pack(Stage) (216 bytes), as test/host/backup/harness.cpp sample_stage()."""
    def s(v, n):
        v = v.encode()[:n - 1]
        return v + b"\0" * (n - len(v))
    b = b"ZHACRS01" + le32(0xFFFFFFFF) + le32(0x00ABCDEF) + le16(n) + b"\0\0" + bytes(range(32))
    off = 4096
    for name, size in list(zip(NAMES, SIZES))[:n]:
        b += s(name, 16) + le32(size) + le32(off)
        off += size
    b += b"\0" * (148 - len(b))
    b += s("v2026111903-4-gee80888", 32) + s("zhac", 32) + le32(1795000000)
    assert len(b) == 216
    return b


def hub(sizes=SIZES):
    return b"".join(le32(x) for x in sizes)


def backup_seeds(tool):
    hdr = sample_header(tool)
    return {
        "ok-header": b"\x00" + hdr + hub(),
        "gen-two-parts": b"\x00" + sample_header(tool, parts=list(zip(NAMES, SIZES))[:2]) + hub(),
        "gen-scripts-skip": b"\x00" + hdr + hub((0x10000, 0x20000, 0x100000, 0x80000)),
        "gen-nvs-larger": b"\x00" + hdr + hub((0x20000, 0x20000, 0x100000, 0x200000)),
        "gen-newer-fw": b"\x00" + sample_header(tool, fw="v2026121701") + hub(),
        "gen-short": b"\x00" + hdr[:10],
        "gen-total-wrap": b"\x00" + sample_header(tool, parts=[(n, 0xFFFFF000) for n in NAMES]) + hub(),
        "ok-stage": b"\x01" + stage(),
        "gen-stage-erased": b"\x01" + b"\xFF" * 216,
        "ok-fc": b"\x02" + le32(1000) + le32(1795000000) + le32(1795003600) + le32(0) + b"v2026121601\0v2026111903\0",
    }


def write(target, seeds):
    d = os.path.join(SEEDS, target)
    os.makedirs(d, exist_ok=True)
    for name in os.listdir(d):   # the generated ones only: regress-* stay
        if name.startswith(("ok-", "gen-")):
            os.remove(os.path.join(d, name))
    total = 0
    for name, data in sorted(seeds.items()):
        with open(os.path.join(d, name), "wb") as f:
            f.write(data)
    for name in os.listdir(d):
        total += os.path.getsize(os.path.join(d, name))
    if total > LIMIT:
        sys.exit("%s: seeds are %d bytes in all, over %d" % (target, total, LIMIT))
    print("%s: %d seeds, %d bytes" % (target, len(os.listdir(d)), total))


if __name__ == "__main__":
    write("ota_header", ota_seeds())
    write("backup_header", backup_seeds(load_backup_tool()))
