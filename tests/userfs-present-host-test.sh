#!/bin/sh
# Builds and runs tests/userfs-present-host-test.c against src/kern/fs/userfs-present.c
# with every host compiler found (gcc, clang) in both -m64 and -m32 modes under
# AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   sh tests/userfs-present-host-test.sh
#
# USERFS_PRESENT_SOURCE names an alternate userfs-present.c (used by mutation checks).
# Nothing is removed: each run creates a new directory under build/tmp.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1

SOURCE=${USERFS_PRESENT_SOURCE:-src/kern/fs/userfs-present.c}
MIN_CHECKS=200000

mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/userfs-present.XXXXXX")
echo "work directory: $WORK"

if [ ! -f "$SOURCE" ] || [ ! -f src/kern/fs/userfs-present.h ] || [ ! -f tests/userfs-present-host-test.c ]; then
	echo "FAIL: missing userfs-present source, header or test file"
	echo "checks: 0"
	echo "userfs-present-host-test.sh: FAIL"
	exit 1
fi

printf '#include <stdint.h>\nint main(void) { return 0; }\n' >"$WORK/probe32.c"

ran=0
failed=0
min_seen=0

run_one() {
	cc=$1
	mode=$2
	tag="${cc}-${mode#-}"
	ran=$((ran + 1))

	if ! "$cc" "$mode" -std=c11 -pedantic -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Iinclude -Isrc -c "$SOURCE" -o "$WORK/userfs-present-$tag.o" \
	    >"$WORK/build-src-$tag.log" 2>&1; then
		echo "$tag: FAIL (source build, see $WORK/build-src-$tag.log)"
		failed=1
		return
	fi

	if ! "$cc" "$mode" -std=c11 -pedantic -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Iinclude -Isrc -c tests/userfs-present-host-test.c -o "$WORK/test-$tag.o" \
	    >"$WORK/build-test-$tag.log" 2>&1; then
		echo "$tag: FAIL (test build, see $WORK/build-test-$tag.log)"
		failed=1
		return
	fi

	if ! "$cc" "$mode" -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/test-$tag.o" "$WORK/userfs-present-$tag.o" -o "$WORK/test-$tag" \
	    >"$WORK/link-$tag.log" 2>&1; then
		echo "$tag: FAIL (link, see $WORK/link-$tag.log)"
		failed=1
		return
	fi

	if grep -q 'warning:' "$WORK/build-src-$tag.log" "$WORK/build-test-$tag.log"; then
		echo "$tag: FAIL (warning)"
		failed=1
		return
	fi

	if ! timeout 120 "$WORK/test-$tag" >"$WORK/run-$tag.log" 2>&1 </dev/null; then
		echo "$tag: FAIL (run, see $WORK/run-$tag.log)"
		grep -E '^FAIL|ERROR|runtime error' "$WORK/run-$tag.log" | head -5
		failed=1
		return
	fi

	checks=$(sed -n 's/^checks: //p' "$WORK/run-$tag.log" | tail -1)
	if [ -z "$checks" ] || [ "$checks" -lt "$MIN_CHECKS" ]; then
		echo "$tag: FAIL (checks=${checks:-0} < $MIN_CHECKS)"
		failed=1
		return
	fi

	if ! tail -1 "$WORK/run-$tag.log" | grep -q ': PASS$'; then
		echo "$tag: FAIL (missing PASS marker)"
		failed=1
		return
	fi

	if [ "$min_seen" -eq 0 ] || [ "$checks" -lt "$min_seen" ]; then
		min_seen=$checks
	fi

	echo "$tag: ok (checks: $checks)"
}

for cc in gcc clang; do
	command -v "$cc" >/dev/null 2>&1 || continue
	run_one "$cc" -m64
	if "$cc" -m32 -fsanitize=address,undefined "$WORK/probe32.c" -o "$WORK/probe32-$cc" \
	    >"$WORK/probe32-$cc.log" 2>&1 && "$WORK/probe32-$cc" >>"$WORK/probe32-$cc.log" 2>&1; then
		run_one "$cc" -m32
	else
		echo "NOTE: $cc -m32 with sanitizers is unavailable on this host; 64-bit only"
	fi
done

echo "checks: $min_seen"
if [ "$ran" -eq 0 ] || [ "$failed" -ne 0 ] || [ "$min_seen" -lt "$MIN_CHECKS" ]; then
	echo "userfs-present-host-test.sh: FAIL"
	exit 1
fi
echo "userfs-present-host-test.sh: PASS"
