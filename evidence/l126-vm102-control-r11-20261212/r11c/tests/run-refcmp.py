#!/usr/bin/env python3
"""run-refcmp.py MON S0_TUPLE - L126 R11c addendum 5 (a): the pre-submit comparison form ref_cmp() of l126-mon.py on the
real S0 refs of the R11b window (window-r11b/s0-tuple.json: AAVMF_CODE ro, two zvol disks, tb/mem 102.cfg cfg, esp/aux raw
disks).  Each case changes a copy of the S0 refs the way a stand event would and compares ref_cmp(S0) with ref_cmp(copy):
equal = the pre-submit sees no drift.  Stdout only; exit 0 only when every case gives its expected result."""
import copy, importlib.util, json, sys

spec = importlib.util.spec_from_file_location("mon", sys.argv[1])
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)
S0 = json.load(open(sys.argv[2]))["refs"]


def case(name, pick, change, want_equal):
    c = copy.deepcopy(S0)
    n = 0
    for r in c:
        if pick(r):
            change(r)
            n += 1
    assert n, f"{name}: no ref fits"
    eq = m.ref_cmp(S0) == m.ref_cmp(c)
    ok = eq == want_equal
    print(f"{'PASS' if ok else 'FAIL'} {name}: {n} ref(s) changed; ref_cmp equal={eq} (want {want_equal})")
    return ok


def setk(k, v):
    return lambda r: r.__setitem__(k, v(r[k]))


cfg = lambda r: r["role"] == "cfg"
res = [
    case("restart rewrite: both cfg with new ino and mtime_ns, same bytes (R11b A1 -> B1)", cfg,
         lambda r: (setk("ino", lambda v: v + 375)(r), setk("mtime_ns", lambda v: v + 2287 * 10**9)(r)), True),
    case("cfg on another dev, same bytes", cfg, setk("dev", lambda v: v + 1), True),
    case("cfg content change (sha256)", lambda r: cfg(r) and "tb/" in r["path"], setk("sha256", lambda v: "0" * 64), False),
    case("cfg size change", lambda r: cfg(r) and "mem/" in r["path"], setk("size", lambda v: v + 1), False),
    case("cfg resolves elsewhere (real)", lambda r: cfg(r) and "tb/" in r["path"], setk("real", lambda v: v + ".other"), False),
    case("immutable fw rewritten (ino)", lambda r: r["identity"] == "immutable", setk("ino", lambda v: v + 1), False),
    case("immutable fw touched (mtime_ns)", lambda r: r["identity"] == "immutable", setk("mtime_ns", lambda v: v + 1), False),
    case("zvol disk node replaced (ino)", lambda r: r["role"] == "disk" and r["kind"] == "block", setk("ino", lambda v: v + 1), False),
    case("raw disk file replaced (ino)", lambda r: r["role"] == "disk" and r["kind"] == "file", setk("ino", lambda v: v + 1), False),
]
print(f"SUMMARY {sum(res)}/{len(res)} as expected")
sys.exit(0 if all(res) else 1)
