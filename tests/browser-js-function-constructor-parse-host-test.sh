#!/bin/sh
# Checks separate parameter and body parsing for Function, GeneratorFunction,
# AsyncFunction, and AsyncGeneratorFunction on the Linux host.
# Last line: browser-js-function-constructor-parse-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-function-constructor-parse-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-js-function-constructor-parse-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-js-fn-parse.XXXXXX") || exit 1
	trap 'rm -rf "$work"' EXIT
fi
status=0

cat > "$work/parse.js" <<'JS'
var GF = (function* () {}).constructor;
var AF = (async function () {}).constructor;
var AGF = (async function* () {}).constructor;
var kinds = [
	['F', Function],
	['GF', GF],
	['AF', AF],
	['AGF', AGF]
];

var ran = 0;
globalThis.f = function () { ran++; };

var cases = [
	['inject-close', ['}); f(); (function(){'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['inject-comment', ['/*', '*/){'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['inject-param-close', ['a) { }; f(); (function(b', 'return 1'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['inject-param-plus', ['a) { } + (function(b', 'return 1'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['inject-body-trail', ['a', 'return a; }); f(); (function(){'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['inject-param-comment-body', ['a) { } /*', '*/'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['html-param-open', ['<!-- comment\na', 'return a'], ['OK', 'OK', 'OK', 'OK']],
	['html-param-close-bol', ['\n--> comment\na', 'return a'], ['OK', 'OK', 'OK', 'OK']],
	['html-param-close-inline', ['a -->\n', 'return a'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['html-param-close-first', ['-->', ''], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['html-param-close-after-comment', ['/* */ -->\na', 'return a'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['html-param-close-after-ml-comment', ['/*\n*/-->\na', 'return a'], ['OK', 'OK', 'OK', 'OK']],
	['html-body-open', ['a', '<!-- comment\nreturn a'], ['OK', 'OK', 'OK', 'OK']],
	['html-body-close-firstline', ['a', '--> comment\nreturn a'], ['OK', 'OK', 'OK', 'OK']],
	['html-body-close-bol', ['a', '\n--> comment\nreturn a'], ['OK', 'OK', 'OK', 'OK']],
	['html-param-open-mid', ['a <!-- b', 'return a'], ['OK', 'OK', 'OK', 'OK']],
	['strict-default', ['a = 1', '"use strict"; return a'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['strict-rest', ['...a', '"use strict"; return a'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['strict-destruct', ['{a}', '"use strict"; return a'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['strict-dup', ['a, a', '"use strict"; return a'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['strict-eval-param', ['eval', '"use strict"; return eval'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['sloppy-dup', ['a, a', 'return a'], ['OK', 'OK', 'OK', 'OK']],
	['super-prop-param', ['a = super.x', 'return a'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['super-call-param', ['a = super()', 'return a'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['super-prop-body', ['a', 'return super.x'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['super-call-body', ['a', 'return super()'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['newtarget-param', ['a = new.target', 'return a'], ['OK', 'OK', 'OK', 'OK']],
	['newtarget-body', ['a', 'return new.target'], ['OK', 'OK', 'OK', 'OK']],
	['yield-ident-param', ['yield', 'return 1'], ['OK', 'SyntaxError', 'OK', 'SyntaxError']],
	['yield-expr-param', ['a = yield 1', 'return a'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['yield-ident-body', ['a', 'var yield = 1; return yield'], ['OK', 'SyntaxError', 'OK', 'SyntaxError']],
	['yield-expr-body', ['a', 'yield 1'], ['SyntaxError', 'OK', 'SyntaxError', 'OK']],
	['await-ident-param', ['await', 'return 1'], ['OK', 'OK', 'SyntaxError', 'SyntaxError']],
	['await-expr-param', ['a = await 1', 'return a'], ['SyntaxError', 'SyntaxError', 'SyntaxError', 'SyntaxError']],
	['await-ident-body', ['a', 'var await = 1; return await'], ['OK', 'OK', 'SyntaxError', 'SyntaxError']],
	['await-expr-body', ['a', 'await 1'], ['SyntaxError', 'SyntaxError', 'OK', 'OK']]
];

var failures = 0;
for (var ci = 0; ci < cases.length; ci++) {
	var cname = cases[ci][0];
	var args = cases[ci][1];
	var wants = cases[ci][2];
	for (var ki = 0; ki < kinds.length; ki++) {
		var kname = kinds[ki][0];
		var C = kinds[ki][1];
		var before = ran;
		var got;
		try {
			C.apply(null, args);
			got = 'OK';
		} catch (e) {
			got = e.name;
		}
		if (ran !== before) {
			print('FAIL ' + cname + ' ' + kname + ': side effect executed');
			failures++;
		}
		if (got !== wants[ki]) {
			print('FAIL ' + cname + ' ' + kname + ': got ' + got + ', want ' + wants[ki]);
			failures++;
		}
	}
}
if (failures === 0)
	print('done');
JS

output=$(timeout 60 "$browser" --js "$work/parse.js" 2>&1)
if [ "$output" = done ]; then
	echo "PASS parse"
else
	printf '%s\n' "$output"
	echo "FAIL parse"
	status=1
fi

cat > "$work/csp.html" <<'HTML'
<!DOCTYPE html><meta http-equiv="Content-Security-Policy" content="script-src 'unsafe-inline'">
<script>
[function () {}, function* () {}, async function () {}, async function* () {}].forEach(function (f) {
	try {
		f.constructor('}); f(); (function(){');
		console.log('made ' + f.constructor.name);
	} catch (e) {
		console.log('refused ' + f.constructor.name + ' ' + e.name);
	}
});
</script>
HTML
output=$(timeout 60 "$browser" --run "$work/csp.html" 2>/dev/null | grep -E '^(made|refused) ')
if [ "$output" = "refused Function EvalError
refused GeneratorFunction EvalError
refused AsyncFunction EvalError
refused AsyncGeneratorFunction EvalError" ]; then
	echo "PASS csp"
else
	printf '%s\n' "$output"
	echo "FAIL csp"
	status=1
fi

# One string is reported once, with the source under the name anonymous.
cat > "$work/csp-once.html" <<'HTML'
<!DOCTYPE html><meta http-equiv="Content-Security-Policy" content="script-src 'unsafe-inline' 'report-sample'">
<script>
document.addEventListener('securitypolicyviolation', function (e) {
	console.log('report ' + e.blockedURI + ' ' + JSON.stringify(e.sample));
});
try { Function('a', 'return a'); } catch (e) { console.log('refused ' + e.name); }
</script>
HTML
output=$(timeout 60 "$browser" --run "$work/csp-once.html" 2>/dev/null | grep -E '^(report|refused) ')
if [ "$output" = 'refused EvalError
report eval "(function anonymous(a\n) {\nreturn a\n})"' ]; then
	echo "PASS csp-once"
else
	printf '%s\n' "$output"
	echo "FAIL csp-once"
	status=1
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
