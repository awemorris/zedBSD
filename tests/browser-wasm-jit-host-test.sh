#!/bin/sh
# Checks that WebAssembly's functions give the same results as machine code as
# the interpreter gives: the specification's tests run once with
# BROWSER_JIT_WASM=0 and then with the machine code on under four settings
# (every unit compiled at its first call; the same with instructions left to the
# step and entries refused; units compiled while their loops run; a small code
# memory that is flushed again and again).  Each setting passes when the
# specification's tests pass, their results are the interpreter's byte for byte
# and at least 1000 more units were given machine code than in the
# interpreter's run.  The host tests of the raw units and of the instances run
# under each setting too.  WASM_SPEC names the directory of the specification's
# tests (core/js); without it the test says SKIP.
# Last line: browser-wasm-jit-host-test: PASS, FAIL or SKIP.
#   WASM_SPEC=DIR sh tests/browser-wasm-jit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-wasm-jit}
name=browser-wasm-jit-host-test
if [ -z "${WASM_SPEC:-}" ] || [ ! -d "${WASM_SPEC:-}" ]; then
	echo "$name: SKIP (set WASM_SPEC to the directory of the specification's JavaScript tests)"
	exit 0
fi
mkdir -p "$out"
failed=0

# The settings of the machine code, by name.
settings() {
	case $1 in
	eager) echo "BROWSER_JIT_EAGER=1" ;;
	stress) echo "BROWSER_JIT_EAGER=1 BROWSER_JIT_STRESS_EXIT=7" ;;
	warm) echo "BROWSER_JIT_BASELINE=2 BROWSER_JIT_LOOP_WEIGHT=1" ;;
	flush) echo "BROWSER_JIT_EAGER=1 BROWSER_JIT_CODE_MAX=256K BROWSER_JIT_FLUSH_GAP_MS=0 BROWSER_JIT_WASM_SHARE=100" ;;
	esac
}
on="BROWSER_JIT=1 BROWSER_JIT_WASM=1 BROWSER_JIT_SEAL_BYTES=0"

# The count of a kind ("units" or "enters") the spec runner wrote.
count() {
	awk -v kind="$2" '$1 == "units" { if (kind == "units") print $2; else print $4 }' "$1" | tail -1
}

# The interpreter's run, which the others are compared with.
env BROWSER_JIT_WASM=0 sh tests/browser-wasm-spec-host-test.sh "$out/base" >"$out/base.log" 2>&1
tail -1 "$out/base.log"
grep -q '^browser-wasm-spec-host-test: PASS$' "$out/base.log" || { echo "$name: FAIL (interpreter, see $out/base.log)"; exit 1; }
base_units=$(count "$out/base.log" units)
[ -n "$base_units" ] || { echo "$name: FAIL (no count in $out/base.log)"; exit 1; }
echo "interpreter: units $base_units enters $(count "$out/base.log" enters)"

# The spec under each setting.
for setting in eager stress warm flush; do
	# shellcheck disable=SC2046,SC2086
	env $on $(settings $setting) sh tests/browser-wasm-spec-host-test.sh "$out/$setting" >"$out/$setting.log" 2>&1
	units=$(count "$out/$setting.log" units)
	echo "$setting: units ${units:-none} enters $(count "$out/$setting.log" enters)"
	if ! grep -q '^browser-wasm-spec-host-test: PASS$' "$out/$setting.log"; then
		echo "$setting: the specification's tests fail (see $out/$setting.log)"
		failed=1
		continue
	fi
	if ! cmp -s "$out/base/results.txt" "$out/$setting/results.txt"; then
		echo "$setting: the results are not the interpreter's (see $out/$setting/results.txt)"
		failed=1
	fi
	if [ "${units:-0}" -lt $((base_units + 1000)) ]; then
		echo "$setting: too few units were given machine code"
		failed=1
	fi
done

# The raw units' and the instances' tests under each setting.
for setting in eager stress warm flush; do
	for test in raw instance; do
		# shellcheck disable=SC2046,SC2086
		env $on $(settings $setting) sh tests/browser-wasm-$test-host-test.sh "$out/$test-$setting" \
		    >"$out/$test-$setting.log" 2>&1
		if ! grep -q "^browser-wasm-$test-host-test: PASS\$" "$out/$test-$setting.log"; then
			echo "$test $setting: FAIL (see $out/$test-$setting.log)"
			failed=1
		else
			echo "$test $setting: PASS"
		fi
	done
done

[ "$failed" -eq 0 ] || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
