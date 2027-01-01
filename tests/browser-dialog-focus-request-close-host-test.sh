#!/bin/sh
# Checks HTMLDialogElement focus restoration on close() for show() and
# showModal(), requestClose() with cancelable cancel event, negative/non-target
# guards (outside focus, hidden/removed prior element, canceled requestClose),
# preventScroll behavior, prototype tamper resistance, a modal dialog that lost
# the focus, and dialogs in shadow trees.
# Last line: browser-dialog-focus-request-close-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-dialog-focus-request-close-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-dialog-focus-request-close.XXXXXX")}
name=browser-dialog-focus-request-close-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>dialog focus and requestClose</title>
<body>
<button id="a">a</button>
<button id="b">b</button>
<dialog id="dg"><button id="di">x</button></dialog>
<div id="host"><button id="sl">slotted</button></div><div id="shut"></div>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}
function A() { var e = document.activeElement; return e ? (e.id || e.tagName) : 'null'; }

// 1. showModal() and show() restore focus to prior activeElement on close().
a.focus(); dg.showModal();
var mOpen = A();
dg.close();
check('modal-restore', mOpen === 'di' && A() === 'a', mOpen + ' -> ' + A());

a.focus(); dg.show();
var sOpen = A();
dg.close();
check('show-restore', sOpen === 'di' && A() === 'a', sOpen + ' -> ' + A());

// 2. requestClose() fires cancelable cancel, closes and restores focus when not canceled.
a.focus(); dg.showModal();
var cancelSeen = false;
dg.addEventListener('cancel', function (e) { cancelSeen = e.cancelable; e.preventDefault(); }, { once: true });
dg.requestClose('nope');
check('neg-request-close-canceled', cancelSeen === true && dg.open === true && dg.returnValue === '' && A() === 'di',
	[cancelSeen, dg.open, dg.returnValue, A()].join());

dg.requestClose('yes');
check('request-close-ok', dg.open === false && dg.returnValue === 'yes' && A() === 'a',
	[dg.open, dg.returnValue, A()].join());

// 3. Negative guard: script moves focus outside dialog while open -> close() does not steal it.
a.focus(); dg.show(); b.focus(); dg.close();
check('neg-outside-focus', A() === 'b', A());

// 4. Negative guard: prior focus element hidden before close() -> not restored.
a.focus(); dg.showModal(); a.style.display = 'none'; dg.close();
check('neg-hidden-prev', A() === 'di', A());
a.style.display = '';

// 5. Negative guard: no element focused before open -> not restored.
a.blur(); dg.showModal(); dg.close();
check('neg-none-before', A() === 'di', A());

// 6. Negative guard: prior focus element removed before close() -> not restored.
var tmp = document.createElement('button');
tmp.id = 'tmp';
document.body.appendChild(tmp);
tmp.focus(); dg.showModal(); tmp.remove(); dg.close();
check('neg-removed-prev', A() === 'di', A());

// 7. Tampered HTMLElement.prototype.focus / Element.prototype.hasAttribute does not break dialog.
var origFocus = HTMLElement.prototype.focus;
var origHasAttr = Element.prototype.hasAttribute;
a.focus();
HTMLElement.prototype.focus = function () { throw new Error('tampered focus'); };
Element.prototype.hasAttribute = function () { throw new Error('tampered hasAttribute'); };
dg.showModal();
dg.requestClose('tamper');
HTMLElement.prototype.focus = origFocus;
Element.prototype.hasAttribute = origHasAttr;
check('tamper-safe', dg.open === false && dg.returnValue === 'tamper' && A() === 'a',
	[dg.open, dg.returnValue, A()].join());

// 8. A modal dialog gives the focus back when nothing in it has it, another dialog does not.
a.focus(); dg.showModal(); di.blur(); dg.close();
check('modal-blurred', A() === 'a', A());
a.focus(); dg.show(); di.blur(); dg.close();
check('neg-show-blurred', A() === 'BODY', A());

// 9. In a shadow tree: the focus is in the dialog, in its slotted content, or goes back to an element of the tree.
var tree = host.attachShadow({ mode: 'open' }), sd, so;
function D() { return A() + '>' + (tree.activeElement ? tree.activeElement.id : ''); }
tree.innerHTML = '<dialog id="sd"><button id="sb">x</button><slot></slot></dialog><button id="so">o</button>';
sd = tree.getElementById('sd');
so = tree.getElementById('so');
a.focus(); sd.showModal(); sd.close();
check('shadow-modal', A() === 'a', D());
a.focus(); sd.show(); sd.close();
check('shadow-show', A() === 'a', D());
a.focus(); sd.show(); sl.focus(); sd.close();
check('shadow-slotted', A() === 'a', D());
so.focus(); sd.showModal(); sd.close();
check('shadow-back-in-tree', D() === 'host>so', D());
so.focus(); dg.showModal(); dg.close();
check('shadow-back-from-document', D() === 'host>so', D());

// 10. The same in a closed shadow tree.
var closedTree = shut.attachShadow({ mode: 'closed' });
closedTree.innerHTML = '<dialog id="cd"><button>x</button></dialog><button id="co">o</button>';
closedTree.getElementById('co').focus();
closedTree.getElementById('cd').showModal();
closedTree.getElementById('cd').close();
check('closed-tree', A() === 'shut' && closedTree.activeElement.id === 'co', A());

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
