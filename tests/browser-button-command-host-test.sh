#!/bin/sh
# Checks button command and commandfor: the command event and its source, what show-modal, close, request-close and the popover
# commands do, custom commands, a canceled or removed target, the command and commandForElement attributes, buttons in forms
# (submit, reset, no type), disabled and shadow-tree buttons, and activation by the keys.
# Last line: browser-button-command-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-button-command-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-button-command-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-button-command.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>button command</title><body>
<dialog id="dl">d<button id="cb" commandfor="dl" command="close" value="vv"></button><button id="rc" commandfor="dl" command="request-close" value="rr"></button></dialog>
<div popover id="pp">p</div><div id="plain">x</div>
<button id="b1" commandfor="dl" command="show-modal"></button><button id="b2" commandfor="pp" command="toggle-popover"></button>
<button id="b3" commandfor="pp" command="--my"></button><button id="b4" commandfor="pp" command="bogus"></button>
<button id="s1" commandfor="pp" command="show-popover"></button><button id="h1" commandfor="pp" command="hide-popover"></button>
<button id="nd" commandfor="plain" command="show-modal"></button><button id="np" commandfor="plain" command="toggle-popover"></button>
<form id="f"><button id="fn" commandfor="pp" command="show-popover"></button><button id="fs" type="submit" commandfor="pp" command="show-popover"></button>
<button id="fr" type="reset" commandfor="pp" command="show-popover"></button><button id="fb" type="button" commandfor="pp" command="show-popover"></button></form>
<div id="host"></div>
<script>
function F(v) { return v && v.nodeType ? '<' + v.localName + '#' + v.id + '>' : Array.isArray(v) ? '[' + v.map(F) + ']' : String(v); }
function P(n, v) { console.log('@ ' + n + ' = ' + F(v)); }
function T(n, f) { try { P(n, f()); } catch (e) { P(n, 'THROW ' + e.name + ': ' + e.message); } }
function isOpen(e) { return e.matches(':popover-open'); }
for (const i of ['dl', 'pp', 'plain']) for (const k of ['command', 'cancel', 'close', 'beforetoggle'])
	document.getElementById(i).addEventListener(k, e => P('EV ' + i + ' ' + k, [e.constructor.name, e.command, e.source && e.source.id, e.cancelable, e.bubbles, e.composed, e.isTrusted]));
P('cmds', [b1.command, b2.command, b3.command, b4.command, b1.commandForElement]);
T('set', () => { b4.command = 'SHOW-POPOVER'; return [b4.command, b4.getAttribute('command')]; });
b1.click(); P('open', dl.open); cb.click(); P('open2', [dl.open, dl.returnValue]);
b1.click(); rc.click(); P('requested', [dl.open, dl.returnValue]);
b2.click(); P('pop', isOpen(pp)); b2.click(); P('popped', isOpen(pp));
b3.click();
T('cfe', () => { b4.commandForElement = dl; return [b4.commandForElement, b4.getAttribute('commandfor')]; });
T('cfe bad', () => { b4.commandForElement = 3; });
T('cfe null', () => { b4.commandForElement = null; return b4.hasAttribute('commandfor'); });
T('cancel cmd', () => { dl.addEventListener('command', e => e.preventDefault(), { once: true }); b1.click(); return dl.open; });
nd.click(); np.click(); P('not a dialog', plain.open);
s1.click(); P('show-popover', isOpen(pp)); s1.click(); P('show again', isOpen(pp)); h1.click(); P('hide-popover', isOpen(pp));
let submits = 0, resets = 0;
f.addEventListener('submit', e => { submits++; e.preventDefault(); });
f.addEventListener('reset', () => resets++);
P('form types', [fn.type, fs.type, fr.type, fb.type]);
fn.click(); P('no type', [submits, resets, isOpen(pp)]);
fs.click(); P('submit', [submits, resets, isOpen(pp)]);
fr.click(); P('reset', [submits, resets, isOpen(pp)]);
fb.click(); P('button', [submits, resets, isOpen(pp)]); pp.hidePopover();
b2.disabled = true; b2.click(); P('disabled', isOpen(pp)); b2.disabled = false;
const sh = host.attachShadow({ mode: 'open' });
sh.innerHTML = '<div popover id="sp">s</div><button id="sb" command="show-popover" commandfor="sp"></button>';
sh.getElementById('sp').addEventListener('command', e => P('shadow source', e.source));
sh.getElementById('sb').click(); P('shadow', isOpen(sh.getElementById('sp'))); sh.getElementById('sp').hidePopover();
const pop = pp;
b2.addEventListener('click', () => pop.remove(), { once: true });
pop.addEventListener('command', () => P('removed got command', 1), { once: true });
b2.click(); P('removed', [pop.isConnected]);
document.body.append(pop);
pop.addEventListener('command', () => pop.remove(), { once: true });
b2.click(); P('removed in event', isOpen(pop));
</script>
HTML
want='@ cmds = [show-modal,toggle-popover,--my,,<dialog#dl>]
@ set = [show-popover,SHOW-POPOVER]
@ EV dl command = [CommandEvent,show-modal,b1,true,false,true,true]
@ EV dl beforetoggle = [ToggleEvent,undefined,b1,true,false,true,false]
@ open = true
@ EV dl command = [CommandEvent,close,cb,true,false,true,true]
@ EV dl beforetoggle = [ToggleEvent,undefined,cb,false,false,true,false]
@ open2 = [false,vv]
@ EV dl command = [CommandEvent,show-modal,b1,true,false,true,true]
@ EV dl beforetoggle = [ToggleEvent,undefined,b1,true,false,true,false]
@ EV dl command = [CommandEvent,request-close,rc,true,false,true,true]
@ EV dl cancel = [Event,undefined,undefined,true,false,false,true]
@ EV dl beforetoggle = [ToggleEvent,undefined,rc,false,false,true,false]
@ requested = [false,rr]
@ EV pp command = [CommandEvent,toggle-popover,b2,true,false,true,true]
@ EV pp beforetoggle = [ToggleEvent,undefined,b2,true,false,true,false]
@ pop = true
@ EV pp command = [CommandEvent,toggle-popover,b2,true,false,true,true]
@ EV pp beforetoggle = [ToggleEvent,undefined,b2,false,false,true,false]
@ popped = false
@ EV pp command = [CommandEvent,--my,b3,true,false,true,true]
@ cfe = [<dialog#dl>,]
@ cfe bad = THROW TypeError: Failed to set the '\''commandForElement'\'' property on '\''HTMLButtonElement'\'': Failed to convert value to '\''Element'\''.
@ cfe null = false
@ EV dl command = [CommandEvent,show-modal,b1,true,false,true,true]
@ cancel cmd = false
@ EV plain command = [CommandEvent,toggle-popover,np,true,false,true,true]
@ not a dialog = undefined'
# The part up to here is what the events and attributes must be; the rest is what the form, disabled and removal cases give.
rest='@ show-popover = true
@ show again = true
@ hide-popover = false
@ form types = [button,submit,reset,button]
@ no type = [0,0,false]
@ submit = [1,0,false]
@ reset = [1,1,false]
@ button = [1,1,true]
@ disabled = false
@ shadow source = <button#sb>
@ shadow = true
@ removed = [false]
@ removed got command = 1
@ removed in event = false'
got=$(timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" 2>&1 | grep '^@ ')
# The popover commands of the middle part also fire command and beforetoggle events; only the results are compared there.
first=$(printf '%s\n' "$got" | sed -n "1,$(printf '%s\n' "$want" | wc -l)p")
others=$(printf '%s\n' "$got" | sed "1,$(printf '%s\n' "$want" | wc -l)d" | grep -v '^@ EV ')
failed=0
if [ "$first" != "$want" ]; then
	echo "FAIL events and attributes"
	printf '%s\n' "$first" > "$work/first.got"
	printf '%s\n' "$want" > "$work/first.want"
	diff "$work/first.want" "$work/first.got"
	failed=1
else
	echo "PASS events and attributes"
fi
if [ "$others" != "$rest" ]; then
	echo "FAIL forms, disabled, shadow and removal"
	printf '%s\n' "$others" > "$work/rest.got"
	printf '%s\n' "$rest" > "$work/rest.want"
	diff "$work/rest.want" "$work/rest.got"
	failed=1
else
	echo "PASS forms, disabled, shadow and removal"
fi

# Enter and Space on a focused command button.
cat > "$work/keys.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body><div popover id="p">p</div><button id="b" autofocus commandfor="p" command="toggle-popover">b</button>
<script>addEventListener('keyup', () => setTimeout(() => console.log('@ ' + p.matches(':popover-open')), 0), true);</script>
HTML
keys=$(timeout 60 "$browser" --run --settle-ms=300 --key=Enter,Space "$work/keys.html" 2>&1 | grep '^@ ')
if [ "$keys" = '@ true
@ false' ]; then
	echo "PASS keys"
else
	echo "FAIL keys: $keys"
	failed=1
fi

if [ $failed = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
