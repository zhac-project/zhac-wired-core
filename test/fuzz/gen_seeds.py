#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Writes the ok-* and gen-* seeds of the fuzz targets into test/fuzz/seeds/<target>/.

    python3 test/fuzz/gen_seeds.py

regress-* seeds (a fuzz finding's input, committed by hand) are never touched. Python standard library only, except
that tools/zhac_backup.py (whose pack() writes the backup header) imports `cryptography`, as test/host/backup does.
The rules seeds read the string literals of the sibling zhac-components checkout's simple_rules host tests
(ZHAC_COMPONENTS, the `components` directory, overrides ../zhac-components/components).
"""
import glob
import importlib.util
import os
import re
import struct
import sys
import zlib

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


# ---- zb_import: [selector][body] -------------------------------------------------------------------------------
# The JSON is built as test/host/zb_import/harness.cpp does (kNet, kDev1, mk, dev); only the fake key.

KEY_HEX = "000102030405060708090a0b0c0d0e0f"
NET = ('"network":{"coordinator_ieee":"00124b0012345678","pan_id":"1a62","extended_pan_id":"dddddddddddddddd",'
       '"channel":11,"network_key":"%s","network_key_seq":0,"nwk_frame_counter":123456}' % KEY_HEX)
DEV1 = ('{"ieee":"00158d0001234567","nwk":"c9e8","name":"Kitchen door","type":"end_device","manufacturer":"LUMI",'
        '"manufacturer_code":4447,"model":"lumi.sensor_magnet.aq2","power_source":"battery",'
        '"endpoints":[{"ep":1,"profile":260,"device_id":24321,"in":[0,3,6],"out":[0,4]}]}')


def mk(devs, net=NET, created="1765900000"):
    return ('{"format":"zhac-network-import","version":1,"source":"zigbee2mqtt","created":' + created + "," + net +
            ',"devices":[' + devs + "]}")


def sample(): return mk(DEV1)


def dev(i, endpoints='[{"ep":1,"in":[0],"out":[]}]'):
    """A router (even i) or end device (odd i) with an endpoint, ieee 00158d00000000NN."""
    return ('{"ieee":"00158d00000000%02x","nwk":"%04x","name":"d%d","type":"%s","endpoints":%s}' %
            (i, 0x1000 + i, i, "end_device" if i % 2 else "router", endpoints))


def import_stage():
    """zb_import_stage.h encode_stage(): coordinator 00124b0012345678, PAN 1a62, extended PAN dddddddddddddddd, channel 11,
    key 00..0f, update id 4, min_fc 223456; the 64-bit numbers little-endian, then the CRC-32 of the first 48 bytes."""
    b = (b"ZHACIM02" + struct.pack("<Q", 0x00124B0012345678) + le16(0x1A62) + struct.pack("<Q", 0xDDDDDDDDDDDDDDDD) +
         bytes([11]) + bytes(range(16)) + bytes([4]) + le32(223456))
    assert len(b) == 48
    return b + le32(zlib.crc32(b))


def zb_import_seeds():
    return {
        "ok-sample": b"\x00" + sample().encode(),
        "gen-ten": b"\x00" + mk(",".join(dev(i) for i in range(10))).encode(),
        "gen-no-endpoints": b"\x00" + mk(dev(0, "[]")).encode(),
        "gen-clusters-cut": b"\x00" + mk(dev(0, '[{"ep":1,"in":[%s],"out":[]}]' % ",".join(map(str, range(20))))).encode(),
        "gen-names-cut": b"\x00" + mk(DEV1.replace("Kitchen door", "n" * 40).replace("lumi.sensor_magnet.aq2", "m" * 40)).encode(),
        "gen-escapes": b"\x00" + mk(DEV1.replace("Kitchen door", 'q\\"b\\\\ é Кухня')).encode(),
        "gen-zha": b"\x00" + sample().replace("zigbee2mqtt", "zha").encode(),
        "ok-apply": b"\x01" + ('{"confirm":"IMPORT","import":' + sample() + "}").encode(),
        "gen-apply-bare": b"\x01" + sample().encode(),
        "ok-stage": b"\x02" + import_stage(),
    }


# ---- ws_json: [f][body]; the call is (f & 0x3f) % 5, the flags 0x40 (keep) and 0x80 (skip bad rows) ---------------

# main/test/host/test_alarm_core.cpp config_json(), the API form (a Cyrillic profile name included)
ALARM_API = """{"profiles":[
      {"id":"flood","name":"Flood","class":"water","siren_time":60,"notify_arm":true,
       "sensors":[{"ieee":"0x00158D0001020304"}],
       "outputs":[{"ieee":"0x00158D0005060708","kind":"state","value":"off","keep":true},
                  {"ieee":"0x00158D00090A0B0C","kind":"warning","mode":"emergency"}]},
      {"id":"night","name":"Ніч","class":"intrusion","role":"night","trigger_delay":20,
       "sensors":[{"ieee":"0x00158D0001020304","entry":true},{"ieee":"0x1"}]}],
     "keypads":[{"ieee":"0x10","trusted":true}],"codes":["1234"]}"""

# the stored form as alarm_cfg_pack writes it: 2 profiles, 2 sensors, 3 outputs (state, warning, alarm), a keypad and a
# code, so that the unpack paths of the "o", "k" and "c" rows are reached (the config is the API form's flood and night
# profiles, plus an alarm output; packed once with alarm_cfg_pack, and alarm_cfg_unpack reads it back)
ALARM_PACKED = ('{"v":2,"p":[["flood","Flood",2,0,0,0,60,1],["night","Night",0,3,0,20,180,0]],'
                '"s":[["00158D0001020304",3,2],["0000000000000001",2,0]],'
                '"o":[[0,"00158D0005060708",2,"","",0,1],[0,"00158D00090A0B0C",0,"emergency","high",1,0],'
                '[1,"00158D00090A0B0D",1,"bell","high",0,0]],"k":[["0000000000000010",1]],"c":["1234"]}')

# the stored form: test_alarm_core.cpp stored_config_shape(), one that reads and the refusals
ALARM_STORED = [
    '{"v":2,"p":[["a","A",0,0,0,0,180,0,"later"]],"s":[["0000000000000001",1,0,9]],"zz":[1]}',
    '{"v":2,"p":[]}',
    '{"v":3,"p":[]}',
    '{"p":[]}',
    '{"v":2,"p":[["a","A",5,0,0,0,180,0]]}',
    '{"v":2,"p":[["a","A",0,4,0,0,180,0]]}',
    '{"v":2,"p":[["a","A",0,0,0,0,180,0]],"o":[[1,"0000000000000005",0,"burglar","high",1,0]]}',
    '{"v":2,"p":[["a","A",0,0,0,0,180,0]],"o":[[0,"0000000000000005",3,"","",0,0]]}',
    '{"v":2,"p":[["a","A",0,0,0,0,180,0]],"o":[[0,"0000000000000005",1,"0123456789012345678901234","",0,0]]}',
    '{"v":2,"p":[["a","A",0,0,0,0,180,0]],"s":[["5",1,0]]}',
    '{"v":2,"p":[["a","A",0,0,0,0,180,0]],"c":["12"]}',
]


def opt_key(ieee):
    """main/device_options_key.h opt_key(): 'o' + the address in 13 base-32 digits."""
    digits = "0123456789abcdefghijklmnopqrstuv"
    return "o" + "".join(digits[(ieee >> (5 * i)) & 31] for i in range(12, -1, -1))


def ws_json_seeds():
    seeds = {
        "ok-alarm-api": b"\x00" + ALARM_API.encode(),
        "gen-alarm-empty": b"\x00" + b'{"profiles":[]}',
        "gen-alarm-empty-keep": b"\x40" + b'{"profiles":[]}',
        "ok-alarm-stored": b"\x01" + ALARM_STORED[0].encode(),
        "ok-alarm-stored-packed": b"\x01" + ALARM_PACKED.encode(),
        "ok-user-io": b"\x02" + b'{"pins":[{"gpio":21,"mode":"out","name":"relay"}]}',
        "gen-user-io-skip": b"\x82" + (b'{"pins":[{"gpio":21,"mode":"out","name":"relay"},{"gpio":99,"mode":"out","name":"bad"},'
                                       b'{"gpio":22,"mode":"in","name":"button"}]}'),
        "ok-transition": b"\x03" + b'{"transition":1.5}',
        "ok-opt-key": b"\x04" + opt_key(0x00158D0001234567).encode(),
        "gen-opt-key-high": b"\x04" + b"o" + b"v" * 13,
    }
    for i, j in enumerate(ALARM_STORED[1:], 1):
        seeds["gen-alarm-stored-%d" % i] = b"\x01" + j.encode()
    for i, t in enumerate(("null", "6553.4", "6553.5", '"1"', "{}")):
        seeds["gen-transition-%d" % i] = b"\x03" + ('{"transition":%s}' % t).encode()
    return seeds


# ---- rules: [selector][text]; selector & 1: 0 a DSL rule, 1 an expression ---------------------------------------

def c_strings(src):
    """The string literals of a C++ source, unescaped (\\" \\\\ \\n \\t); comments and character literals skipped."""
    esc = {"n": "\n", "t": "\t", '"': '"', "\\": "\\", "'": "'", "0": "\0"}
    i, n = 0, len(src)
    while i < n:
        if src.startswith("//", i):
            i = src.find("\n", i)
            i = n if i < 0 else i
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            i = n if j < 0 else j + 2
        elif src[i] == "'":
            i += 1
            while i < n and src[i] != "'":
                i += 2 if src[i] == "\\" else 1
            i += 1
        elif src[i] == '"' and src[i - 1] == "R":   # a raw string: R"delim( ... )delim"
            m = re.match(r'"([^(\s]*)\(', src[i:])
            end = src.find(")" + m.group(1) + '"', i)
            yield src[i + m.end():end]
            i = end + len(m.group(1)) + 2
        elif src[i] == '"':
            j, out = i + 1, []
            while src[j] != '"':
                if src[j] == "\\":
                    out.append(esc.get(src[j + 1], src[j:j + 2]))
                    j += 2
                else:
                    out.append(src[j])
                    j += 1
            yield "".join(out)
            i = j + 1
        else:
            i += 1


def literals(files):
    out = set()
    for f in files:
        with open(f, encoding="utf-8") as fh:
            out.update(c_strings(fh.read()))
    return out


def rules_seeds():
    c = os.environ.get("ZHAC_COMPONENTS") or os.path.join(HERE, "..", "..", "..", "zhac-components", "components")
    tests = os.path.join(c, "simple_rules", "test", "host")
    seeds = {"ok-dsl": b"\x00ON x#a=1 DO log m ENDON", "ok-expr": b"\x01%value%/(%value%-1)"}
    # every rule text of the tests, at most 150 of them, evenly spread over the sorted list
    rules = sorted(s for s in literals(sorted(glob.glob(os.path.join(tests, "test_*.cpp")))) if s.startswith("ON ") and
                   len(s.encode()) <= 1023)
    rules = [rules[k * len(rules) // 150] for k in range(150)] if len(rules) > 150 else rules
    for k, s in enumerate(rules):
        seeds["gen-dsl-%03d" % k] = b"\x00" + s.encode()
    exprs = sorted(s for s in literals([os.path.join(tests, "test_expr_eval.cpp")]) if 1 <= len(s.encode()) <= 47)
    for k, s in enumerate(exprs):
        seeds["gen-expr-%03d" % k] = b"\x01" + s.encode()
    return seeds


# ---- device_cmd: [f][body]; f bit 0 also converts the body as one value, bits 1-2 pick the transition --------------

def device_cmd_seeds():
    return {
        "ok-set": b'\x00{"state":"ON","brightness":200}',
        "gen-color": b'\x00{"color":{"x":0.3,"y":0.3}}',
        "gen-gradient": b'\x00{"gradient":["#ff0000","#00ff00"],"gradient_style":"linear"}',
        "gen-transition-only": b'\x00{"transition":2}',
        "gen-17-keys": b"\x00{" + ",".join('"k%d":%d' % (i, i) for i in range(17)).encode() + b"}",
        "gen-numbers": b'\x00{"state":true,"level":1e40,"n":-9223372036854775808}',
        "gen-long-text": b'\x00{"effect":"' + b"a" * 1100 + b'"}',
        "gen-array-root": b"\x00[1,2]",
        "gen-value-root": b'\x01{"a":[1,{"b":2}]}',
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
    write("zb_import", zb_import_seeds())
    write("ws_json", ws_json_seeds())
    write("rules", rules_seeds())
    write("device_cmd", device_cmd_seeds())
