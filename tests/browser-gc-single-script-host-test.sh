#!/bin/sh
# Checks that long single-script loops creating and discarding DOM nodes,
# Events, RegExps, and Promises reclaim dead fixed bodies during script
# execution rather than growing without bound or hitting OOM.
# Also verifies covered-entrypoint lifetime stability under VM_GC_MOVE=64,
# VM_GC_VERIFY=1, and VM_GC_BODIES=1 for DOM nodes, Events, RegExps,
# Promises, timers, observers, nested iframe incumbent chains, and
# array/function callback natives, and for scripts document.write brought and
# code in strings.
# Last line: browser-gc-single-script-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-gc-single-script-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-gc-single-script}
name=browser-gc-single-script-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

run_bound() {
	case_name=$1
	rss_limit_kib=$2
	html_file="$work/$case_name.html"
	out_file="$work/$case_name.out"
	err_file="$work/$case_name.err"
	MALLOC_ARENA_MAX=1 timeout 180 /usr/bin/time -f 'RESIDENT %M' \
	    "$browser" --run --settle-ms=500 "$html_file" >"$out_file" 2>"$err_file"
	rc=$?
	rss=$(sed -n 's/^RESIDENT //p' "$err_file" | tail -n 1)
	if [ "$rc" -ne 0 ] || ! grep -q '^OK ' "$out_file"; then
		echo "FAIL $case_name (rc=$rc rss=${rss:-?}KiB)"
		cat "$out_file"
		failed=1
		return
	fi
	if [ -n "$rss" ] && [ "$rss" -gt "$rss_limit_kib" ]; then
		echo "FAIL $case_name (rss=${rss}KiB > limit=${rss_limit_kib}KiB)"
		failed=1
		return
	fi
	echo "PASS $case_name (rss=${rss:-?}KiB)"
}

# Runs a page while every COUNT-th allocation moves what is young, with the settings given besides, and expects the line "OK CASE".
run_moving() {
	case_name=$1
	moving=$2
	shift 2
	env VM_GC_MOVE="$moving" MALLOC_ARENA_MAX=1 "$@" \
	    timeout 180 "$browser" --run --settle-ms=2000 "$work/$case_name.html" \
	    >"$work/$case_name.out" 2>"$work/$case_name.err"
	rc=$?
	if [ "$rc" -ne 0 ] || ! grep -q "^OK $case_name\$" "$work/$case_name.out"; then
		echo "FAIL $case_name (rc=$rc)"
		cat "$work/$case_name.out"
		tail -n 20 "$work/$case_name.err"
		failed=1
		return
	fi
	echo "PASS $case_name (VM_GC_MOVE=$moving${*:+ $*})"
}

# 1. DOM element create-and-discard inside one script.
cat > "$work/create_element.html" <<'HTML'
<!DOCTYPE html><script>
var n = 0;
for (var i = 0; i < 1500000; i++) {
	var d = document.createElement("div");
	if (d.tagName === "DIV") n++;
}
console.log("OK " + n);
</script>
HTML
run_bound create_element 200000

# 2. Event create-and-dispatch inside one script.
cat > "$work/event_dispatch.html" <<'HTML'
<!DOCTYPE html><script>
var d = document.createElement("div");
var n = 0;
for (var i = 0; i < 2000000; i++) {
	var e = new Event("x");
	if (d.dispatchEvent(e)) n++;
}
console.log("OK " + n);
</script>
HTML
run_bound event_dispatch 200000

# 3. RegExp compile-and-discard inside one script.
cat > "$work/regexp_loop.html" <<'HTML'
<!DOCTYPE html><script>
var n = 0;
for (var i = 0; i < 2000000; i++) {
	var r = new RegExp("a" + (i & 1023));
	if (r.test("a1")) n++;
}
console.log("OK " + n);
</script>
HTML
run_bound regexp_loop 200000

# 4. Promise executor creating and discarding DOM nodes inside one script.
cat > "$work/promise_dom.html" <<'HTML'
<!DOCTYPE html><script>
var n = 0;
for (var i = 0; i < 1500000; i++) {
	var p = new Promise(function (resolve) {
		var d = document.createElement("div");
		resolve(d.nodeType);
	});
	if (p) n++;
}
console.log("OK " + n);
</script>
HTML
run_bound promise_dom 200000

# 5. A script that document.write put into the page, inline and from a file, and one written into a frame's stream.
cat > "$work/written_inline.html" <<'HTML'
<!DOCTYPE html><script>
document.write("<script>var n = 0; for (var i = 0; i < 3000000; i++) { if (document.createElement('div')) n++; } console.log('OK ' + n);</scr" + "ipt>");
</script>
HTML
run_bound written_inline 200000

cat > "$work/written_loop.js" <<'JS'
var n = 0;
for (var i = 0; i < 3000000; i++) {
	if (document.createElement("div")) n++;
}
console.log("OK " + n);
JS
cat > "$work/written_file.html" <<'HTML'
<!DOCTYPE html><script>
document.write("<script src='written_loop.js'></scr" + "ipt>");
</script>
HTML
run_bound written_file 200000

cat > "$work/written_frame.html" <<'HTML'
<!DOCTYPE html><body><iframe></iframe><script>
var inner = document.querySelector("iframe").contentDocument;
inner.open();
inner.write("<script>var n = 0; for (var i = 0; i < 3000000; i++) { if (document.createElement('div')) n++; } parent.console.log('OK ' + n);</scr" + "ipt>");
inner.close();
</script></body>
HTML
run_bound written_frame 200000

# 6. The loop in a function called with a spread, in one of another realm, and in the constructor that super() calls.
cat > "$work/apart_calls.html" <<'HTML'
<!DOCTYPE html><body><iframe></iframe><script>
var n = 0;
function loop() {
	for (var i = 0; i < 1000000; i++) {
		if (document.createElement("div")) n++;
	}
}
class Base { constructor() { loop(); } }
class Derived extends Base { constructor() { super(); } }
new Derived();
(function () { loop(); })(...[1, 2]);
new (class { constructor() { loop(); } })(...[1, 2]);
var inner = document.querySelector("iframe").contentWindow;
inner.loop = loop;
inner.eval("function other() { loop(); }");
inner.other();
console.log("OK " + n);
</script></body>
HTML
run_bound apart_calls 200000

# 7. Scripts that write scripts, that remove themselves and the element around them, and code in strings, while cells move.
cat > "$work/written_lifetime.html" <<'HTML'
<!DOCTYPE html><body><script>
var log = [];
function churn(count) {
	for (var i = 0; i < count; i++) {
		document.createElement("span");
		new RegExp("c" + (i & 31));
	}
}
function script(text) {
	return "<script>" + text + "</scr" + "ipt>";
}
document.write("<div id='a'>" + script("churn(100); log.push(1); document.write(script('churn(100); log.push(2); document.currentScript.remove(); churn(100);') + '<b id=x>x</b>'); churn(100); log.push(document.getElementById('x').textContent);") + "<i id='y'>y</i></div>");
log.push(document.getElementById("y").textContent);
document.writeln("<div id='gone'>" + script("document.getElementById('gone').remove(); churn(200); log.push(3);") + "<u id='late'>u</u></div>");
log.push(document.getElementById("late") === null);
document.write("<svg><script>churn(100); log.push(4);</scr" + "ipt></svg>");
document.write("<p id='p'>p</p>");
log.push(document.getElementById("p").textContent);

var frame = document.createElement("iframe");
document.body.appendChild(frame);
var inner = frame.contentDocument;
inner.open();
inner.write(script("parent.churn(100); document.write('<scr' + 'ipt>parent.churn(100); parent.log.push(5);</scr' + 'ipt>'); parent.log.push(6);"));
inner.write(script("var gone = parent.frame; gone.remove(); gone = null; parent.frame = null; parent.churn(300); parent.log.push(7);"));

/* The code is a string made for the call, and its this a number, which an object is made for. */
var sum = 0;
for (var i = 0; i < 200; i++) {
	sum += (function () {
		return eval("this + " + i + " + 'x'.length");
	}).call(5);
}
log.push(sum);

var want = "1,2,x,y,3,true,4,p,5,6,7," + (200 * 6 + 19900);
console.log((log.join() === want ? "OK" : "FAIL " + log.join()) + " written_lifetime");
</script></body>
HTML
run_moving written_lifetime 16 VM_GC_VERIFY=1 VM_GC_BODIES=1

# 8. Code in a string under a policy of trusted types, whose values and checks make cells between.
cat > "$work/trusted_code.html" <<'HTML'
<!DOCTYPE html><meta http-equiv="Content-Security-Policy" content="require-trusted-types-for 'script'"><script>
var sum = 0;
trustedTypes.createPolicy("default", {
	createScript: function (text) {
		for (var i = 0; i < 40; i++)
			document.createElement("span");
		return text;
	}
});
var policy = trustedTypes.createPolicy("own", { createScript: function (text) { return text + "+0"; } });
for (var i = 0; i < 60; i++) {
	sum += (function () {
		return eval(policy.createScript("this + " + i));
	}).call(1);
	sum += (0, eval)(policy.createScript("2 + " + i));
	sum += eval("3 + " + i);
}
console.log((sum === 6 * 60 + 3 * 1770 ? "OK" : "FAIL " + sum) + " trusted_code");
</script>
HTML
run_moving trusted_code 1

# 9. Covered entrypoints under aggressive moving, write-barrier verification, and frequent body release.
cat > "$work/covered_lifetime.html" <<'HTML'
<!DOCTYPE html><body><div id="root"></div><script>
var root = document.getElementById("root");
var bad = 0;
var evCount = 0;
var mutCount = 0;
var timerCount = 0;
var promiseCount = 0;
var nestedInner = 0;
var nestedAfter = 0;

/* Nested covered listeners where the inner listener detaches and drops the outer incumbent iframe. */
var outerTarget = document.createElement("div");
var innerTarget = document.createElement("div");
var frameHolder = { frame: document.createElement("iframe") };
document.body.appendChild(frameHolder.frame);
innerTarget.addEventListener("inner", function () {
	if (frameHolder.frame && frameHolder.frame.parentNode)
		frameHolder.frame.parentNode.removeChild(frameHolder.frame);
	frameHolder.frame = null;
	for (var k = 0; k < 120; k++) {
		document.createElement("span");
		new Event("churn");
		new RegExp("inc" + (k & 31));
	}
	nestedInner++;
});
var cw = frameHolder.frame.contentWindow;
cw.__outerTarget = outerTarget;
cw.__innerTarget = innerTarget;
cw.__markAfter = function () { nestedAfter++; };
cw.eval('__outerTarget.addEventListener("outer", function () { var t = __innerTarget; var m = __markAfter; __outerTarget = null; __innerTarget = null; __markAfter = null; t.dispatchEvent(new Event("inner")); m(); });');
cw = null;
outerTarget.dispatchEvent(new Event("outer"));

/* Nodes, Events, and RegExps surviving across covered dispatchEvent, listeners, and callbacks. */
var mo = new MutationObserver(function (records) {
	mutCount += records.length;
	for (var k = 0; k < 200; k++) {
		document.createElement("span");
		new RegExp("m" + (k & 31));
	}
});
mo.observe(root, { childList: true });

var holder = document.createElement("div");
holder.addEventListener("custom", function (ev) {
	var re = new RegExp("ev" + (evCount & 63));
	for (var k = 0; k < 100; k++) {
		document.createElement("i");
		new Event("tmp");
	}
	if (ev.type !== "custom" || !re.test("ev" + (evCount & 63)) || window.event !== ev)
		bad++;
	evCount++;
});

var items = [1, 2, 3, 4, 5, 6, 7, 8];
for (var round = 0; round < 30; round++) {
	var el = document.createElement("p");
	el.textContent = "r" + round;
	root.appendChild(el);
	holder.dispatchEvent(new Event("custom"));
	var mapped = items.map(function (v) {
		var tmp = document.createElement("b");
		var r = new RegExp("^" + v + "$");
		return r.test(String(v)) && tmp.nodeType === 1 ? v : 0;
	});
	var sum = mapped.reduce(function (a, b) {
		document.createElement("u");
		return a + b;
	}, 0);
	if (sum !== 36) bad++;
	var bound = (function (x) {
		var d = document.createElement("em");
		return d.tagName === "EM" ? x + 1 : 0;
	}).bind(null, round);
	if (bound.call(null) !== round + 1) bad++;
	root.removeChild(el);
}

/* Async/await and Promise microtasks creating fixed bodies across await boundaries. */
(async function () {
	var acc = 0;
	for (var i = 0; i < 40; i++) {
		var node = document.createElement("section");
		var rx = new RegExp("p" + i);
		var v = await Promise.resolve(i);
		if (node.tagName === "SECTION" && rx.test("p" + v)) acc++;
	}
	promiseCount = acc;
})();

setTimeout(function tick() {
	var n = document.createElement("article");
	var e = new Event("t");
	var rx = new RegExp("tick" + timerCount);
	for (var k = 0; k < 200; k++) document.createElement("div");
	if (n.tagName !== "ARTICLE" || e.type !== "t" || !rx.test("tick" + timerCount)) bad++;
	timerCount++;
	if (timerCount < 5) {
		setTimeout(tick, 0);
	} else {
		Promise.resolve().then(function () {
			if (bad === 0 && evCount === 30 && mutCount > 0 && promiseCount === 40 && timerCount === 5 && nestedInner === 1 && nestedAfter === 1)
				console.log("OK covered_lifetime");
			else
				console.log("FAIL covered_lifetime bad=" + bad + " ev=" + evCount + " mut=" + mutCount + " prom=" + promiseCount + " tm=" + timerCount + " ni=" + nestedInner + " na=" + nestedAfter);
		});
	}
}, 0);
</script></body>
HTML

run_moving covered_lifetime 64 VM_GC_VERIFY=1 VM_GC_BODIES=1

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
