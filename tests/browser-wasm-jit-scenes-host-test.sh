#!/bin/sh
# Checks that WebAssembly's functions print the same as machine code as with
# the interpreter in scenes that meet the machine code where it is hardest:
# large frames, every load and store at the edges of the memory, growth of a
# shared memory from another instance and through JavaScript, operations on
# NaNs, recursion with JavaScript's exceptions across the frames, and random C
# programs that clang compiles (tests/browser-wasm-jit-scenes/).  Each scene
# runs with BROWSER_JIT_WASM=0 and then under four settings (every unit
# compiled at its first call; the same with instructions left to the step and
# entries refused; units compiled while their loops run; a small code memory
# that is flushed again and again), and each setting's output must be the
# interpreter's byte for byte.  An empty output fails, as does a NaN that an
# operation made and that is not the canonical one.  Without a clang that
# makes WebAssembly the random C programs say SKIP.
# Last line: browser-wasm-jit-scenes-host-test: PASS or FAIL.
#   sh tests/browser-wasm-jit-scenes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-wasm-jit-scenes}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
browser=$build/bin/browser
scenes=tests/browser-wasm-jit-scenes
name=browser-wasm-jit-scenes-host-test
mkdir -p "$out"
[ -x "$browser" ] || { echo "$name: FAIL (no $browser)"; exit 1; }
failed=0

# The settings of the machine code, by name.
settings() {
	case $1 in
	eager) echo "BROWSER_JIT_EAGER=1" ;;
	stress) echo "BROWSER_JIT_EAGER=1 BROWSER_JIT_STRESS_EXIT=7" ;;
	warm) echo "BROWSER_JIT_BASELINE=2 BROWSER_JIT_LOOP_WEIGHT=1" ;;
	flush) echo "BROWSER_JIT_EAGER=1 BROWSER_JIT_CODE_MAX=256K BROWSER_JIT_FLUSH_GAP_MS=1 BROWSER_JIT_WASM_SHARE=100" ;;
	esac
}
on="BROWSER_JIT=1 BROWSER_JIT_WASM=1 BROWSER_JIT_SEAL_BYTES=0"

# One script (work directory's $1.js) with the interpreter and then under each setting.
compare() {
	scene=$1
	env BROWSER_WASM=1 BROWSER_JIT=1 BROWSER_JIT_WASM=0 timeout 600 "$browser" --js "$out/$scene.js" \
	    >"$out/$scene.base" 2>&1
	status=$?
	if [ "$status" -ne 0 ] || [ ! -s "$out/$scene.base" ]; then
		echo "$scene: the interpreter's run fails ($status, see $out/$scene.base)"
		failed=1
		return
	fi
	verdict=ok
	if grep -q 'not canonical' "$out/$scene.base"; then
		echo "$scene: a NaN is not the canonical one (see $out/$scene.base)"
		verdict=FAIL
	fi
	for setting in eager stress warm flush; do
		# shellcheck disable=SC2046,SC2086
		env BROWSER_WASM=1 $on $(settings $setting) timeout 600 "$browser" --js "$out/$scene.js" \
		    >"$out/$scene.$setting" 2>&1
		status=$?
		if [ "$status" -ne 0 ]; then
			echo "$scene $setting: the run ended with $status (see $out/$scene.$setting)"
			verdict=FAIL
		elif ! cmp -s "$out/$scene.base" "$out/$scene.$setting"; then
			echo "$scene $setting: the output is not the interpreter's (first differences below)"
			diff "$out/$scene.base" "$out/$scene.$setting" | head -5
			verdict=FAIL
		fi
	done
	echo "$scene: $verdict ($(wc -l <"$out/$scene.base") lines)"
	[ "$verdict" = ok ] || failed=1
}

# The scenes written in JavaScript.
for scene in locals accesses nans recursion shared; do
	cat "$scenes/module.js" "$scenes/$scene.js" >"$out/$scene.js"
	compare "$scene"
done

# The random C programs, where clang and its linker make WebAssembly.
printf 'int f(void) { return 0; }\n' >"$out/probe.c"
if clang --target=wasm32 -nostdlib -Wl,--no-entry -o "$out/probe.wasm" "$out/probe.c" >"$out/probe.log" 2>&1; then
	for seed in 1 2 3 4 5 6; do
		scene=random-c-$seed
		/usr/bin/python3 -I "$scenes/random-c.py" "$seed" 8 "$out/$scene.c" ||
			{ echo "$name: FAIL (program $seed)"; exit 1; }
		clang --target=wasm32 -O2 -nostdlib -mnontrapping-fptoint -w -Wl,--no-entry \
		    -o "$out/$scene.wasm" "$out/$scene.c" ||
			{ echo "$name: FAIL (clang, program $seed)"; exit 1; }
		bytes=$(od -An -v -tu1 "$out/$scene.wasm" | tr -s ' \n' ',' | sed 's/^,//; s/,$//')
		{
			cat "$scenes/module.js"
			printf 'var bytes = new Uint8Array([%s]);\n' "$bytes"
			cat "$scenes/random-c.js"
		} >"$out/$scene.js"
		compare "$scene"
	done
else
	echo "random-c: SKIP (no clang for wasm32, see $out/probe.log)"
fi

[ "$failed" -eq 0 ] || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
