#!/bin/sh
# Checks on the Linux host where Tab and Shift+Tab go around a shown popover: after the element that showed it (a
# popovertarget button), with what it holds, or in the document's order when none did.  The expected order is the
# one HTML gives the popover's focus scope.
# Last line: browser-popover-tab-order-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-popover-tab-order-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-popover-tab-order}
python=${PYTHON:-/usr/bin/python3}
name=browser-popover-tab-order-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]

# P1 is shown by I1 and holds n, which shows P2; E holds nothing to focus and is shown by ie; N is shown by no element.
PAGE = """<!DOCTYPE html><meta charset="utf-8"><body style="margin:0">
<button id=B1>x</button>
<div id=P1 popover tabindex=0><button id=c>x</button><button id=n popovertarget=P2>x</button></div>
<div id=P2 popover=manual><button id=d>x</button></div>
<div id=E popover=manual>nothing to focus</div>
<button id=B2>x</button>
<button id=I1 popovertarget=P1 tabindex=0>x</button>
<button id=B3>x</button>
<button id=ie popovertarget=E>x</button>
<button id=B4>x</button>
<div id=N popover=manual><button id=e>x</button></div>
<button id=B5>x</button>
<script>
function at() { var x = document.activeElement; return x.id || x.nodeName; }
addEventListener("keyup", function (event) { if (event.key === "Tab") console.log("= " + at()); }, true);
addEventListener("keydown", function (event) {
  if (event.key === "x") {
    I1.disabled = true;
    c.focus();
    console.log("x");
  }
  if (event.key === "y") {
    I1.disabled = false;
    P1.hidePopover();
    P1.showPopover();
    B1.focus();
    console.log("y");
  }
  if (event.key === "z") {
    P1.hidePopover();
    I1.click();
    I1.remove();
    B1.focus();
    console.log("z");
  }
});
I1.click(); n.click(); ie.click(); N.showPopover(); B1.focus();
</script>
"""

# Forward, then back again, by the invokers; then from a disabled invoker's popover, one reopened by no element, and one
# whose invoker has left the document.
FORWARD = "B2 I1 P1 c n d B3 ie B4 e B5".split()
BACK = "e B4 ie B3 d n c P1 I1 B2 B1".split()
NO_INVOKER = "P1 c n d B2 I1 B3".split()
LEFT = "P1 c n d B2 B3".split()

keys = ["Tab"] * len(FORWARD) + ["shift+Tab"] * len(BACK)
keys += ["x", "shift+Tab", "shift+Tab"]
keys += ["y"] + ["Tab"] * len(NO_INVOKER)
keys += ["z"] + ["Tab"] * len(LEFT)

expected = ["= " + x for x in FORWARD + BACK]
expected += ["x", "= P1", "= B2"]
expected += ["y"] + ["= " + x for x in NO_INVOKER]
expected += ["z"] + ["= " + x for x in LEFT]

path = os.path.join(work, "page.html")
with open(path, "w") as out:
    out.write(PAGE)
command = [browser, "--run", "--settle-ms=300", "--width=800", "--height=600", "--key=" + ",".join(keys), path]
result = subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=60)
got = result.stdout.splitlines()
if result.returncode != 0 or got != expected:
    print("FAIL (exit %d)\n  got      %s\n  expected %s" % (result.returncode, " | ".join(got), " | ".join(expected)))
    sys.exit(1)
PY
status=$?
if [ "$status" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
