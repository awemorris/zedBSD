#!/bin/sh
# Checks on the Linux host how the keys go through radio buttons: Tab and Shift+Tab stop once in a group (at the
# checked button, else at the one of the group focused last, else at the first one met), and the arrows move the
# focus to the group's next or previous button, round its ends, and click it.  What is expected is what Chromium 156
# does with the same keys.
# Last line: browser-radio-keys-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-radio-keys-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-radio-keys}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-radio-keys-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

# The release of each key says what has the focus (= key id, with + when checked and - when not); click, input, change and keypress say where they fired.
SCRIPT = """
function log(s){console.log(s)}
function E(i){return document.getElementById(i)}
function at(x){return (x.id||x.nodeName)+(x.type==="radio"?(x.checked?"+":"-"):"")}
function hook(d){["click","input","change","keypress"].forEach(function(t){d.addEventListener(t,function(e){console.log(t+" "+at(e.composedPath()[0]))},true)});
d.addEventListener("keyup",function(e){var x=d.activeElement;while(x&&x.shadowRoot&&x.shadowRoot.activeElement)x=x.shadowRoot.activeElement;console.log("= "+e.key+" "+(x?at(x):"none"))},true)}
hook(document);
"""

def radio(name_id, extra="", name="n"):
    return "<input type=radio id=%s%s %s>" % (name_id, " name=" + name if name else "", extra)

GROUP = radio("a") + radio("b") + radio("c")


def check(name, body, script, keys, expected):
    global failures
    path = os.path.join(work, name + ".html")
    with open(path, "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><body style="margin:0">%s<script>%s%s</script>' % (body, SCRIPT, script))
    command = [browser, "--run", "--settle-ms=300", "--width=800", "--height=600"]
    if keys:
        command.append("--key=" + ",".join(keys))
    result = subprocess.run(command + [path], capture_output=True, text=True, errors="replace", timeout=60)
    got = " | ".join(result.stdout.splitlines())
    if result.returncode == 0 and got == expected:
        print("ok: " + name)
        return
    print("FAIL: %s (exit %d)\n  got      %s\n  expected %s" % (name, result.returncode, got, expected))
    failures += 1

# Tab and Shift+Tab: one stop for a group.
check("tab-none", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    "",
    "Tab Tab Tab shift+Tab shift+Tab shift+Tab".split(),
    "= Tab B1 | = Tab a- | = Tab B2 | = Tab a- | = Tab B1 | = Tab BODY")
check("tab-checked", "<button id=B1>x</button>" + radio("a") + radio("b", "checked") + radio("c") + "<button id=B2>y</button>",
    "",
    "Tab Tab Tab shift+Tab shift+Tab shift+Tab".split(),
    "= Tab B1 | = Tab b+ | = Tab B2 | = Tab b+ | = Tab B1 | = Tab BODY")
check("checked-disabled", "<button id=B1>x</button>" + radio("a") + radio("b", "checked disabled") + radio("c") + "<button id=B2>y</button>",
    "",
    "Tab Tab Tab shift+Tab shift+Tab".split(),
    "= Tab B1 | = Tab a- | = Tab B2 | = Tab a- | = Tab B1")
check("checked-hidden", "<button id=B1>x</button>" + radio("a") + radio("b", "checked style=display:none") + radio("c") + "<button id=B2>y</button>",
    "",
    "Tab Tab shift+Tab".split(),
    "= Tab B1 | = Tab a- | = Tab B1")
check("khid", "<button id=B1>x</button>" + radio("a") + radio("b") + radio("c", "checked style=visibility:hidden") + "<button id=B2>y</button>",
    'E("B2").focus()',
    "shift+Tab shift+Tab".split(),
    "= Tab b- | = Tab B1")
check("kinert", "<button id=B1>x</button>" + radio("a") + radio("b") + "<span inert>" + radio("c", "checked") + "</span><button id=B2>y</button>",
    'E("B2").focus()',
    "shift+Tab shift+Tab".split(),
    "= Tab b- | = Tab B1")
check("kd-fc", "<button id=B1>x</button>" + radio("a") + radio("b", "checked disabled") + radio("c") + "<button id=B2>y</button>",
    'E("c").focus()',
    "Tab".split(),
    "= Tab B2")
check("kd-fc-S", "<button id=B1>x</button>" + radio("a") + radio("b", "checked disabled") + radio("c") + "<button id=B2>y</button>",
    'E("c").focus()',
    "shift+Tab".split(),
    "= Tab B1")
check("tabindex-neg-checked", "<button id=B1>x</button>" + radio("a") + radio("b", "tabindex=-1 checked") + radio("c") + "<button id=B2>y</button>",
    "",
    "Tab Tab shift+Tab".split(),
    "= Tab B1 | = Tab a- | = Tab B1")
check("between", radio("a") + "<button id=B1>x</button>" + radio("b") + "<button id=B2>y</button>",
    "",
    "Tab Tab Tab shift+Tab shift+Tab shift+Tab".split(),
    "= Tab a- | = Tab B1 | = Tab B2 | = Tab B1 | = Tab a- | = Tab BODY")
check("fresh-back", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("B2").focus()',
    "shift+Tab shift+Tab".split(),
    "= Tab c- | = Tab B1")
check("fresh-back-btw", radio("a") + "<button id=B1>x</button>" + radio("b") + "<button id=B2>y</button>",
    'E("B2").focus()',
    "shift+Tab shift+Tab shift+Tab".split(),
    "= Tab b- | = Tab B1 | = Tab BODY")
check("attr-checked-removed", "<button id=B1>x</button>" + radio("a") + radio("b", "checked") + radio("c") + "<button id=B2>y</button>",
    'E("b").checked=false;E("B2").focus()',
    "shift+Tab".split(),
    "= Tab c-")

# With the focus in the group, the others are passed by, but for the checked one.
check("n-fa-T", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("a").focus()',
    "Tab".split(),
    "= Tab B2")
check("n-fa-S", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("a").focus()',
    "shift+Tab".split(),
    "= Tab B1")
check("n-fb-T", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("b").focus()',
    "Tab".split(),
    "= Tab B2")
check("n-fb-S", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("b").focus()',
    "shift+Tab".split(),
    "= Tab B1")
check("n-fc-T", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("c").focus()',
    "Tab".split(),
    "= Tab B2")
check("n-fc-S", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("c").focus()',
    "shift+Tab".split(),
    "= Tab B1")
check("k-fa-T", "<button id=B1>x</button>" + radio("a") + radio("b", "checked") + radio("c") + "<button id=B2>y</button>",
    'E("a").focus()',
    "Tab".split(),
    "= Tab b+")
check("k-fa-S", "<button id=B1>x</button>" + radio("a") + radio("b", "checked") + radio("c") + "<button id=B2>y</button>",
    'E("a").focus()',
    "shift+Tab".split(),
    "= Tab B1")
check("k-fc-T", "<button id=B1>x</button>" + radio("a") + radio("b", "checked") + radio("c") + "<button id=B2>y</button>",
    'E("c").focus()',
    "Tab".split(),
    "= Tab B2")
check("k-fc-S", "<button id=B1>x</button>" + radio("a") + radio("b", "checked") + radio("c") + "<button id=B2>y</button>",
    'E("c").focus()',
    "shift+Tab".split(),
    "= Tab b+")
check("btw-fb-S", radio("a") + "<button id=B1>x</button>" + radio("b") + "<button id=B2>y</button>",
    'E("b").focus()',
    "shift+Tab shift+Tab".split(),
    "= Tab B1 | = Tab BODY")
check("btw-fa-T", radio("a") + "<button id=B1>x</button>" + radio("b") + "<button id=B2>y</button>",
    'E("a").focus()',
    "Tab Tab".split(),
    "= Tab B1 | = Tab B2")
check("btw-kb-fa-T", radio("a") + "<button id=B1>x</button>" + radio("b", "checked") + "<button id=B2>y</button>",
    'E("a").focus()',
    "Tab Tab shift+Tab shift+Tab".split(),
    "= Tab B1 | = Tab b+ | = Tab B1 | = Tab BODY")

# A group with nothing checked is entered where it was left.
check("n-memory", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("b").focus();E("B1").focus()',
    "Tab Tab shift+Tab".split(),
    "= Tab b- | = Tab B2 | = Tab b-")
check("n-memory2", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("b").focus();E("B2").focus()',
    "shift+Tab shift+Tab".split(),
    "= Tab b- | = Tab B1")
check("mem-two", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("b").focus();E("c").focus();E("B1").focus()',
    "Tab".split(),
    "= Tab c-")
check("mem-removed", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("b").focus();E("B1").focus();E("b").remove()',
    "Tab".split(),
    "= Tab a-")
check("mem-renamed", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("b").focus();E("B1").focus();E("b").name="q"',
    "Tab Tab".split(),
    "= Tab a- | = Tab b-")
check("mem-reset", "<form id=F><button id=B1>x</button>" + GROUP + "<button id=B2>y</button></form>",
    'E("b").focus();E("B1").focus();E("F").reset()',
    "Tab".split(),
    "= Tab b-")

# What cannot be focused is no stop, and the order is the sequential one.
check("n-first-disabled", "<button id=B1>x</button>" + radio("a", "disabled") + radio("b") + radio("c") + "<button id=B2>y</button>",
    'E("B1").focus()',
    "Tab Tab shift+Tab".split(),
    "= Tab b- | = Tab B2 | = Tab b-")
check("n-first-hidden", "<button id=B1>x</button>" + radio("a", "style=display:none") + radio("b") + radio("c") + "<button id=B2>y</button>",
    'E("B1").focus()',
    "Tab Tab shift+Tab".split(),
    "= Tab b- | = Tab B2 | = Tab b-")
check("n-first-inert", "<button id=B1>x</button><span inert>" + radio("a") + "</span>" + radio("b") + radio("c") + "<button id=B2>y</button>",
    'E("B1").focus()',
    "Tab Tab shift+Tab".split(),
    "= Tab b- | = Tab B2 | = Tab b-")
check("n-first-neg", "<button id=B1>x</button>" + radio("a", "tabindex=-1") + radio("b") + radio("c") + "<button id=B2>y</button>",
    'E("B1").focus()',
    "Tab Tab shift+Tab".split(),
    "= Tab b- | = Tab B2 | = Tab b-")
check("n-order", "<button id=B1>x</button>" + radio("a") + radio("b", "tabindex=1") + radio("c") + "<button id=B2>y</button>",
    "",
    "Tab Tab Tab Tab Tab".split(),
    "= Tab b- | = Tab B1 | = Tab B2 | = Tab BODY | = Tab b-")
check("n-order-back", "<button id=B1>x</button>" + radio("a") + radio("b", "tabindex=1") + radio("c") + "<button id=B2>y</button>",
    'E("B2").focus()',
    "shift+Tab shift+Tab shift+Tab".split(),
    "= Tab c- | = Tab B1 | = Tab BODY")

# The arrows, and what can be reached with them.
check("arrows", "<button id=B1>x</button>" + radio("a") + radio("b", "checked") + radio("c") + "<button id=B2>y</button>",
    "",
    "Tab Tab ArrowRight ArrowRight ArrowLeft ArrowUp ArrowDown Tab shift+Tab".split(),
    "= Tab B1 | = Tab b+ | click c+ | input c+ | change c+ | = ArrowRight c+ | click a+ | input a+ | change a+ | = ArrowRight a+ | click c+ | input c+ | change c+ | = ArrowLeft c+ | click b+ | input b+ | change b+ | = ArrowUp b+ | click c+ | input c+ | change c+ | = ArrowDown c+ | = Tab B2 | = Tab c+")
check("arrow-unchecked", GROUP + "<button id=B2>y</button>",
    'E("a").focus()',
    "ArrowRight ArrowLeft Space Tab shift+Tab".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+ | click a+ | input a+ | change a+ | = ArrowLeft a+ | keypress a+ | =   a+ | = Tab B2 | = Tab a+")
check("focus-unchecked-arrow", radio("a") + radio("b", "checked") + radio("c") + "<button id=B2>y</button>",
    'E("c").focus()',
    "ArrowLeft ArrowLeft".split(),
    "click b+ | = ArrowLeft b+ | click a+ | input a+ | change a+ | = ArrowLeft a+")
check("already-checked", radio("a") + radio("b", "checked") + radio("c"),
    'E("a").focus()',
    "ArrowRight".split(),
    "click b+ | = ArrowRight b+")
check("disabled", radio("a") + radio("b", "disabled") + radio("c") + radio("d", "style=display:none") + radio("e", "style=visibility:hidden") + radio("f") + "<button id=B2>y</button>",
    'E("a").focus()',
    "ArrowRight ArrowRight ArrowRight ArrowLeft ArrowLeft".split(),
    "click c+ | input c+ | change c+ | = ArrowRight c+ | click f+ | input f+ | change f+ | = ArrowRight f+ | click a+ | input a+ | change a+ | = ArrowRight a+ | click f+ | input f+ | change f+ | = ArrowLeft f+ | click c+ | input c+ | change c+ | = ArrowLeft c+")
check("disabled-fieldset", radio("a") + "<fieldset disabled>" + radio("b") + "</fieldset>" + radio("c"),
    'E("a").focus()',
    "ArrowRight ArrowRight".split(),
    "click c+ | input c+ | change c+ | = ArrowRight c+ | click a+ | input a+ | change a+ | = ArrowRight a+")
check("inert", radio("a") + "<div inert>" + radio("b") + "</div>" + radio("c"),
    'E("a").focus()',
    "ArrowRight".split(),
    "click c+ | input c+ | change c+ | = ArrowRight c+")
check("readonly", radio("a") + radio("b", "readonly") + radio("c"),
    'E("a").focus()',
    "ArrowRight".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+")
check("opacity-size0", radio("a") + radio("b", "style=width:0;height:0;opacity:0;position:absolute") + radio("c"),
    'E("a").focus()',
    "ArrowRight".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+")
check("label-hidden", '<div style="height:0;overflow:hidden">' + radio("a") + radio("b") + "</div>",
    'E("a").focus()',
    "ArrowRight".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+")
check("content-vis", radio("a") + '<div style="content-visibility:hidden">' + radio("b") + "</div>" + radio("c"),
    'E("a").focus()',
    "ArrowRight".split(),
    "click c+ | input c+ | change c+ | = ArrowRight c+")
check("tabindex", radio("a", "tabindex=3") + radio("b", "tabindex=-1") + radio("c") + "<button id=B2>y</button>",
    'E("a").focus()',
    "ArrowRight ArrowRight ArrowRight Tab shift+Tab".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+ | click c+ | input c+ | change c+ | = ArrowRight c+ | click a+ | input a+ | change a+ | = ArrowRight a+ | = Tab B2 | = Tab a+")
check("single", "<button id=B1>x</button>" + radio("a") + "<button id=B2>y</button>",
    'E("a").focus()',
    "ArrowRight ArrowLeft".split(),
    "= ArrowRight a- | = ArrowLeft a-")
check("single-checked2", "<button id=B1>x</button>" + radio("a", "checked") + "<button id=B2>y</button>",
    'E("a").focus()',
    "ArrowRight ArrowRight ArrowRight".split(),
    "= ArrowRight a+ | = ArrowRight a+ | = ArrowRight a+")

# The direction of the text turns Left and Right.
check("rtl", "<div dir=rtl>" + GROUP + "</div>",
    'E("a").focus()',
    "ArrowLeft ArrowLeft ArrowRight ArrowDown ArrowUp".split(),
    "click b+ | input b+ | change b+ | = ArrowLeft b+ | click c+ | input c+ | change c+ | = ArrowLeft c+ | click b+ | input b+ | change b+ | = ArrowRight b+ | click c+ | input c+ | change c+ | = ArrowDown c+ | click b+ | input b+ | change b+ | = ArrowUp b+")
check("rtl-self", radio("a", "dir=rtl") + radio("b") + radio("c"),
    'E("a").focus()',
    "ArrowLeft ArrowLeft ArrowLeft ArrowRight".split(),
    "click b+ | input b+ | change b+ | = ArrowLeft b+ | click a+ | input a+ | change a+ | = ArrowLeft a+ | click b+ | input b+ | change b+ | = ArrowLeft b+ | click c+ | input c+ | change c+ | = ArrowRight c+")
check("rtl-style", '<div style="direction:rtl">' + GROUP + "</div>",
    'E("a").focus()',
    "ArrowLeft ArrowLeft ArrowRight".split(),
    "click b+ | input b+ | change b+ | = ArrowLeft b+ | click c+ | input c+ | change c+ | = ArrowLeft c+ | click b+ | input b+ | change b+ | = ArrowRight b+")

# What a group is: the name, the form and the tree.  A button without a name is alone.
check("unnamed", "<button id=B1>x</button>" + radio("a", name="") + radio("b", name="") + radio("c", 'name=""', name="") + "<button id=B2>y</button>",
    "",
    "Tab Tab Tab Tab shift+Tab shift+Tab".split(),
    "= Tab B1 | = Tab a- | = Tab b- | = Tab c- | = Tab b- | = Tab a-")
check("unnamed-checked", "<button id=B1>x</button>" + radio("a", "checked", name="") + radio("b", "checked", name="") + radio("c", name="") + "<button id=B2>y</button>",
    "",
    "Tab Tab Tab Tab".split(),
    "= Tab B1 | = Tab a+ | = Tab b+ | = Tab c-")
check("forms", radio("a") + "<form>" + radio("b") + radio("c") + "</form>" + radio("d") + "<form>" + radio("e") + radio("f", "checked") + "</form><button id=B2>y</button>",
    'E("a").focus()',
    "ArrowRight ArrowRight Tab ArrowRight ArrowRight Tab Tab shift+Tab shift+Tab shift+Tab".split(),
    "click d+ | input d+ | change d+ | = ArrowRight d+ | click a+ | input a+ | change a+ | = ArrowRight a+ | = Tab b- | click c+ | input c+ | change c+ | = ArrowRight c+ | click b+ | input b+ | change b+ | = ArrowRight b+ | = Tab f+ | = Tab B2 | = Tab f+ | = Tab b+ | = Tab a+")
check("form-attr", "<form id=F>" + radio("a") + radio("b") + "</form>" + radio("c", "form=F") + radio("d") + "<button id=B2>y</button>",
    'E("a").focus()',
    "ArrowRight ArrowRight ArrowRight Tab Tab shift+Tab shift+Tab".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+ | click c+ | input c+ | change c+ | = ArrowRight c+ | click a+ | input a+ | change a+ | = ArrowRight a+ | = Tab d- | = Tab B2 | = Tab d- | = Tab a+")
check("form-attr-first", "<button id=B1>x</button>" + radio("c", "form=F") + "<form id=F>" + radio("a") + radio("b") + "</form><button id=B2>y</button>",
    'E("B1").focus()',
    "Tab ArrowRight ArrowRight ArrowRight ArrowLeft Tab".split(),
    "= Tab c- | click a+ | input a+ | change a+ | = ArrowRight a+ | click b+ | input b+ | change b+ | = ArrowRight b+ | click c+ | input c+ | change c+ | = ArrowRight c+ | click b+ | input b+ | change b+ | = ArrowLeft b+ | = Tab B2")
check("two-names", radio("a") + radio("x", name="m") + radio("b") + radio("y", name="m") + "<button id=B2>y</button>",
    'E("a").focus()',
    "ArrowRight ArrowRight Tab ArrowRight Tab shift+Tab".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+ | click a+ | input a+ | change a+ | = ArrowRight a+ | = Tab x- | click y+ | input y+ | change y+ | = ArrowRight y+ | = Tab B2 | = Tab y+")
check("name-case", radio("a") + radio("b", name="N") + radio("c"),
    'E("a").focus()',
    "ArrowRight Tab".split(),
    "click c+ | input c+ | change c+ | = ArrowRight c+ | = Tab BODY")
check("type-text", radio("a") + "<input id=t name=n>" + radio("b"),
    'E("a").focus()',
    "ArrowRight".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+")
check("required-svg", radio("a") + "<template>" + radio("x") + "</template>" + radio("b"),
    'E("a").focus()',
    "ArrowRight ArrowRight".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+ | click a+ | input a+ | change a+ | = ArrowRight a+")
check("shadow", "<button id=B1>x</button><div id=h></div>" + radio("c") + "<button id=B2>y</button>",
    "var s=E(\"h\").attachShadow({mode:\"open\"});s.innerHTML='<input type=radio id=a name=n ><input type=radio id=b name=n >';",
    "Tab Tab ArrowRight Tab Tab shift+Tab shift+Tab".split(),
    "= Tab B1 | = Tab a- | click b+ | input b+ | = ArrowRight b+ | = Tab c- | = Tab B2 | = Tab c- | = Tab b+")
check("frame", "<input type=radio id=a name=n ><input type=radio id=b name=n ><iframe id=k srcdoc='<input type=radio id=x name=n ><input type=radio id=y name=n checked><input type=radio id=z name=n ><script>parent.hook(document)</script>'></iframe><button id=B2>y</button>",
    'E("a").focus()',
    "ArrowRight Tab ArrowRight ArrowRight Tab shift+Tab shift+Tab".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+ | = Tab y+ | click z+ | input z+ | change z+ | = ArrowRight z+ | click x+ | input x+ | change x+ | = ArrowRight x+ | = Tab B2 | = Tab x+ | = Tab b+")

# The keys with modifiers, other keys, and Enter.
check("mods", GROUP,
    'E("a").focus()',
    "ctrl+ArrowRight alt+ArrowRight shift+ArrowRight shift+ArrowLeft".split(),
    "= ArrowRight a- | = ArrowRight a- | click b+ | input b+ | change b+ | = ArrowRight b+ | click a+ | input a+ | change a+ | = ArrowLeft a+")
check("page-keys", GROUP,
    'E("a").focus()',
    "Home End PageDown".split(),
    "= Home a- | = End a- | = PageDown a-")
check("enter-in-form", "<form onsubmit=\"log('submit');return false\">" + GROUP + "</form>",
    'E("a").focus()',
    "ArrowRight Enter".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+ | keypress b+ | = Enter b+")
check("label", "<label id=l1>A" + radio("a") + "</label><label id=l2>B" + radio("b") + "</label>",
    'E("a").focus()',
    "ArrowRight".split(),
    "click b+ | input b+ | change b+ | = ArrowRight b+")

# The events, and listeners that change what they are about.
check("click-event", GROUP,
    'E("a").focus();E("b").addEventListener("click",function(e){console.log([e.detail,e.isTrusted,e.button,e.clientX,e.clientY,E("a").matches(":focus"),this.matches(":focus-visible"),this.checked]+"")})',
    "ArrowRight".split(),
    "click b+ | 0,true,0,0,0,false,true,true | input b+ | change b+ | = ArrowRight b+")
check("cancel-keydown", GROUP,
    'E("a").focus();document.addEventListener("keydown",function(e){e.preventDefault()})',
    "ArrowRight".split(),
    "= ArrowRight a-")
check("cancel-click", radio("a", "checked") + radio("b") + radio("c"),
    'E("a").focus();E("b").addEventListener("click",function(e){e.preventDefault()});document.addEventListener("keyup",function(){log([E("a").checked,E("b").checked,E("c").checked]+"")})',
    "ArrowRight ArrowRight ArrowRight".split(),
    "click b+ | = ArrowRight b- | true,false,false | click c+ | input c+ | change c+ | = ArrowRight c+ | false,false,true | click a+ | input a+ | change a+ | = ArrowRight a+ | true,false,false")
check("refocus-listener", GROUP + "<button id=B2>y</button>",
    'E("a").focus();E("b").addEventListener("focus",function(){E("B2").focus()})',
    "ArrowRight".split(),
    "click b+ | input b+ | change b+ | = ArrowRight B2")
check("remove-listener", GROUP + "<button id=B2>y</button>",
    'E("a").focus();E("b").addEventListener("focus",function(){E("b").remove()})',
    "ArrowRight".split(),
    "= ArrowRight BODY")
check("iframe-remove-listener", '<iframe id=f srcdoc="<input type=radio id=a name=n><input type=radio id=b name=n>"></iframe><button id=B2>y</button>',
    'onload=function(){var d=E("f").contentDocument;hook(d);d.getElementById("a").focus();var b=d.getElementById("b");b.addEventListener("focus",function(){E("f").remove()});addEventListener("keyup",function(){console.log("checked "+b.checked)})}',
    "ArrowRight".split(),
    "= ArrowRight BODY | checked false")
check("dyn-reorder", "<button id=B1>x</button>" + GROUP + "<button id=B2>y</button>",
    'E("B1").focus();E("c").after(E("a"))',
    "Tab ArrowRight ArrowRight ArrowRight".split(),
    "= Tab b- | click c+ | input c+ | change c+ | = ArrowRight c+ | click a+ | input a+ | change a+ | = ArrowRight a+ | click b+ | input b+ | change b+ | = ArrowRight b+")
check("keydown-changes", GROUP,
    'E("a").focus();E("a").addEventListener("keydown",function(){E("b").disabled=true})',
    "ArrowRight".split(),
    "click c+ | input c+ | change c+ | = ArrowRight c+")
# Chromium moves from the pressed button to its next; here, as with the other keys, the move is from the element that has
# the focus after the listeners.
check("keydown-refocus", GROUP,
    'E("a").focus();E("a").addEventListener("keydown",function(){E("b").focus()})',
    "ArrowRight".split(),
    "click c+ | input c+ | change c+ | = ArrowRight c+")
check("scroll", radio("a") + '<div style="height:3000px"></div>' + radio("b"),
    'E("a").focus();addEventListener("click",function(){console.log("y "+(scrollY>0))},true)',
    "ArrowDown".split(),
    "y true | click b+ | input b+ | change b+ | = ArrowDown b+")

print("%d failed" % failures)
sys.exit(1 if failures else 0)
PY
status=$?
if [ "$status" -eq 0 ]; then echo "browser-radio-keys-host-test: PASS"; exit 0; fi
echo "browser-radio-keys-host-test: FAIL"
exit 1
