#!/bin/sh
# Verifies that the per-engine split-class table stays bounded when a page
# mutates class attributes 100,000 times while hitting the selector parse cache,
# and that selectors exceeding 1,024 code units bypass the cache cleanly.
# Last line: browser-query-selector-class-cap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-query-selector-class-cap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-query-selector-class-cap-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-query-selector-class-cap.XXXXXX") || exit 1
fi
python=${PYTHON:-/usr/bin/python3}

"$python" -I - "$work" "$browser" "$name" <<'PY'
import os, subprocess, sys

work, browser, name = sys.argv[1], sys.argv[2], sys.argv[3]

def run_with_rss(tag, iters):
    path = os.path.join(work, tag + ".html")
    html = (
        '<!DOCTYPE html><meta charset="utf-8"><body>'
        '<div id="box" class="target"></div>'
        '<div id="longbox"></div>'
        '<script>\n'
        'var box = document.getElementById("box");\n'
        'var pad = "p".repeat(100);\n'
        'var hits = 0;\n'
        'var misses = 0;\n'
        'for (var i = 0; i < ' + str(iters) + '; i++) {\n'
        '  var has = (i & 1) === 0;\n'
        '  box.className = pad + "_" + i + (has ? " target" : " other");\n'
        '  var got = document.querySelector(".target");\n'
        '  if (has) {\n'
        '    if (got === box) hits++;\n'
        '  } else {\n'
        '    if (got === null) misses++;\n'
        '  }\n'
        '}\n'
        'var longCls = "c" + "x".repeat(1100);\n'
        'var lbox = document.getElementById("longbox");\n'
        'lbox.className = longCls;\n'
        'var longOk = (document.querySelector("." + longCls) === lbox) &&\n'
        '             (document.querySelectorAll("." + longCls).length === 1) &&\n'
        '             lbox.matches("." + longCls);\n'
        'var badThrew = false;\n'
        'try { document.querySelector("." + longCls + " >"); } catch (e) { badThrew = (e.name === "SyntaxError"); }\n'
        'console.log("RES", hits, misses, longOk, badThrew);\n'
        '</script></body>'
    )
    with open(path, "w", encoding="utf-8") as f:
        f.write(html)
    out_path = os.path.join(work, tag + ".out")
    err_path = os.path.join(work, tag + ".err")
    with open(out_path, "wb") as fout, open(err_path, "wb") as ferr:
        pid = os.fork()
        if pid == 0:
            os.dup2(fout.fileno(), 1)
            os.dup2(ferr.fileno(), 2)
            os.execv(browser, [browser, "--run", "--settle-ms=100", path])
        _, status, rusage = os.wait4(pid, 0)
    rc = os.waitstatus_to_exitcode(status)
    out = open(out_path, "r", encoding="utf-8", errors="replace").read()
    err = open(err_path, "r", encoding="utf-8", errors="replace").read()
    return rc, out, err, rusage.ru_maxrss

ok = True
rc1, out1, err1, rss1 = run_with_rss("cap_1k", 1000)
rc2, out2, err2, rss2 = run_with_rss("cap_100k", 100000)

if rc1 != 0 or "RES 500 500 true true" not in out1:
    print("FAIL cap_1k rc=%d out=%r err=%s" % (rc1, out1.strip(), err1[-400:]))
    ok = False
if rc2 != 0 or "RES 50000 50000 true true" not in out2:
    print("FAIL cap_100k rc=%d out=%r err=%s" % (rc2, out2.strip(), err2[-400:]))
    ok = False

delta_kib = rss2 - rss1
is_asan = "asan" in browser.lower()
limit_kib = 12288
print("ok: cap_1k rss=%d KiB, cap_100k rss=%d KiB, delta=%d KiB (limit=%s)" % (
    rss1, rss2, delta_kib, "skipped-under-asan-quarantine" if is_asan else ("%d KiB" % limit_kib)))
if not is_asan and delta_kib > limit_kib:
    print("FAIL rss growth too large: delta=%d KiB > %d KiB" % (delta_kib, limit_kib))
    ok = False

print("%s: %s" % (name, "PASS" if ok else "FAIL"))
sys.exit(0 if ok else 1)
PY
