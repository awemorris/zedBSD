#!/bin/sh
# Checks on the Linux host that :focus, :focus-within and :focus-visible match what has the focus, by the computed
# styles they give (a selector's answer alone would not show a style that was not made again).  The answers expected
# are what Chromium 156 gives for the same pages with the same keys and clicks.  Each page writes its states as
# name:letters (F :focus, V :focus-visible, W :focus-within) to its console.
# Last line: browser-focus-selectors-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-focus-selectors-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-focus-selectors}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-focus-selectors-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

# A rule for every element of a tree, shadow trees too, so that an element's computed style tells its states.
STATES = ('*:focus{min-width:1px}*:focus-visible{min-height:1px}*:focus-within{max-width:999px}'
          '*:hover{outline-offset:3px}')

# T: the letters of an element; S: the named elements that have any; say: a line of the console.
COMMON = ('var log=[];function say(s){log.push(s);console.log(s)}'
          'function T(e){var s=getComputedStyle(e);return (s.minWidth==="1px"?"F":"")+(s.minHeight==="1px"?"V":"")'
          '+(s.maxWidth==="999px"?"W":"")}'
          'function S(l){return l.map(function(p){var t=T(p[1]);return t?p[0]+":"+t:""}).filter(Boolean).join(" ")}'
          'function $(i){return document.getElementById(i)}'
          'function red(i){return getComputedStyle($(i)).color.split(/[(,]/)[1]}'
          'function all(s){return s.split(" ").map(function(i){return [i,$(i)]})}'
          'function H(l){return l.filter(function(p){return getComputedStyle(p[1]).outlineOffset==="3px"})'
          '.map(function(p){return p[0]}).join(" ")}')


def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


def run(name, style, body, script, click=None, keys=(), paint=False):
    path = os.path.join(work, name + ".html")
    with open(path, "w") as out:
        out.write('<!DOCTYPE html><html id=html><head><meta charset="utf-8"><style>body{margin:0}' + STATES + style +
                  '</style></head><body id=body>' + body + '<script>' + COMMON + script + '</script></body></html>')
    args = [browser, "--dump=paint" if paint else "--run", "--width=480", "--height=360"]
    if click:
        args.append("--click=%d,%d" % click)
    if keys:
        args.append("--key=" + ",".join(keys))
    # The page's steps, for a driver that runs the same page in another browser.
    with open(os.path.join(work, "steps.txt"), "a") as out:
        out.write("%s\t%s\t%s\n" % (name, "%d,%d" % click if click else "", ",".join(keys)))
    result = subprocess.run(args + [name + ".html"], cwd=work, capture_output=True, text=True, errors="replace",
                            timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    # A painting's dump has the console on standard error.
    if paint:
        return (result.stderr + result.stdout).splitlines()
    return result.stdout.splitlines()


def expect(what, got, wanted):
    check(got == wanted, "%s (%s)" % (what, "as expected" if got == wanted else "got %s, expected %s" % (got, wanted)))


open(os.path.join(work, "steps.txt"), "w").close()

# A: a form's :focus-within, :focus and a sibling of :focus-visible, along Tab and in the listeners.
got = run("form",
    '.hint{color:rgb(1,0,0)}form:focus-within .hint{color:rgb(2,0,0)}input:focus{color:rgb(3,0,0)}'
    'button:focus-visible + span{color:rgb(4,0,0)}span{color:rgb(0,0,0)}',
    '<form id=fm><input id=a><input id=b><button id=c type=button>c</button><span id=s>s</span>'
    '<p class=hint id=h>h</p></form><button id=d>d</button>',
    'function st(){return red("h")+red("a")+red("b")+red("s")+" "+S(all("fm a b c"))}'
    '["blur","focusout","focus","focusin"].forEach(function(t){document.addEventListener(t,function(e){'
    'if(e.target.id)say(t+" "+e.target.id+" "+st())},true)});'
    'document.addEventListener("keyup",function(){say("key "+document.activeElement.id+" "+st())},true);',
    keys=["Tab", "Tab", "Tab", "Tab"])
# The last Tab leaves the form: the events of each move, then the state at the key's release.
expect("Tab through a form: within stays on the form while the focus moves in it", got, [
    "focus a 2300 fm:W a:FVW", "focusin a 2300 fm:W a:FVW", "key a 2300 fm:W a:FVW",
    "blur a 2000 fm:W", "focusout a 2000 fm:W", "focus b 2030 fm:W b:FVW", "focusin b 2030 fm:W b:FVW",
    "key b 2030 fm:W b:FVW", "blur b 2000 fm:W", "focusout b 2000 fm:W", "focus c 2004 fm:W c:FVW",
    "focusin c 2004 fm:W c:FVW", "key c 2004 fm:W c:FVW", "blur c 1000 ", "focusout c 1000 ", "focus d 1000 ",
    "focusin d 1000 ", "key d 1000 "])

# B: shadow trees: the hosts of the focused element are focused, a slot's host is only around it, ::part(p):focus.
got = run("shadow",
    '#o{color:rgb(1,0,0)}#o:focus-within{color:rgb(9,0,0)}#ph::part(p):focus{color:rgb(6,0,0)}',
    '<div id=o><div id=h></div></div><div id=n></div><div id=sh><button id=sl>x</button></div><div id=ph></div>',
    'var st=\'<style>' + STATES + ':host(:focus-within){color:rgb(5,0,0)}</style>\';'
    'var hr=$("h").attachShadow({mode:"open"});hr.innerHTML=st+"<button id=k>k</button>";'
    'var nr=$("n").attachShadow({mode:"open"});nr.innerHTML=st+"<div id=n2></div>";'
    'var n2=nr.getElementById("n2"),n2r=n2.attachShadow({mode:"open"});n2r.innerHTML=st+"<button id=k2>k</button>";'
    'var sr=$("sh").attachShadow({mode:"open"});sr.innerHTML=st+"<div id=w><slot id=slt></slot></div>";'
    'var pr=$("ph").attachShadow({mode:"open"});pr.innerHTML=st+"<button part=p id=pp>p</button>";'
    'var k=hr.getElementById("k"),k2=n2r.getElementById("k2"),pp=pr.getElementById("pp");'
    'function host(e){return getComputedStyle(e).color.split(/[(,]/)[1]}'
    'function one(){say("one "+S([["o",$("o")],["h",$("h")],["k",k]])+" "+host($("o"))+host($("h")))}'
    'function two(){say("two "+S([["n",$("n")],["n2",n2],["k2",k2]])+" "+host($("n"))+host(n2))}'
    'function three(){say("slot "+S([["sh",$("sh")],["w",sr.getElementById("w")],["slt",sr.getElementById("slt")],'
    '["sl",$("sl")]])+" "+host($("sh")))}'
    'k.focus();one();k.blur();one();k2.focus();two();k2.blur();two();$("sl").focus();three();'
    'pp.focus();say("part "+host(pp));pp.blur();say("part "+host(pp));')
expect("the states of shadow trees", got, [
    "one o:W h:FW k:FVW 95", "one  11", "two n:FW n2:FW k2:FVW 55", "two  00", "slot sh:W w:W slt:W sl:FVW 5",
    "part 6", "part 0"])

# C: the summary a details makes for itself focuses the details as a whole only; a tabindex makes it an element.
got = run("details", '',
    '<details id=de><p>x</p></details><details id=dt tabindex=0><summary id=su>s</summary>y</details>',
    'document.addEventListener("keyup",function(){say("key "+document.activeElement.id+" "+S(all("de dt su")))},true);',
    keys=["Tab", "Tab", "Tab"])
expect("a made summary and a details with a tabindex", got, ["key de de:W", "key dt dt:FVW", "key su dt:W su:FVW"])

# D: a shown popover and a modal dialog end :focus-within; a dialog that is not modal does not.
got = run("top", '#pp{position:fixed;left:0;top:0;margin:0;width:100px;height:50px}',
    '<div id=par><div id=pp popover><input id=pi></div><dialog id=dl><button id=db>db</button></dialog></div>',
    'function st(){return S(all("html body par pp pi dl db"))}'
    '$("pp").showPopover();$("pi").focus();say("popover "+st());$("pp").hidePopover();'
    '$("dl").show();$("db").focus();say("dialog "+st());$("dl").close();'
    '$("dl").showModal();say("modal "+st());$("dl").close();say("closed "+st());')
expect("the top layer", got, [
    "popover pp:W pi:FVW", "dialog html:W body:W par:W dl:W db:FVW", "modal dl:W db:FVW",
    "closed html:W body:W par:W dl:W db:FVW"])

# E: what leaves the tree, is not shown or is disabled gives the states up (by the next rendering, which the page
# asks for); a blur listener may move the focus.
got = run("gone", '',
    '<div id=p><div id=q><button id=k>k</button></div></div><div id=r><button id=k2>k2</button></div>'
    '<div id=s><input id=i></div><div id=t><button id=a>a</button></div><div id=u><button id=b>b</button></div>'
    '<div id=v><button id=c>c</button></div>',
    'var L=all("body p q k r k2 s i t a u b v c");function st(){return S(L)}'
    'var steps=[function(){$("k").focus();say("k "+st());$("q").remove();say("removed "+st())},'
    'function(){say("later "+st());$("k2").focus();say("k2 "+st());$("r").style.display="none"},'
    'function(){say("hidden "+st());$("i").focus();say("i "+st());$("i").disabled=true},'
    'function(){say("disabled "+st());$("a").focus();'
    '$("a").addEventListener("blur",function f(){$("a").removeEventListener("blur",f);say("blur "+st());$("c").focus()});'
    '$("b").focus();say("moved "+st())}];'
    'function next(){var f=steps.shift();if(f){f();requestAnimationFrame(function(){setTimeout(next,100)})}}next();')
expect("removed, hidden and disabled elements, and a listener that moves the focus", got, [
    "k body:W p:W q:W k:FVW", "removed ", "later ", "k2 body:W r:W k2:FVW", "hidden ", "i body:W s:W i:FVW",
    "disabled ", "blur body:W", "moved body:W v:W c:FVW"])

# E2: what matches(), closest() and querySelector() answer right after the focus left an element or moved, before any
# rendering: the states they read are the ones of the focus as it is then.
ASKED = ('function M(e){return (e.matches(":focus")?"F":"")+(e.matches(":focus-visible")?"V":"")'
         '+(e.matches(":focus-within")?"W":"")}'
         'function Q(){var e=document.querySelector(":focus-within");return (e?e.id:"-")+"/"'
         '+document.querySelectorAll(":focus-within").length}')
got = run("asked", '',
    '<div id=o><button id=a>a</button></div><div id=o2><button id=a2>b</button></div>'
    '<div id=o3><button id=a3>c</button></div><div id=p><div id=q><button id=a4>d</button></div></div><div id=p2></div>'
    '<div id=o5><button id=a5>e</button></div><div id=o6><button id=a6>f</button></div>',
    ASKED +
    '$("a").focus();say("held "+M($("o"))+" "+Q());'
    '$("a").remove();say("removed "+M($("o"))+" "+Q()+" "+(!!$("o").closest(":focus-within")));'
    '$("a5").focus();$("a5").remove();say("has "+$("o5").matches(":has(:focus)")+" "+$("o5").matches(":not(:focus-within)"));'
    '$("a2").addEventListener("focus",function(){this.remove();say("listener "+M($("o2"))+" "+Q())});$("a2").focus();'
    '$("a3").focus();$("o3").innerHTML="";say("inner "+M($("o3"))+" "+Q());'
    '$("a4").focus();$("p2").appendChild($("q"));say("moved "+M($("p")));'
    '$("a6").focus();$("a6").addEventListener("blur",function(){this.remove();say("blur "+M($("o6"))+" "+Q())});'
    '$("a6").blur();say("after "+M($("o6"))+" "+Q());')
expect("matches() and querySelector() right after the focused element left", got,
       ["held W html/4", "removed  -/0 false", "has false true", "listener  -/0", "inner  -/0", "moved ", "blur  -/0",
        "after  -/0"])

got = run("asked-frame", '',
    '<iframe id=fr srcdoc="<body id=ib><button id=x>x</button>"></iframe>'
    '<iframe id=fr2 srcdoc="<body id=ib2><button id=y>y</button>"></iframe>',
    'window.onload=function(){var d=$("fr").contentDocument,x=d.getElementById("x"),d2=$("fr2").contentDocument,'
    'y=d2.getElementById("y");'
    'x.focus();d.open();d.write("<body><p>z</p>");d.close();'
    'say("open "+x.matches(":focus")+" "+d.querySelectorAll(":focus-within").length);'
    'y.focus();document.body.appendChild(y);'
    'say("adopt "+d2.querySelectorAll(":focus-within").length+" "+y.matches(":focus")+" "+d2.body.matches(":focus-within"))}')
expect("matches() and querySelector() after an iframe's document is opened or its element is taken out", got,
       ["open false 0", "adopt 0 false false"])

# F: the focus in an iframe of the same origin changes its document only.
got = run("frame", '',
    '<button id=a>a</button><iframe id=fr srcdoc="<style>' + STATES + '</style><body id=ib><button id=x>x</button>">'
    '</iframe>',
    'window.onload=function(){var d=$("fr").contentDocument,x=d.getElementById("x");'
    'function st(){return S(all("body fr a"))+" / "+S([["ib",d.body],["x",x]])}'
    '$("a").focus();say("a "+st());x.focus();say("x "+st());$("a").focus();say("a "+st())}')
expect("the focus in an iframe", got, ["a body:W a:FVW / ", "x  / ib:W x:FVW", "a body:W a:FVW / "])

# G: the states in :has(), :not(), a sibling combinator and a nested rule.
got = run("has",
    '.a{color:rgb(1,0,0)}#w:has(:focus-visible) > .m1{color:rgb(2,0,0)}body:has(input:focus) .m2{color:rgb(3,0,0)}'
    '#w:not(:focus-within) > .m3{color:rgb(4,0,0)}#f:focus-within ~ .x{color:rgb(5,0,0)}'
    '#n{&:focus-within .y{color:rgb(6,0,0)}}',
    '<div id=w><input id=i1><p class="a m1" id=m1></p><p class="a m3" id=m3></p></div><p class="a m2" id=m2></p>'
    '<div id=f><button id=fb>b</button></div><p class="a x" id=x></p><div id=n><button id=nb>b</button>'
    '<p class="a y" id=y></p></div>',
    'function st(){return red("m1")+red("m2")+red("m3")+red("x")+red("y")}'
    'say("start "+st());'
    'document.addEventListener("keyup",function(){say("key "+document.activeElement.id+" "+st())},true);',
    keys=["Tab", "Tab", "Tab"])
expect(":has(), :not(), a sibling and a nested rule", got,
       ["start 11411", "key i1 23111", "key fb 11451", "key nb 11416"])

# H: a part of a range's own box has no focus of its own.
got = run("thumb",
    'input[type=range]{-webkit-appearance:none;width:100px}'
    'input::-webkit-slider-thumb{-webkit-appearance:none;width:20px;height:20px;background:rgb(1,2,3)}'
    'input::-webkit-slider-thumb:focus{background:rgb(200,0,0)}',
    '<input type=range id=r>',
    '$("r").focus();say(S(all("r"))+" "+CSS.supports("selector(input::-webkit-slider-thumb:focus)"));', paint=True)
expect("::-webkit-slider-thumb:focus does not match the thumb of a focused range",
       [[line for line in got if line.startswith("console: ")],
        sum(1 for line in got if line.endswith(" #ff010203")), sum(1 for line in got if line.endswith(" #ffc80000"))],
       [["console: r:FVW true"], 1, 0])

# I: the ring of :focus-visible.  Each control stands on a line of 30px, 100px wide.
CONTROLS = ('<input id=tx><input id=da type=date><input id=ro readonly value=ro><select id=se><option>1</select>'
            '<input id=co type=color><input id=rg type=range><input id=ck type=checkbox><button id=bt>b</button>'
            '<label id=lb for=ck>lab</label><button id=b2>c</button><div id=pl>plain</div>')
RING = 'body>*{position:absolute;left:0;width:100px;height:30px;margin:0;box-sizing:border-box;overflow:hidden}' + "".join(
    "body>*:nth-child(%d){top:%dpx}" % (n + 1, n * 30) for n in range(11))
NAMES = ["tx", "da", "ro", "se", "co", "rg", "ck", "bt", "lb", "b2", "pl"]
# The focused element and its letters, told after the mouse is let go and after each key.
TELL = ('function now(){var e=document.activeElement;return e.id+" "+T(e)}'
        'document.addEventListener("mouseup",function(){setTimeout(function(){say("mouse "+now())},0)});'
        'document.addEventListener("keyup",function(){say("key "+now())},true);')


def place(name):
    return (50, NAMES.index(name) * 30 + 15)


def ring(name, script, click=None, keys=()):
    return run(name, RING, CONTROLS, TELL + script, click=click, keys=keys)


expect("a script's focus() as the page loads shows the ring", ring("load", '$("bt").focus();say(now())'), ["bt FVW"])
expect("a button the mouse pressed shows none, until a key", ring("press", '', click=place("bt"), keys=["a"]),
       ["mouse bt FW", "key bt FVW"])
expect("the same element pressed again keeps its ring", ring("again", '$("bt").focus();', click=place("bt")),
       ["mouse bt FVW"])
expect("a script's focus() after a press of the mouse shows none",
       ring("after", 'document.addEventListener("click",function(){$("b2").focus();say("script "+now())});',
            click=place("bt")), ["script b2 FW", "mouse b2 FW"])
expect("and after a press and blur()",
       ring("blurred", 'document.addEventListener("mouseup",function(){setTimeout(function(){$("bt").blur();'
            '$("b2").focus();say("script "+now())},0)});', click=place("bt")), ["mouse bt FW", "script b2 FW"])
expect("a press where nothing is focused changes nothing",
       ring("nothing", 'document.addEventListener("mouseup",function(){setTimeout(function(){'
            '$("b2").focus();say("script "+now())},0)});', click=place("pl")), ["mouse body ", "script b2 FVW"])
expect("focusVisible false shows none, a key neither",
       ring("hidden", '$("bt").focus({focusVisible:false});say(now());', keys=["a"]), ["bt FW", "key bt FW"])
expect("focusVisible true shows it after the mouse",
       ring("shown", 'document.addEventListener("click",function(){$("b2").focus({focusVisible:true})});',
            click=place("bt")), ["mouse b2 FVW"])
for name, letters in (("tx", "FVW"), ("da", "FVW"), ("ro", "FVW"), ("se", "FVW"), ("co", "FW"), ("rg", "FW"),
                      ("ck", "FW")):
    expect("a press on %s" % name, ring("press-" + name, '', click=place(name)), ["mouse %s %s" % (name, letters)])
expect("a label the mouse pressed focuses without a ring", ring("label", '', click=place("lb")), ["mouse ck FW"])
expect("label.click() focuses as a script does", ring("labelclick", '$("lb").click();say(now())'), ["ck FVW"])
expect("a script's focus() of a text field shows none after focusVisible false",
       ring("field", '$("tx").focus({focusVisible:false});say(now());', keys=["a"]), ["tx FW", "key tx FW"])

# A key with Control, Alt or Meta, or one of those keys itself, is a shortcut: it shows no ring and leaves the focus's
# way of coming as it was.  Shift alone is a key like any other.
for name, keys, letters in (("control", ("Control", "ctrl+c"), ["FW", "FW"]), ("alt", ("Alt", "alt+x"), ["FW", "FW"]),
                            ("meta", ("Meta", "meta+x"), ["FW", "FW"]), ("shift", ("Shift", "shift+A"), ["FVW", "FVW"])):
    expect("the keys of %s after a press" % name, ring("chord-" + name, '', click=place("bt"), keys=keys),
           ["mouse bt FW"] + ["key bt " + letter for letter in letters])
CHORD = ('document.addEventListener("keyup",function(e){if(e.key.length===1)setTimeout(function(){'
         '$("b2").focus();say("script "+now())},0)});')
for name, key, wanted in (("Control+C", "ctrl+c", "b2 FW"), ("a plain key", "c", "b2 FVW")):
    got = ring("chord-script-" + name.replace(" ", "-").replace("+", "-"), CHORD, click=place("bt"), keys=[key])
    expect("after a press and %s, a script's focus()" % name,
           [line for line in got if line.startswith("script ")], ["script " + wanted])

# K: a script's focus() after a press that leaves nothing focused goes by how the last element got the focus.  The
# press is on the plain block (315 down); b2 is focused by the script after it.
EMPTY = "press@50:%d" % place("pl")[1]


def left(name, script, wanted, click=None, keys=(), press=1, target="b2"):
    told = ('var n=0;document.addEventListener("mouseup",function(e){if(e.target.id==="pl"&&++n===%d)'
            'setTimeout(function(){$("%s").focus();say("script "+now())},0)});' % (press, target))
    got = ring("left-" + name, script + told, click=click, keys=tuple(keys) + (EMPTY,) * press)
    expect("after %s and a press on nothing, a script's focus()" % name.replace("-", " "),
           [line for line in got if line.startswith("script ")], ["script " + wanted])


left("a-script-focus", '$("bt").focus();', "b2 FVW")
left("a-script-focus-twice", '$("bt").focus();', "b2 FVW", press=2)
left("a-script-focus-of-a-field", '$("tx").focus();', "b2 FVW")
left("a-hidden-script-focus", '$("bt").focus({focusVisible:false});', "b2 FVW")
left("a-script-focus-and-a-key", '$("bt").focus();', "b2 FVW", keys=["a"])
left("a-mouse-focus", '', "b2 FW", click=place("bt"))
left("a-mouse-focus-and-a-key", '', "b2 FW", click=place("bt"), keys=["a"])
left("a-mouse-focus-and-a-script-focus",
     'document.addEventListener("click",function(){$("b2").focus()},{once:true});', "bt FW", click=place("bt"),
     target="bt")
left("a-label-click", '', "b2 FW", click=place("lb"))
left("Tab", '', "b2 FVW", keys=["Tab"])
left("a-mouse-focus-and-Tab", '', "bt FVW", click=place("bt"), keys=["Tab"], target="bt")

# J: :hover, like :focus-within, ends at an element in the top layer of its document.
BOX = 'position:fixed;left:0;top:0;margin:0;border:0;padding:0;width:100px;height:50px'
TOLD = 'document.addEventListener("mouseup",function(){setTimeout(function(){say(H(all("html body par pp dl")))},0)});'
got = run("hover-popover", '#pp{' + BOX + '}',
    '<div id=par><div id=pp popover></div><dialog id=dl></dialog></div>', TOLD + '$("pp").showPopover();', click=(20, 20))
expect(":hover in a shown popover", got, ["pp"])
got = run("hover-modal", '#dl{' + BOX + '}',
    '<div id=par><div id=pp></div><dialog id=dl></dialog></div>', TOLD + '$("dl").showModal();', click=(20, 20))
expect(":hover in a modal dialog", got, ["dl"])
got = run("hover-shown", '#dl{' + BOX + '}',
    '<div id=par><div id=pp></div><dialog id=dl></dialog></div>', TOLD + '$("dl").show();', click=(20, 20))
expect(":hover in a dialog that is not modal", got, ["html body par dl"])
got = run("hover-frame", 'iframe{border:0;position:fixed;left:0;top:0;width:100px;height:50px}',
    '<iframe id=fr srcdoc="<style>' + STATES + '#pp{' + BOX + '}</style><body id=ib><div id=pp popover></div>"></iframe>',
    'window.onload=function(){var d=$("fr").contentDocument,pp=d.getElementById("pp");pp.showPopover();'
    'd.addEventListener("mouseup",function(){setTimeout(function(){'
    'say(H(all("body fr"))+" / "+H([["ib",d.body],["pp",pp]]))},0)})}', click=(20, 20))
expect(":hover in a popover of an iframe stays on the iframe outside", got, ["body fr / pp"])

print("browser-focus-selectors-host-test: " + ("FAIL" if failures else "PASS"))
sys.exit(1 if failures else 0)
PY
