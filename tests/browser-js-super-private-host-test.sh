#!/bin/sh
# Checks on the Linux host that private member access on super (super.#x) is an
# early SyntaxError in eval, new Function, and <script>, including inside
# lazily-parsed class methods, while super.x, super[0], #x in super.y, and
# this.#x remain valid.
# Last line: browser-js-super-private-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-super-private-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-super-private}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-js-super-private-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import json, os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1

CASES = [
    ("class A{#x;m(){super.#x()}}", "SyntaxError"),
    ("class A{#x;m(){()=>super.#x}}", "SyntaxError"),
    ("class A{#x;m(){return super.#x}}", "SyntaxError"),
    ("class A{#x;static{super.#x=1}}", "SyntaxError"),
    ("class A{#x=super.#x}", "SyntaxError"),
    ("class A{#x;m(){super[0]}}", "ok"),
    ("class A{#x;m(){super.x()}}", "ok"),
    ("class A{#x;m(){super.#x`a`}}", "SyntaxError"),
    ("class A{#x;m(){super.#x.y}}", "SyntaxError"),
    ("class A{#x;m(){super.#x++}}", "SyntaxError"),
    ("class A{#x;m(){new super.#x}}", "SyntaxError"),
    ("class A{#x;m(){(super.#x)()}}", "SyntaxError"),
    ("class A{#x;m(){[super.#x]=[1]}}", "SyntaxError"),
    ("class A{#x;m(){`${super.#x}`}}", "SyntaxError"),
    ("class A{#x;m(){#x in super.y}}", "ok"),
    ("class A{#x;m(){return this.#x}}", "ok"),
    ("({m(){super.#x()}})", "SyntaxError"),
]

for lazy in ("0", "1", "2"):
    env = os.environ.copy()
    env["BROWSER_JS_LAZY"] = lazy

    # Test eval and new Function in browser --js.
    js_path = os.path.join(work, "eval_fn_%s.js" % lazy)
    with open(js_path, "w") as f:
        f.write("const cases = %s;\n" % json.dumps(CASES))
        f.write(
            'for (const [src, want] of cases) {\n'
            '  let r1 = "ok"; try { (0, eval)(src); } catch (e) { r1 = e.name; }\n'
            '  let r2 = "ok"; try { new Function(src); } catch (e) { r2 = e.name; }\n'
            '  print("CHK eval|" + src + "|" + r1 + "|" + want);\n'
            '  print("CHK fn|" + src + "|" + r2 + "|" + want);\n'
            '}\n'
        )
    res = subprocess.run([browser, "--js", js_path], env=env, capture_output=True, text=True, timeout=30)
    lines = [l[4:] for l in res.stdout.splitlines() if l.startswith("CHK ")]
    mismatches = []
    for l in lines:
        mode, src, got, want = l.split("|", 3)
        if got != want:
            mismatches.append((mode, src, got, want))
    check(res.returncode == 0 and len(lines) == 2 * len(CASES) and not mismatches,
          "eval and new Function (BROWSER_JS_LAZY=%s): %d/%d ok%s" % (
              lazy, len(lines) - len(mismatches), 2 * len(CASES),
              "" if not mismatches else " mismatches=%r" % (mismatches[:3],)))

    # Test <script> early error in HTML page (must reject before any side effect).
    html_parts = ["<!DOCTYPE html><script>window.log=[];window.addEventListener('error',function(e){window.log.push('ERR:'+e.error.name)});</script>"]
    for idx, (src, want) in enumerate(CASES):
        html_parts.append(
            "<script>{window.log.push('RUN:%d');%s}</script>" % (idx, src)
        )
    html_parts.append("<script>console.log('CHK ' + JSON.stringify(window.log));</script>")
    html_path = os.path.join(work, "script_%s.html" % lazy)
    with open(html_path, "w") as f:
        f.write("\n".join(html_parts))
    res = subprocess.run([browser, "--run", "--width=320", "--height=240", html_path],
                         env=env, capture_output=True, text=True, timeout=30)
    chk = [l[4:] for l in res.stdout.splitlines() if l.startswith("CHK ")]
    expected_log = []
    for idx, (_, want) in enumerate(CASES):
        if want == "ok":
            expected_log.append("RUN:%d" % idx)
        else:
            expected_log.append("ERR:SyntaxError")
    got_log = json.loads(chk[0]) if chk else None
    check(res.returncode == 0 and got_log == expected_log,
          "<script> early SyntaxError (BROWSER_JS_LAZY=%s)%s" % (
              lazy, "" if got_log == expected_log else " got=%r expected=%r" % (got_log, expected_log)))

if failures == 0:
    print("browser-js-super-private-host-test: PASS")
else:
    print("browser-js-super-private-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
