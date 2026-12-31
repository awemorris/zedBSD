#!/bin/sh
# Checks on the Linux host where Tab and Shift+Tab go from a focused element with tabindex=-1, which is no stop of the
# order, or from inside a shadow host with one: on from where it stands to the next or the previous stop in the tree's
# order, in the document, in a shadow tree and in an iframe.  What is expected is what Chromium 156 does with the same keys, but where a comment says.
# Last line: browser-tab-start-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-tab-start-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-tab-start}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-tab-start-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

# The release of each key says what has the focus (its id, with + when a radio button is checked and - when not).
SCRIPT = """
function E(i){return document.getElementById(i)}
function at(x){return (x.id||x.nodeName)+(x.type==="radio"?(x.checked?"+":"-"):"")}
function hook(d){d.addEventListener("keyup",function(e){if(e.key!=="Tab")return;var x=d.activeElement;while(x&&x.shadowRoot&&x.shadowRoot.activeElement)x=x.shadowRoot.activeElement;console.log("= "+at(x))},true)}
hook(document);
"""


def button(name, extra=""):
    return "<button id=%s %s>x</button>" % (name, extra)


def radio(name, extra=""):
    return "<input type=radio id=%s name=n %s>" % (name, extra)


def check(name, body, script, keys, expected):
    global failures
    path = os.path.join(work, name + ".html")
    with open(path, "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><body style="margin:0">%s<script>%s%s</script>' % (body, SCRIPT, script))
    command = [browser, "--run", "--settle-ms=300", "--width=800", "--height=600", "--key=" + ",".join(keys)]
    result = subprocess.run(command + [path], capture_output=True, text=True, errors="replace", timeout=60)
    got = " | ".join(result.stdout.splitlines())
    if result.returncode == 0 and got == expected:
        print("ok: " + name)
        return
    print("FAIL: %s (exit %d)\n  got      %s\n  expected %s" % (name, result.returncode, got, expected))
    failures += 1


def both(name, body, script, forward, back):
    check(name, body, script, "Tab Tab".split()[:len(forward.split())], " | ".join("= " + x for x in forward.split()))
    check(name + "-back", body, script, "shift+Tab shift+Tab".split()[:len(back.split())], " | ".join("= " + x for x in back.split()))


# From a button with tabindex=-1, in the middle, at the ends and among positive tabindexes.
both("negative", button("B1") + button("x", "tabindex=-1") + button("B2") + button("B3"), 'E("x").focus()', "B2 B3", "B1 BODY")
check("negative-last", button("B1") + button("x", "tabindex=-1"), 'E("x").focus()', ["Tab"], "= B1")
check("negative-first", button("x", "tabindex=-1") + button("B1"), 'E("x").focus()', ["shift+Tab"], "= BODY")
check("negative-tree-order", button("x", "tabindex=-1") + button("p", "tabindex=5") + button("z"), 'E("x").focus()', "Tab Tab".split(), "= p | = z")
both("negative-radio", button("B1") + radio("a") + radio("b", "tabindex=-1 checked") + radio("c") + button("B2"), 'E("b").focus()', "B2", "B1")

# The same in a shadow tree.
SHADOW = button("B1") + "<div id=h></div>" + button("B2")
ATTACH = "var s=E(\"h\").attachShadow({mode:\"open\"});s.innerHTML='%s';s.getElementById(\"x\").focus()"
both("shadow", SHADOW, ATTACH % (button("a") + button("x", "tabindex=-1") + button("b")), "b B2", "a B1")
# Chromium goes back to the first of the shadow tree's own here; on from the host, as from any other scope, is what is
# done.
both("shadow-last", SHADOW, ATTACH % (button("a") + button("x", "tabindex=-1")), "B2", "a")

# From a stop in the shadow tree of a host with tabindex=-1, which Tab does not go into: the rest of that tree in its own
# order, then on from where the host stands (the standard's tests of the order across shadow trees expect it).
AWAY = button("B1") + "<div id=h tabindex=-1></div>" + button("B2")
both("negative-host", AWAY, ATTACH % (button("a") + button("x") + button("b")), "b B2", "a B1")
check("negative-host-last", AWAY, ATTACH % button("x"), ["Tab"], "= B2")
check("negative-host-order", AWAY, ATTACH % (button("x", "tabindex=2") + button("a", "tabindex=1") + button("b", "tabindex=3")), "Tab Tab".split(), "= b | = B2")
check("negative-host-passed", AWAY, 'E("h").attachShadow({mode:"open"}).innerHTML="%s";E("B1").focus()' % button("a"), ["Tab"], "= B2")

# The same in an iframe.
FRAME = button("B1") + "<iframe id=k srcdoc='%s<script>parent.hook(document)</script>'></iframe>" + button("B2")
both("iframe", FRAME % (button("a") + button("x", "tabindex=-1") + button("b")), 'onload=function(){E("k").contentDocument.getElementById("x").focus()}', "b B2", "a B1")

# A fragment navigation: Tab goes on from the element it went to, which takes the focus when it can.
SKIP = button("B1") + "<a href=#m id=l>x</a>" + button("B2") + "<main id=m %s>text" + button("B3") + "</main>" + button("B4")
NOW = ';console.log("at "+at(document.activeElement))'
check("fragment", SKIP % "", 'E("l").focus();E("l").click()' + NOW, ["Tab"], "at BODY | = B3")
check("fragment-focusable", SKIP % "tabindex=-1", 'E("l").focus();E("l").click()' + NOW, ["Tab"], "at m | = B3")
check("fragment-none", SKIP % "", 'E("l").focus();location.hash="#nowhere"' + NOW, ["Tab"], "at l | = B2")

print("%d failed" % failures)
sys.exit(1 if failures else 0)
PY
status=$?
if [ "$status" -eq 0 ]; then echo "browser-tab-start-host-test: PASS"; exit 0; fi
echo "browser-tab-start-host-test: FAIL"
exit 1
