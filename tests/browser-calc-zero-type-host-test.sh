#!/bin/sh
# A calculation that adds a number to a length is no length, the number 0
# included: the declaration is dropped, or is unset when a custom property brings
# the 0.
# Last line: browser-calc-zero-type-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-calc-zero-type-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-calc-zero-type.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-calc-zero-type-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
:root { --zero: 0; --step: 8px }
#fallback { margin-left: 7px; margin-left: calc(8px + 0) }
#variable { margin-left: 7px; margin-left: calc(var(--step) * 2 + var(--zero)) }
</style>
<div id="fallback"></div><div id="variable"></div>
<script>
const check = (name, got, want) => console.log((got === want ? 'PASS ' : 'FAIL ') + name + ' ' + got);
const id = name => document.getElementById(name);
check('the declaration before one of a length and a 0', getComputedStyle(id('fallback')).marginLeft, '7px');
check('a 0 that a custom property brings', getComputedStyle(id('variable')).marginLeft, '0px');
for (const [property, value, want] of [
	['width', 'calc(8px + 0)', false], ['width', 'calc(0 + 8px)', false], ['width', 'calc(8px - 0)', false], ['width', 'calc(100% - 0)', false],
	['width', 'calc(1px + (2px + 0))', false], ['width', 'min(8px, 0)', false], ['width', 'max(1em + 0, 2px)', false], ['font-size', 'calc(1rem + 0)', false],
	['transform', 'translateX(calc(5px + 0))', false], ['padding', 'calc(1px + 0) 2px', false],
	['width', 'calc(8px + 0px)', true], ['width', 'calc(8px + 0 * 1px)', true], ['width', 'calc(0% + 8px)', true], ['width', 'calc(8px * (1 + 0))', true], ['width', '0', true],
	['line-height', 'calc(1 + 0)', true]])
	check(property + ': ' + value, CSS.supports(property, value), want);
console.log('done');
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
