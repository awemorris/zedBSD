#!/bin/sh
# Builds and runs tests/mutex-fairness-host-test.c against the real
# src/kern/lock.c and src/kern/waitq.c, plainly and with AddressSanitizer and
# UndefinedBehaviorSanitizer.
#
#   sh tests/mutex-fairness-host-test.sh [--unfair | --speed] [WORKDIR]
#
# --unfair runs only the threaded part on a mutex that is not marked fair,
# which is expected to FAIL.  --speed prints the speed measurement and judges
# nothing.  LOCK_C and WAITQ_C name other sources to test (the mutation check
# uses them).  Nothing is removed: without a WORKDIR a new directory is made
# under build/tmp.  The last line is "mutex-fairness-host-test.sh: PASS" or
# ": FAIL".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1

option=
case ${1:-} in
--unfair|--speed)
	option=$1
	shift
	;;
esac

mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/mutex-fairness.XXXXXX")}
mkdir -p "$WORK" || exit 1
echo "work directory: $WORK"

LOCK_SRC=${LOCK_C:-src/kern/lock.c}
WAITQ_SRC=${WAITQ_C:-src/kern/waitq.c}
CC=${CC:-cc}
INC=$("$CC" -print-file-name=include)

fail()
{
	echo "mutex-fairness-host-test.sh: FAIL"
	exit 1
}

# build TAG SANITIZE-FLAGS: the two kernel sources and both halves of the test.
build()
{
	dir=$WORK/$1
	mkdir -p "$dir" || return 1
	kernel="-std=gnu11 -O2 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem $INC -DKERN_UAPI_NATIVE -DKERN_USER_ABI_LP64 -DHAL_ARCH_X86_64 \
		-Iinclude -Iinclude/libc -Isrc -Isrc/kern $2"
	# shellcheck disable=SC2086
	"$CC" $kernel -c "$LOCK_SRC" -o "$dir/lock.o" &&
	"$CC" $kernel -c "$WAITQ_SRC" -o "$dir/waitq.o" &&
	"$CC" $kernel -c tests/mutex-fairness-host-test.c -o "$dir/kernel-side.o" &&
	"$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -DMF_HOST_SIDE -pthread $2 \
		-c tests/mutex-fairness-host-test.c -o "$dir/host-side.o" &&
	"$CC" -pthread $2 "$dir/lock.o" "$dir/waitq.o" "$dir/kernel-side.o" \
		"$dir/host-side.o" -o "$dir/test"
}

run_modes="plain sanitize"
if [ -n "$option" ]; then
	run_modes=plain
fi

failed=0
for mode in $run_modes; do
	extra=
	if [ "$mode" = sanitize ]; then
		extra='-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer'
	fi
	build "$mode" "$extra" || fail
	echo "== $mode"
	# shellcheck disable=SC2086
	ASAN_OPTIONS=detect_leaks=0 timeout 300 "$WORK/$mode/test" $option
	status=$?
	if [ "$status" -ne 0 ]; then
		echo "$mode: exit status $status"
		failed=1
	fi
done

[ "$failed" -eq 0 ] || fail
echo "mutex-fairness-host-test.sh: PASS"
