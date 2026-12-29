#!/bin/sh
# Checks on the Linux host that document.execCommand("undo") and ("redo"), and queryCommandEnabled of them, work with
# the history of the user's edits of the document's text controls and editing hosts: the newest edit first, whatever has
# the focus, with input told and beforeinput not.  What is expected is what Chromium 156 does, but that an undo of a
# host's edit asked while a button has the focus moves the focus to the host, where Chromium leaves it.
# Last line: browser-editing-execcommand-undo-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-execcommand-undo-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-editing-execcommand-undo}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-editing-execcommand-undo-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

# Escape runs the next of STEPS.  Each line ends with the values of #i and #o, what has the focus, and whether undo and redo are enabled.
SCRIPT = """
function E(i){return document.getElementById(i)}
function v(){return ["i","o"].map(function(n){var e=E(n);return e?JSON.stringify(e.value):""}).join("/")+" @"+(document.activeElement.id||document.activeElement.nodeName)}
function q(){return +document.queryCommandEnabled("undo")+","+ +document.queryCommandEnabled("redo")}
function x(c){var d=document.execCommand(c);console.log(c+" "+d+" "+v()+" "+q())}
["beforeinput","input"].forEach(function(t){document.addEventListener(t,function(e){if(/^history/.test(e.inputType))console.log(t+" "+e.target.id+" "+e.inputType+" "+e.data+" "+e.isTrusted+" "+e.cancelable+" "+e.bubbles)},true)});
var STEPS=[];
document.addEventListener("keydown",function(e){if(e.key==="Escape"){e.preventDefault();STEPS.shift()()}},true);
document.addEventListener("keyup",function(e){if(e.key!=="Escape")console.log("= "+v()+" "+q())},true);
"""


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

# The commands in a field and a textarea, and with the keys.
check("supported", "<input id=i>",
    'console.log([document.queryCommandSupported("undo"),document.queryCommandSupported("Redo"),q()]+"");x("undo");E("i").focus();x("undo");x("redo")',
    "".split(),
    'true,true,0,0 | undo false ""/ @BODY 0,0 | undo false ""/ @i 0,0 | redo false ""/ @i 0,0')
check("field", "<input id=i>",
    'E("i").focus();STEPS=[function(){x("undo")},function(){x("undo")},function(){x("redo")},function(){x("REDO")}];',
    "a b Escape Escape Escape Escape".split(),
    '= "a"/ @i 1,0 | = "ab"/ @i 1,0 | input i historyUndo null true false true | undo true ""/ @i 0,1 | undo false ""/ @i 0,1 | input i historyRedo null true false true | redo true "ab"/ @i 1,0 | REDO false "ab"/ @i 1,0')
check("area", "<textarea id=i></textarea>",
    'E("i").focus();STEPS=[function(){x("undo")},function(){x("redo")}];',
    "a Enter b Escape Escape".split(),
    '= "a"/ @i 1,0 | = "a\\n"/ @i 1,0 | = "a\\nb"/ @i 1,0 | input i historyUndo null true false true | undo true ""/ @i 0,1 | input i historyRedo null true false true | redo true "a\\nb"/ @i 1,0')
check("keys-mixed", "<input id=i>",
    'E("i").focus();STEPS=[function(){x("undo")},function(){x("redo")}];',
    "a b Escape ctrl+y ctrl+z Escape".split(),
    '= "a"/ @i 1,0 | = "ab"/ @i 1,0 | input i historyUndo null true false true | undo true ""/ @i 0,1 | beforeinput i historyRedo null true true true | input i historyRedo null true false true | = "ab"/ @i 1,0 | beforeinput i historyUndo null true true true | input i historyUndo null true false true | = ""/ @i 0,1 | input i historyRedo null true false true | redo true "ab"/ @i 1,0')
check("password", "<input id=i type=password>",
    'E("i").focus();STEPS=[function(){x("undo")},function(){x("redo")}];',
    "a Escape Escape".split(),
    '= "a"/ @i 1,0 | input i historyUndo null true false true | undo true ""/ @i 0,1 | input i historyRedo null true false true | redo true "a"/ @i 1,0')
check("number", "<input id=i type=number>",
    'E("i").focus();STEPS=[function(){x("undo")},function(){x("redo")}];',
    "1 2 Escape Escape".split(),
    '= "1"/ @i 1,0 | = "12"/ @i 1,0 | input i historyUndo null true false true | undo true ""/ @i 0,1 | input i historyRedo null true false true | redo true "12"/ @i 1,0')
check("insert", "<input id=i>",
    'E("i").focus();STEPS=[function(){document.execCommand("insertText",false,"QQ");x("undo")},function(){x("redo")}];',
    "Escape Escape".split(),
    'input i historyUndo null true false true | undo true ""/ @i 0,1 | input i historyRedo null true false true | redo true "QQ"/ @i 1,0')
check("delete", "<input id=i>",
    'E("i").focus();STEPS=[function(){E("i").select();document.execCommand("delete");x("undo")},function(){x("redo")}];',
    "a b Escape Escape".split(),
    '= "a"/ @i 1,0 | = "ab"/ @i 1,0 | input i historyUndo null true false true | undo true "ab"/ @i 1,1 | input i historyRedo null true false true | redo true ""/ @i 1,0')
check("redo-dropped", "<input id=i>",
    'E("i").focus();STEPS=[function(){x("undo")},function(){x("redo")}];',
    "a Escape b Escape".split(),
    '= "a"/ @i 1,0 | input i historyUndo null true false true | undo true ""/ @i 0,1 | = "b"/ @i 1,0 | redo false "b"/ @i 1,0')
check("no-beforeinput", "<input id=i>",
    'E("i").focus();document.addEventListener("beforeinput",function(e){if(/^history/.test(e.inputType))e.preventDefault()});STEPS=[function(){x("undo")}];',
    "a Escape".split(),
    '= "a"/ @i 1,0 | input i historyUndo null true false true | undo true ""/ @i 0,1')
check("nested", "<input id=i>",
    'E("i").focus();E("i").addEventListener("input",function(e){if(e.inputType==="historyUndo")console.log("nested "+document.execCommand("undo"))});STEPS=[function(){x("undo")}];',
    "a ArrowLeft b Escape".split(),
    '= "a"/ @i 1,0 | = "a"/ @i 1,0 | = "ba"/ @i 1,0 | input i historyUndo null true false true | nested false | undo true "a"/ @i 1,1')

# Whatever has the focus, the newest edit of the document.
check("button", "<input id=i><button id=u>u</button>",
    'E("i").focus();STEPS=[function(){E("u").focus();console.log(q());x("undo")}];',
    "a b Escape".split(),
    '= "a"/ @i 1,0 | = "ab"/ @i 1,0 | 1,0 | input i historyUndo null true false true | undo true ""/ @u 0,1')
check("body", "<input id=i>",
    'E("i").focus();STEPS=[function(){E("i").blur();x("undo")}];',
    "a b Escape".split(),
    '= "a"/ @i 1,0 | = "ab"/ @i 1,0 | input i historyUndo null true false true | undo true ""/ @BODY 0,1')
check("two-fields", "<input id=i><input id=o>",
    'E("i").focus();STEPS=[function(){E("o").focus()},function(){x("undo")},function(){x("undo")},function(){x("redo")},function(){x("redo")}];',
    "a Escape b Escape Escape Escape Escape".split(),
    '= "a"/"" @i 1,0 | = "a"/"b" @o 1,0 | input o historyUndo null true false true | undo true "a"/"" @o 1,1 | input i historyUndo null true false true | undo true ""/"" @i 0,1 | input i historyRedo null true false true | redo true "a"/"" @i 1,1 | input o historyRedo null true false true | redo true "a"/"b" @o 1,0')
check("newest-first", "<input id=i><input id=o>",
    'E("i").focus();STEPS=[function(){E("o").focus()},function(){E("i").focus()},function(){x("undo")},function(){x("undo")},function(){x("undo")}];',
    "a Escape b Escape c Escape Escape Escape".split(),
    '= "a"/"" @i 1,0 | = "a"/"b" @o 1,0 | = "ac"/"b" @i 1,0 | input i historyUndo null true false true | undo true "a"/"b" @i 1,1 | input o historyUndo null true false true | undo true "a"/"" @o 1,1 | input i historyUndo null true false true | undo true ""/"" @i 0,1')
check("removed", "<input id=i>",
    'E("i").focus();STEPS=[function(){var k=E("i");k.remove();console.log(q());document.body.append(k);x("undo")}];',
    "a Escape".split(),
    '= "a"/ @i 1,0 | 0,0 | undo false "a"/ @BODY 0,0')
# A host with the focus and nothing typed in it leaves the field's edit the newest.
check("editing-host", "<input id=i><div id=ce contenteditable>z</div>",
    'E("i").focus();STEPS=[function(){E("ce").focus();console.log(q());x("undo");console.log(E("ce").textContent)}];',
    "a Escape".split(),
    '= "a"/ @i 1,0 | 1,0 | input i historyUndo null true false true | undo true ""/ @i 0,1 | z')
EDITS = '<input id=i><div id=ce contenteditable>z</div><button id=u>u</button>'
check("field-then-host", EDITS,
    'E("i").focus();STEPS=[function(){E("ce").focus()},function(){E("u").focus();console.log(q());x("undo");console.log(E("ce").textContent)}];',
    "a b Escape q Escape".split(),
    '= "a"/ @i 1,0 | = "ab"/ @i 1,0 | = "ab"/ @ce 1,0 | 1,0 | input ce historyUndo null true false true | undo true "ab"/ @ce 1,1 | z')
check("host-then-field", EDITS,
    'E("ce").focus();STEPS=[function(){E("i").focus()},function(){E("u").focus();console.log(q());x("undo");console.log(E("ce").textContent)}];',
    "q Escape a Escape".split(),
    '= ""/ @ce 1,0 | = "a"/ @i 1,0 | 1,0 | input i historyUndo null true false true | undo true ""/ @u 1,1 | qz')

# Each document has a history of its own.
check("other-document", "<input id=i>",
    'E("i").focus();STEPS=[function(){var d=document.implementation.createHTMLDocument("");console.log(d.execCommand("undo")+" "+d.queryCommandEnabled("undo"))}];',
    "a Escape".split(),
    '= "a"/ @i 1,0 | false false')
check("frame-focused", '<input id=i><iframe id=k srcdoc="<input id=j>"></iframe>',
    'E("i").focus();STEPS=[function(){E("k").contentDocument.getElementById("j").focus();x("undo");x("redo")}];',
    "a Escape".split(),
    '= "a"/ @i 1,0 | input i historyUndo null true false true | undo true ""/ @k 0,1 | input i historyRedo null true false true | redo true "a"/ @k 1,0')
check("frame-asked", '<input id=i><iframe id=k srcdoc="<input id=j>"></iframe>',
    'E("i").focus();STEPS=[function(){var d=E("k").contentDocument;console.log(d.queryCommandEnabled("undo")+" "+d.execCommand("undo")+" "+v());x("undo")}];',
    "a Escape".split(),
    '= "a"/ @i 1,0 | false false "a"/ @i | input i historyUndo null true false true | undo true ""/ @i 0,1')

print("%d failed" % failures)
sys.exit(1 if failures else 0)
PY
status=$?
if [ "$status" -eq 0 ]; then echo "browser-editing-execcommand-undo-host-test: PASS"; exit 0; fi
echo "browser-editing-execcommand-undo-host-test: FAIL"
exit 1
