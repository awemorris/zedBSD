#!/bin/sh
# Static check that a signal handler starts with the direction flag clear.
#
#   sh tests/x86-signal-enter-df-static-check.sh [ROOT]
#
# In hal_task_signal_enter of src/hal/i386/task.c and src/hal/x86_64/task.c:
#   - the saved frame (signal_frame[depth] = *frame) is stored before the
#     live frame is changed, so the signal return restores the interrupted
#     flags and with them the interrupted direction flag;
#   - the live frame's flags have DF cleared after that, with
#     `&= ~...DF/DIRECTION` and no other write to the flags;
#   - the DF constant is 0x400.
# Prints `PASS: ...` / `FAIL: ...` per check and exits 1 on any FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
fails=0

ok() { echo "PASS: $1"; }
ng() { echo "FAIL: $1"; fails=$((fails + 1)); }

# body FILE: the lines of hal_task_signal_enter (to the closing brace).
body() {
	awk '/^hal_task_signal_enter\(/ { f = 1 } f { print } f && /^}/ { exit }' "$1"
}

check() {
	name=$1; file=$2; flags=$3; clear=$4
	if [ ! -f "$file" ]; then
		ng "$name: $file is missing"
		return
	fi
	b=$(body "$file")
	if [ -z "$b" ]; then
		ng "$name: hal_task_signal_enter not found"
		return
	fi
	save=$(echo "$b" | grep -n 'signal_frame\[depth\] = \*frame;' | head -n 1 | cut -d: -f1)
	cl=$(echo "$b" | grep -nF "frame->$flags &= $clear;" | head -n 1 | cut -d: -f1)
	if [ -n "$cl" ]; then
		ok "$name: the handler frame flags are masked with $clear"
	else
		ng "$name: no frame->$flags &= $clear in hal_task_signal_enter"
	fi
	if [ -n "$save" ] && [ -n "$cl" ] && [ "$save" -lt "$cl" ]; then
		ok "$name: the frame is saved before the flags are changed"
	else
		ng "$name: the frame is not saved before the flags are changed"
	fi
	# The only write to any flags field (live or saved frame) in the function is the DF clear.
	n=$(echo "$b" | grep -Ec "(->|[.])$flags[[:space:]]*[|&^]?=")
	if [ "$n" -eq 1 ]; then ok "$name: one write to the flags in the function"; else ng "$name: $n writes to the flags in the function (want 1)"; fi
}

check "i386" "$ROOT/src/hal/i386/task.c" eflags '~(uint32_t)EFLAGS_DF'
check "x86_64" "$ROOT/src/hal/x86_64/task.c" rflags '~AMD64_RFLAGS_DIRECTION'

if grep -Eq '^#define[[:space:]]+EFLAGS_DF[[:space:]]+\(0x0*400\)' "$ROOT/src/hal/i386/defs.h"; then
	ok "i386: EFLAGS_DF is 0x400"
else
	ng "i386: EFLAGS_DF is not 0x400"
fi
if grep -Eq '^#define[[:space:]]+AMD64_RFLAGS_DIRECTION[[:space:]]+0x0*400ULL' "$ROOT/src/hal/x86_64/task.c"; then
	ok "x86_64: AMD64_RFLAGS_DIRECTION is 0x400"
else
	ng "x86_64: AMD64_RFLAGS_DIRECTION is not 0x400"
fi

if [ "$fails" -ne 0 ]; then
	echo "x86-signal-enter-df-static-check: $fails FAIL"
	exit 1
fi
echo "x86-signal-enter-df-static-check: all PASS"
