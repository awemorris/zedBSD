#!/bin/sh
# Checks popovertarget click activation: runs once after all page listeners
# even when stopPropagation or stopImmediatePropagation is called, respects
# preventDefault, tree removal, disabled state, and popovertarget changes
# during listeners, the user's click and keys, forms and labels, supports show/hide/toggle actions, and resists page
# mutations of Event.prototype and addEventListener.
# Last line: browser-popover-stop-propagation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-popover-stop-propagation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-popover-stop-propagation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-popover-stop-propagation.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Popover click activation</title>
<body>
<button id="b1" popovertarget="p1">b1</button><div id="p1" popover>p1</div>
<div id="wrap"><button id="b2" popovertarget="p2">b2</button></div><div id="p2" popover>p2</div>
<button id="b3" popovertarget="p3">b3</button><div id="p3" popover>p3</div>
<button id="b4" popovertarget="p4">b4</button><div id="p4" popover>p4</div>
<button id="b5" popovertarget="p5">b5</button><div id="p5" popover>p5</div>
<button id="b6" popovertarget="p6">b6</button><div id="p6" popover>p6</div>
<button id="b7" popovertarget="p7">b7</button><div id="p7" popover>p7</div>
<button id="b8" popovertarget="p8">b8</button><div id="p8" popover>p8</div><div id="p8b" popover>p8b</div>
<button id="b9" popovertarget="p9" popovertargetaction="show">b9</button><div id="p9" popover>p9</div>
<button id="b10" popovertarget="p10" popovertargetaction="hide">b10</button><div id="p10" popover>p10</div>
<button id="b11" popovertarget="p11" popovertargetaction="toggle">b11</button><div id="p11" popover>p11</div>
<button id="b12" popovertarget="p12">b12</button><div id="p12" popover>p12</div>
<div id="o9"></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}
function isOpen(id) {
	return document.getElementById(id).matches(':popover-open');
}

/* 1. stopPropagation on button still activates popover. */
b1.addEventListener('click', function (e) { e.stopPropagation(); });
b1.click();
check('stop-propagation', String(isOpen('p1')), 'true');
if (isOpen('p1')) p1.hidePopover();

/* 2. stopImmediatePropagation on capture ancestor still activates popover. */
wrap.addEventListener('click', function (e) { e.stopImmediatePropagation(); }, true);
b2.click();
check('stop-immediate-capture-ancestor', String(isOpen('p2')), 'true');
if (isOpen('p2')) p2.hidePopover();

/* Negative guard 1: preventDefault suppresses popover activation. */
b3.addEventListener('click', function (e) { e.preventDefault(); });
b3.click();
check('neg1-prevent-default', String(isOpen('p3')), 'false');

/* 3. stopImmediatePropagation on window capture still activates popover. */
window.addEventListener('click', function (e) {
	if (e.target === b4) e.stopImmediatePropagation();
}, true);
b4.click();
check('stop-immediate-window-capture', String(isOpen('p4')), 'true');
if (isOpen('p4')) p4.hidePopover();

/* 4. Activation runs once after all page listeners including window bubble. */
var order = [];
var toggleCount = 0;
p5.addEventListener('beforetoggle', function () { toggleCount++; });
b5.addEventListener('click', function () { order.push('btn:' + isOpen('p5')); });
window.addEventListener('click', function (e) {
	if (e.target === b5) order.push('win:' + isOpen('p5'));
});
b5.click();
order.push('after:' + isOpen('p5'));
check('order-after-all-listeners', order.join(','), 'btn:false,win:false,after:true');
check('activated-once', String(toggleCount), '1');
if (isOpen('p5')) p5.hidePopover();

/* Negative guard 2: button removed during listener does not activate. */
b6.addEventListener('click', function () { b6.remove(); });
b6.click();
check('neg2-removed-in-listener', String(isOpen('p6')), 'false');

/* Negative guard 3: button disabled during listener does not activate. */
b7.addEventListener('click', function () { b7.disabled = true; });
b7.click();
check('neg3-disabled-in-listener', String(isOpen('p7')), 'false');

/* 5. popovertarget changed during listener opens the new target. */
b8.addEventListener('click', function () { b8.setAttribute('popovertarget', 'p8b'); });
b8.click();
check('target-changed-old', String(isOpen('p8')), 'false');
check('target-changed-new', String(isOpen('p8b')), 'true');
if (isOpen('p8b')) p8b.hidePopover();

/* 6. popovertargetaction: show, hide, toggle. */
b9.click();
check('action-show-1', String(isOpen('p9')), 'true');
b9.click();
check('action-show-2', String(isOpen('p9')), 'true');
p9.hidePopover();

b10.click();
check('action-hide-closed', String(isOpen('p10')), 'false');
p10.showPopover();
b10.click();
check('action-hide-open', String(isOpen('p10')), 'false');

b11.click();
check('action-toggle-open', String(isOpen('p11')), 'true');
b11.click();
check('action-toggle-close', String(isOpen('p11')), 'false');

/* 7. Plain Event('click') does not activate; non-bubbling MouseEvent('click') does. */
b11.dispatchEvent(new Event('click', { bubbles: true, cancelable: true }));
check('plain-event-no-activate', String(isOpen('p11')), 'false');
b11.dispatchEvent(new MouseEvent('click', { bubbles: false, cancelable: true }));
check('mouse-event-nonbubble-activates', String(isOpen('p11')), 'true');
if (isOpen('p11')) p11.hidePopover();

/* 8. Page mutating Event.prototype and EventTarget.prototype.addEventListener does not break activation. */
var origCP = Event.prototype.composedPath;
var origAdd = EventTarget.prototype.addEventListener;
Event.prototype.composedPath = function () { return []; };
Object.defineProperty(Event.prototype, 'defaultPrevented', { get: function () { return true; }, configurable: true });
EventTarget.prototype.addEventListener = function () {};
b12.click();
check('mutated-prototypes-still-activate', String(isOpen('p12')), 'true');
Event.prototype.composedPath = origCP;
EventTarget.prototype.addEventListener = origAdd;

/* 9. The same event dispatched again activates again; a click that does not bubble activates only its target. */
o9.innerHTML = '<button id="b13" popovertarget="p13"><i id="i13">x</i></button><div id="p13" popover>p13</div>';
var again = new MouseEvent('click', { bubbles: true }), seen = [];
for (var turn = 0; turn < 3; turn++) { b13.dispatchEvent(again); seen.push(isOpen('p13')); }
check('same-event-again', seen.join(), 'true,false,true');
p13.hidePopover();
i13.dispatchEvent(new MouseEvent('click'));
check('nonbubbling-child', String(isOpen('p13')), 'false');

/* 10. A button that submits or resets a form activates no popover; one of type button does. */
o9.innerHTML = '<form id="f14"><button id="b14" popovertarget="p14">s</button><button id="r14" type="reset" popovertarget="p14">r</button>' +
	'<button id="t14" type="button" popovertarget="p14">b</button></form><div id="p14" popover>p14</div>';
var submits = 0;
f14.onsubmit = function (e) { submits++; e.preventDefault(); };
b14.click();
r14.click();
check('submit-reset-no-popover', submits + ' ' + isOpen('p14'), '1 false');
t14.click();
check('type-button-in-form', String(isOpen('p14')), 'true');
p14.hidePopover();

/* 11. A label's click activates its button; a listener that takes the button's frame away is safe. */
o9.innerHTML = '<label id="l15" for="b15">l</label><button id="b15" popovertarget="p15">b</button><div id="p15" popover>p15</div><iframe id="f15"></iframe>';
b15.onclick = function (e) { e.stopImmediatePropagation(); };
l15.click();
check('label', String(isOpen('p15')), 'true');
p15.hidePopover();
var inner = f15.contentDocument;
inner.body.innerHTML = '<button popovertarget="q">b</button><div id="q" popover>q</div>';
inner.getElementById('q').addEventListener('beforetoggle', function () { f15.remove(); });
inner.querySelector('button').click();
check('frame-removed', String(inner.getElementById('q').matches(':popover-open')), 'false');
o9.innerHTML = '';

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

# The user's click and keys at a button whose listener stops the event ($1), and whether its popover opens.
user_page() {
	cat > "$work/user-$1.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}button{position:absolute;left:10px;top:10px;width:100px;height:40px}</style>
<button id="b" autofocus popovertarget="p">b</button><div id="p" popover>p</div>
<script>
b.addEventListener('click', function (e) {
	e.$1();
	setTimeout(function () { console.log('USER ' + e.isTrusted + ' ' + p.matches(':popover-open')); }, 50);
});
</script>
HTML
}
user=PASS
user_check() {
	timeout 60 "$browser" --run --settle-ms=300 "$2" "$work/user-$1.html" > "$work/user.out" 2>&1
	if grep -q "USER true $3" "$work/user.out"; then echo "PASS user $1 $2"; else echo "FAIL user $1 $2"; user=FAIL; fi
}
for stop in stopPropagation stopImmediatePropagation preventDefault; do user_page $stop; done
user_check stopPropagation --click=30,20 true
user_check stopImmediatePropagation --click=30,20 true
user_check stopPropagation --key=Enter true
user_check stopPropagation --key=Space true
user_check preventDefault --click=30,20 false

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if [ $user = PASS ] && grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
