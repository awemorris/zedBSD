#!/bin/sh
# Checks that a script whose declarations are refused declares none of its
# names: a let of a taken name, a var or a function against an earlier
# script's let, a function over a property that cannot be redefined, and the
# same from an indirect eval (GlobalDeclarationInstantiation and
# EvalDeclarationInstantiation check every name before they make any), in each
# mode of the JavaScript compiler.
# Last line: browser-global-declare-check-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-global-declare-check-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-global-declare-check-host-test
work=${1:-$root/build/tmp/browser-global-declare-check}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0
for jit in 0 1 2; do
	BROWSER_JIT=$jit timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-global-declare-check/check.html" > "$work/jit$jit.log" 2>&1
	grep -o 'TT .*' "$work/jit$jit.log" > "$work/jit$jit.got"
	if ! diff "$root/tests/browser-global-declare-check/check.want" "$work/jit$jit.got" > "$work/jit$jit.diff"; then
		echo "jit$jit:"
		head -n 12 "$work/jit$jit.diff"
		failed=1
	fi
done
if [ $failed -ne 0 ]; then
	echo "$name: FAIL ($work)"
	exit 1
fi
echo "$name: PASS"
