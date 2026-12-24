#!/bin/sh
# Builds and runs tests/signal-fatal-host-test.c, which takes in the kernel's
# src/kern/proc/signal.c (unchanged).
#
#   sh tests/signal-fatal-host-test.sh [WORKDIR]
#
# The test judges pretend signals, so it is built to an object first and
# nothing is run unless every call that could act on the host (a signal, a new
# program, a restart) is absent from it.  It is never run as root.
#
# SIGNAL_FATAL_TEST_SOURCE names another copy of signal.c (the mutation check
# uses it).  GATE_ONLY=1 stops after the check of the object and links
# nothing.  Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run.  Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}

user=$(id -u)
if [ "$user" = 0 ] || [ -z "$user" ]; then
	echo "FAIL (not to be run as root)"
	exit 1
fi

mkdir -p "$ROOT/build/tmp" || exit 1
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/signal-fatal.XXXXXX")}
mkdir -p "$WORK" || exit 1
echo "work directory: $WORK"

# The calls no object of this test may refer to.
host_calls='kill|killpg|raise|sigqueue|tgkill|tkill|pthread_kill|pthread_sigqueue|pidfd_send_signal|abort|syscall|fork|vfork|_Fork|clone|popen|daemon|fexecve|exec[a-z]*|posix_spawn[a-z_]*|system|reboot'

# gate OBJECT: succeeds only when the object refers to none of the calls.
gate() {
	listing=$(nm -u "$1") || return 1
	found=$(printf '%s\n' "$listing" | awk '{ print $NF }' | sed 's/@.*//' |
		grep -E "^(__)?($host_calls)(64)?(_2)?\$")
	[ -z "$found" ] && return 0
	echo "refused: $1 refers to:" $found
	return 1
}

resource=$("$CC" -print-resource-dir) || exit 1
flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc
    -isystem $resource/include -DKERN_UAPI_NATIVE -DKERN_TEST_CHECKPOINTS
    -DHAL_ARCH_X86_64 -I$ROOT/include -I$ROOT/include/libc -I$ROOT/src
    -I$ROOT/src/kern/proc"

# The check is tried on an object that calls kill; that object is never linked.
printf 'int kill(int, int);\nint probe(void);\nint probe(void) { return kill(1, 0); }\n' > "$WORK/probe.c" || exit 1
"$CC" $flags -c "$WORK/probe.c" -o "$WORK/probe.o" || { echo "FAIL (build of the probe)"; exit 1; }
if gate "$WORK/probe.o" > "$WORK/probe.log"; then
	echo "FAIL (the check of the objects does not work)"
	exit 1
fi

# The test's object.
source_flag=
if [ -n "${SIGNAL_FATAL_TEST_SOURCE:-}" ]; then
	source_flag="-DSIGNAL_FATAL_TEST_SOURCE=\"$SIGNAL_FATAL_TEST_SOURCE\""
fi
"$CC" $flags $source_flag -c "$ROOT/tests/signal-fatal-host-test.c" -o "$WORK/test.o" ||
	{ echo "FAIL (build)"; exit 1; }
gate "$WORK/test.o" || { echo "FAIL (gate: nothing was run)"; exit 1; }

if [ "${GATE_ONLY:-0}" = 1 ]; then
	echo "PASS (gate only; nothing was run)"
	exit 0
fi

"$CC" $flags "$WORK/test.o" -o "$WORK/test" || { echo "FAIL (link)"; exit 1; }
if ! timeout 60 "$WORK/test"; then
	echo "FAIL"
	exit 1
fi
echo "PASS"
