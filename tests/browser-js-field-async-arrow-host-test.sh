#!/bin/sh
# Checks await in the functions of a class field's initializer on the Linux host: an async arrow function awaits
# there (when the file is parsed whole and when its functions are parsed at their first call, in a script and in a
# module), while an await of the initializer itself, of an arrow function that is not async, and of a parameter's
# default stays a SyntaxError, as arguments does.
# Last line: browser-js-field-async-arrow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-field-async-arrow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-js-field-async-arrow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-js-field-async-arrow.XXXXXX") || exit 1
fi
status=0

judge() {
	if [ "$2" = "$3" ]; then
		echo "PASS $1"
	else
		printf '%s\n' "$2"
		echo "FAIL $1"
		status=1
	fi
}

cat > "$work/fields.js" <<'JS'
class A {
	block = async () => { return await 1; };
	expression = async () => await 2;
	nested = () => { const p = (async () => { try { return await this.late(3); } catch (e) { return e; } })(); return p; };
	late = async (value) => { for await (const v of [value]) return v; };
	method = { async m() { return await 4; } };
	static s = async () => await 5;
	#hidden = async () => await 6;
	read() { return this.#hidden(); }
}
const a = new A();
(async () => {
	print([await a.block(), await a.expression(), await a.nested(), await a.method.m(), await A.s(), await a.read()].join());
})();
function refused(source) {
	try {
		new Function(source);
		print('accepted: ' + source);
	} catch (e) {
		if (!(e instanceof SyntaxError))
			print(String(e) + ': ' + source);
	}
}
refused('async function f() { class A { x = await 1; } }');
refused('async function f() { class A { x = () => await 1; } }');
refused('async function f() { class A { x = (a = await 1) => a; } }');
refused('class A { x = async (a = await 1) => a; }');
refused('class A { x = async () => arguments; }');
refused('class A { static { await 1; } }');
JS
judge "script" "$(timeout 60 "$browser" --js "$work/fields.js" 2>&1)" "1,2,3,4,5,6"
judge "script, functions parsed late" "$(timeout 60 "$browser" --js --lazy-all "$work/fields.js" 2>&1)" "1,2,3,4,5,6"

cat > "$work/module.html" <<'HTML'
<!DOCTYPE html>
<script type="module">
class A { x = async () => await 7; }
console.log(await new A().x());
</script>
<script type="module">class A { x = await 8; } console.log('accepted: await in a field');</script>
<script type="module">class A { x = () => await 9; } console.log('accepted: await in an arrow function of a field');</script>
HTML
output=$(timeout 60 "$browser" --run "$work/module.html" 2>/dev/null)
judge "module" "$(printf '%s\n' "$output" | grep -c -e '^7$')" "1"
judge "module, a field's own await" "$(printf '%s\n' "$output" | grep -c -e SyntaxError)" "2"
judge "module, nothing wrong accepted" "$(printf '%s\n' "$output" | grep -c -e accepted)" "0"

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
