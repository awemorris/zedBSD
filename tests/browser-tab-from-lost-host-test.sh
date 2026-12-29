#!/bin/sh
# Checks on the Linux host that Tab and Shift+Tab follow the sequential focus
# navigation starting point after the focused element is hidden, disabled,
# blurred, removed, replaced, or after a mouse press on non-focusable content,
# including subsequent sibling/parent removals, shadow trees, and same-origin
# iframes.  Expected targets match Chromium 156.
# Last line: browser-tab-from-lost-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-tab-from-lost-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-tab-from-lost}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-tab-from-lost-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

SCRIPT = """
function E(i){return document.getElementById(i)}
function at(x){return x?(x.id||x.nodeName):"null"}
function hook(d){d.addEventListener("keyup",function(e){if(e.key!=="Tab")return;var x=d.activeElement;while(x&&x.shadowRoot&&x.shadowRoot.activeElement)x=x.shadowRoot.activeElement;console.log("= "+at(x))},true)}
hook(document);
"""

BASE = "<button id=a>a</button><p id=p><button id=x>x</button></p><p id=t>text</p><button id=b>b</button><button id=c>c</button>"
LAST = "<button id=a>a</button><button id=b>b</button><button id=x>x</button>"


def check(name, body, script, keys, expected, click=None):
    global failures
    path = os.path.join(work, name + ".html")
    with open(path, "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><body style="margin:0">%s<script>%s%s</script>' % (body, SCRIPT, script))
    command = [browser, "--run", "--settle-ms=300", "--width=800", "--height=600"]
    if click is not None:
        command.append("--click=" + click)
    command.append("--key=" + ",".join(keys))
    result = subprocess.run(command + [path], capture_output=True, text=True, errors="replace", timeout=60)
    got = " | ".join(result.stdout.splitlines())
    if result.returncode == 0 and got == expected:
        print("ok: " + name)
        return
    print("FAIL: %s (exit %d)\n  got      %s\n  expected %s" % (name, result.returncode, got, expected))
    failures += 1


def both(name, body, script, forward, back, click=None):
    fwd = forward.split()
    bwd = back.split()
    check(name, body, script, ["Tab"] * len(fwd), " | ".join("= " + x for x in fwd), click=click)
    check(name + "-back", body, script, ["shift+Tab"] * len(bwd), " | ".join("= " + x for x in bwd), click=click)


# Hiding or disabling the focused element or its container.
both("display-none", BASE, 'E("x").focus();E("x").style.display="none"', "b", "a")
both("visibility-hidden", BASE, 'E("x").focus();E("x").style.visibility="hidden"', "b", "a")
both("disabled", BASE, 'E("x").focus();E("x").disabled=true', "b", "a")
both("parent-display-none", BASE, 'E("x").focus();E("p").style.display="none"', "b", "a")

# Removing the focused element, its container, or replacing its content.
both("remove-x", BASE, 'E("x").focus();E("x").remove()', "b", "a")
both("remove-p", BASE, 'E("x").focus();E("p").remove()', "b", "a")
both("clear-innerhtml", BASE, 'E("x").focus();E("p").innerHTML=""', "b", "a")
both("replace-innerhtml", BASE, 'E("x").focus();E("p").innerHTML="<button id=n1>n1</button><button id=n2>n2</button>"', "n1", "a")
both("replace-with", BASE, 'E("x").focus();var r=document.createElement("button");r.id="r";r.textContent="r";E("p").replaceWith(r)', "r", "a")

# Blurring, negative tabindex hidden, and positive tabindex hidden.
both("blur", BASE, 'E("x").focus();E("x").blur()', "b", "a")
both("neg-tabindex-hide", BASE, 'E("x").tabIndex=-1;E("x").focus();E("x").style.display="none"', "b", "a")
both("pos-tabindex-hide", BASE, 'E("x").tabIndex=1;E("c").tabIndex=2;E("x").focus();E("x").style.display="none"', "c", "BODY")

# Last element hidden (wraps once forward) vs removed (leaves page, next Tab starts at first).
both("last-display-none", LAST, 'E("x").focus();E("x").style.display="none"', "a", "b")
both("last-remove", LAST, 'E("x").focus();E("x").remove()', "BODY a", "b")

# Clicking a non-focusable text paragraph moves the starting point there.
CLICK_BODY = "<button id=a>a</button><p id=p><button id=x>x</button></p><p id=t style='position:fixed;left:0;top:100px;width:200px;height:40px;margin:0'>text</p><button id=b>b</button><button id=c>c</button>"
both("click-text", CLICK_BODY, 'E("x").focus()', "b", "x", click="20,120")

# Removing adjacent siblings or parent after the focused element is removed.
SIB = "<button id=a>a</button><div id=d><button id=s0>s0</button><button id=s1>s1</button><button id=x>x</button><button id=s2>s2</button></div><button id=b>b</button>"
both("remove-then-prev-sibling", SIB, 'E("x").focus();E("x").remove();E("s1").remove()', "s2", "s0")
both("remove-then-all-prev", SIB, 'E("x").focus();E("x").remove();E("s1").remove();E("s0").remove()', "s2", "a")
both("remove-then-parent", "<button id=a>a</button><div id=d><button id=x>x</button></div><button id=b>b</button>", 'E("x").focus();E("x").remove();E("d").remove()', "b", "a")

# Removing a focused button inside a shadow root (middle and last).
SHADOW = "<button id=a>a</button><div id=h></div><button id=b>b</button>"
both("shadow-remove", SHADOW, 'var s=E("h").attachShadow({mode:"open"});s.innerHTML="<button id=s1>s1</button><button id=x>x</button><button id=s2>s2</button>";s.getElementById("x").focus();s.getElementById("x").remove()', "s2", "s1")
both("shadow-remove-last", SHADOW, 'var s=E("h").attachShadow({mode:"open"});s.innerHTML="<button id=s1>s1</button><button id=x>x</button>";s.getElementById("x").focus();s.getElementById("x").remove()', "b", "s1")

# Hiding a focused button inside a same-origin iframe.
FRAME = "<button id=B1>B1</button><iframe id=k srcdoc='<button id=a>a</button><button id=x>x</button><button id=b>b</button><script>parent.hook(document)</script>'></iframe><button id=B2>B2</button>"
both("iframe-hide", FRAME, 'onload=function(){var ix=E("k").contentDocument.getElementById("x");ix.focus();ix.style.display="none"}', "b", "a")

print("%d failed" % failures)
sys.exit(1 if failures else 0)
PY
status=$?
if [ "$status" -eq 0 ]; then echo "browser-tab-from-lost-host-test: PASS"; exit 0; fi
echo "browser-tab-from-lost-host-test: FAIL"
exit 1
