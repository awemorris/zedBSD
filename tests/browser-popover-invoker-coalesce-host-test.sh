#!/bin/sh
# Checks popovertarget / popovertargetaction button invocation, ToggleEvent
# source, coalesced toggle events, popoverTargetElement/popoverTargetAction
# IDL properties, negative guards (preventDefault, disabled, form submit),
# and prototype tamper resistance.
# Last line: browser-popover-invoker-coalesce-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-popover-invoker-coalesce-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-popover-invoker-coalesce.XXXXXX")}
name=browser-popover-invoker-coalesce-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>popover invoker and coalesce</title>
<body>
<button id="pb" popovertarget="pp">p</button>
<div id="pp" popover><button id="pi">i</button></div>
<form id="f" onsubmit="event.preventDefault()">
  <button id="sb" popovertarget="pp">submit</button>
  <button id="nb" type="button" popovertarget="pp">btn</button>
</form>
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
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms || 30); }); }

var log = [];
['beforetoggle', 'toggle'].forEach(function (t) {
	pp.addEventListener(t, function (e) {
		log.push(t + ' ' + e.oldState + '>' + e.newState + ' ' + (e.source && e.source.id));
	});
});

(async function () {
	// 1. Toggle open and close via button click, with source set on beforetoggle and toggle.
	pb.click(); await wait();
	check('click-open', log.splice(0).join() === 'beforetoggle closed>open pb,toggle closed>open pb' && pp.matches(':popover-open') === true,
		pp.matches(':popover-open'));
	pb.click(); await wait();
	check('click-close', log.splice(0).join() === 'beforetoggle open>closed pb,toggle open>closed pb' && pp.matches(':popover-open') === false,
		pp.matches(':popover-open'));

	// 2. Coalesced toggle event on synchronous showPopover() + hidePopover().
	pp.showPopover();
	pp.hidePopover();
	await wait();
	check('coalesce-toggle', log.splice(0).join() === 'beforetoggle closed>open null,beforetoggle open>closed null,toggle closed>closed null',
		'coalesce');

	// 3. popoverTargetAction: hide on closed is no-op, show twice fires once, bogus reflects as toggle.
	pb.popoverTargetAction = 'hide';
	pb.click(); await wait();
	check('action-hide-closed', log.splice(0).join() === '' && pp.matches(':popover-open') === false, 'hide');
	pb.popoverTargetAction = 'show';
	pb.click(); pb.click(); await wait();
	check('action-show-twice', log.splice(0).join() === 'beforetoggle closed>open pb,toggle closed>open pb' && pp.matches(':popover-open') === true, 'show');
	pp.hidePopover(); await wait(); log.splice(0);
	pb.popoverTargetAction = 'bogus';
	check('idl-props', pb.popoverTargetElement === pp && pb.popoverTargetAction === 'toggle',
		(pb.popoverTargetElement === pp) + ',' + pb.popoverTargetAction);

	// 4. Negative guard 1: preventDefault() on click blocks popover invocation.
	pb.addEventListener('click', function (e) { e.preventDefault(); }, { once: true });
	pb.click(); await wait();
	check('neg-prevent-default', pp.matches(':popover-open') === false && log.splice(0).length === 0, 'preventDefault');

	// 5. Negative guard 2: disabled button does not invoke popover.
	pb.disabled = true;
	pb.click(); await wait();
	pb.disabled = false;
	check('neg-disabled', pp.matches(':popover-open') === false && log.splice(0).length === 0, 'disabled');

	// 6. Negative guard 3: form submit button does not invoke popover, while type=button inside form does.
	sb.click(); await wait();
	check('neg-form-submit', pp.matches(':popover-open') === false && log.splice(0).length === 0, 'form submit');
	nb.click(); await wait();
	check('form-type-button', pp.matches(':popover-open') === true, 'type=button');
	pp.hidePopover(); await wait(); log.splice(0);

	// 7. A reset button of a form only resets it; an invoker in a shadow tree works; the popover the source is in stays open.
	var box = document.createElement('div');
	document.body.appendChild(box);
	box.innerHTML = '<form><button type=reset id=rb popovertarget=m1></button></form><div id=host></div>' +
		'<div popover=manual id=m1></div><div popover id=a1><button id=ab popovertarget=a2></button></div><div popover id=a2></div>';
	rb.click();
	check('neg-form-reset', !m1.matches(':popover-open'), 'reset');
	var root = host.attachShadow({ mode: 'open' });
	root.innerHTML = '<button popovertarget=s1><b>x</b></button><div popover=manual id=s1></div>';
	root.querySelector('b').click();
	check('shadow-invoker', root.getElementById('s1').matches(':popover-open'), 'shadow');
	a1.showPopover();
	ab.click();
	check('nested-by-source', a1.matches(':popover-open') && a2.matches(':popover-open'), a1.matches(':popover-open') + ',' + a2.matches(':popover-open'));
	a1.hidePopover();
	check('nested-closes', !a2.matches(':popover-open'), 'a2');

	// 8. The attribute changed or removed after an element was set as the target.
	ab.popoverTargetElement = m1;
	var t1 = ab.popoverTargetElement === m1;
	ab.setAttribute('popovertarget', 'none');
	var t2 = ab.popoverTargetElement === null;
	ab.popoverTargetElement = m1;
	ab.removeAttribute('popovertarget');
	check('target-element', t1 && t2 && ab.popoverTargetElement === null, t1 + ',' + t2 + ',' + ab.popoverTargetElement);
	box.remove();

	// 9. Prototype tamper safety.
	var origGetAttr = Element.prototype.getAttribute;
	var origLower = String.prototype.toLowerCase;
	Element.prototype.getAttribute = function () { throw new Error('tampered getAttribute'); };
	String.prototype.toLowerCase = function () { throw new Error('tampered toLowerCase'); };
	pb.click(); await wait();
	var tOpen = pp.matches(':popover-open');
	pb.click(); await wait();
	var tClosed = !pp.matches(':popover-open');
	Element.prototype.getAttribute = origGetAttr;
	String.prototype.toLowerCase = origLower;
	check('tamper-safe', tOpen && tClosed, tOpen + ',' + tClosed);

	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
})();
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
