#!/bin/sh
# Builds and runs tests/syscall-inner-host-test.c against src/kern/syscall.c
# using both gcc and clang with AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   sh tests/syscall-inner-host-test.sh
#
# Override the syscall source path via SYSCALL_C (used by the mutation script).
# Nothing is removed: each run creates a fresh directory under build/tmp.
# Second-to-last line: "checks: <N>"
# Last line: "syscall-inner-host-test.sh: PASS" or ": FAIL"
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/syscall-inner.XXXXXX") || exit 1
echo "work directory: $WORK"

SYSCALL_SRC=${SYSCALL_C:-$ROOT/src/kern/syscall.c}
TEST_SRC=$ROOT/tests/syscall-inner-host-test.c
MIN_CHECKS=200

fail()
{
	echo "checks: ${last_checks:-0}"
	echo "syscall-inner-host-test.sh: FAIL"
	exit 1
}

last_checks=0

# Verifies required sources exist.
for f in "$SYSCALL_SRC" "$TEST_SRC"; do
	if [ ! -f "$f" ]; then
		echo "missing source: $f"
		fail
	fi
done

build_and_run()
{
	cc=$1
	tag=$2
	san=$3
	dir="$WORK/$tag"
	mkdir -p "$dir" || return 1

	if [ "$cc" = "clang" ]; then
		res=$("$cc" -print-resource-dir 2>/dev/null) || return 1
		inc="$res/include"
	else
		inc=$("$cc" -print-file-name=include 2>/dev/null) || return 1
	fi

	if ! timeout 180 "$cc" -std=gnu11 -O1 -g -fPIE -Wall -Wextra \
	    -ffreestanding -nostdinc -isystem "$inc" \
	    -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
	    -DSYSCALL_INNER_TEST_SOURCE="\"$SYSCALL_SRC\"" \
	    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
	    -ffunction-sections -fdata-sections \
	    $san -c "$TEST_SRC" -o "$dir/test.o" >>"$dir/build.log" 2>&1; then
		echo "$tag: FAIL (compile, see $dir/build.log)"
		return 1
	fi

	if grep -q 'warning:' "$dir/build.log"; then
		echo "$tag: FAIL (warnings, see $dir/build.log)"
		return 1
	fi

	if ! timeout 180 "$cc" $san -Wl,--gc-sections \
	    "$dir/test.o" -o "$dir/test" >>"$dir/build.log" 2>&1; then
		echo "$tag: FAIL (link, see $dir/build.log)"
		return 1
	fi

	if ! timeout 120 "$dir/test" >"$dir/run.log" 2>&1 </dev/null; then
		echo "$tag: FAIL (run, see $dir/run.log)"
		grep -E '^FAIL|ERROR|runtime error' "$dir/run.log" | head -10
		return 1
	fi

	c=$(sed -n 's/^checks: //p' "$dir/run.log" | tail -1)
	if [ -z "$c" ] || [ "$c" -lt "$MIN_CHECKS" ]; then
		echo "$tag: FAIL (checks=${c:-0} < $MIN_CHECKS)"
		return 1
	fi

	if ! tail -1 "$dir/run.log" | grep -q ': PASS$'; then
		echo "$tag: FAIL (missing PASS line, see $dir/run.log)"
		return 1
	fi

	last_checks=$c
	echo "$tag: ok (checks=$c)"
	return 0
}

ran=0
failed=0

for cc in gcc clang; do
	command -v "$cc" >/dev/null 2>&1 || continue
	ran=$((ran + 1))
	if ! build_and_run "$cc" "$cc-asan" "-fsanitize=address,undefined -fno-sanitize-recover=undefined"; then
		failed=1
	fi
done

if [ "$ran" -eq 0 ] || [ "$failed" -ne 0 ] || [ "$last_checks" -lt "$MIN_CHECKS" ]; then
	fail
fi

echo "checks: $last_checks"
echo "syscall-inner-host-test.sh: PASS"
