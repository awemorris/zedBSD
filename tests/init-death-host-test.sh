#!/bin/sh
# Builds and runs tests/init-death-host-test.c, which takes in the kernel's
# src/kern/init.c (unchanged), under ASan and UBSan.  Each scenario is one run
# of the program.  It is built with the thermal guard and without it.
#
#   sh tests/init-death-host-test.sh [WORKDIR]
#
# The test ends a pretend init and signals pretend processes, so each program
# is built to objects first and nothing is run unless every call that could act
# on the host (a signal, a new program, a restart) is absent from them.  It is
# never run as root.
#
# INIT_C names another copy of init.c (the mutation check uses it).  GATE_ONLY=1
# stops after the check of the objects and links nothing.  Nothing is removed:
# without a WORKDIR a new directory is made under build/tmp each run.  Last
# line: PASS or FAIL.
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/init-death.XXXXXX")}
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
    -isystem $resource/include -DKERN_UAPI_NATIVE -DKERN_KCRT_NATIVE
    -DKERN_KCRT_NO_STANDARD_NAMES -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64
    -fsanitize=address,undefined -fno-sanitize-recover=all
    -I$ROOT/include -I$ROOT/include/libc -I$ROOT/src"

# The check is tried on an object that calls kill; that object is never linked.
printf 'int kill(int, int);\nint probe(void);\nint probe(void) { return kill(1, 0); }\n' > "$WORK/probe.c" || exit 1
"$CC" $flags -c "$WORK/probe.c" -o "$WORK/probe.o" || { echo "FAIL (build of the probe)"; exit 1; }
if gate "$WORK/probe.o" > "$WORK/probe.log"; then
	echo "FAIL (the check of the objects does not work)"
	exit 1
fi

source_flag=
if [ -n "${INIT_C:-}" ]; then
	source_flag="-DINIT_C=\"$INIT_C\""
fi

"$CC" $flags -c "$ROOT/src/kern/kcrt.c" -o "$WORK/kcrt.o" || { echo "FAIL (build of kcrt)"; exit 1; }
gate "$WORK/kcrt.o" || { echo "FAIL (gate: nothing was run)"; exit 1; }

# build NAME THERMAL: makes the test object, checks it and links the program.
build() {
	"$CC" $flags $source_flag -DCONFIG_KERN_THERMAL=$2 \
		-c "$ROOT/tests/init-death-host-test.c" -o "$WORK/$1.o" ||
		{ echo "FAIL (build of $1)"; exit 1; }
	gate "$WORK/$1.o" || { echo "FAIL (gate: nothing was run)"; exit 1; }
	[ "${GATE_ONLY:-0}" = 1 ] && return 0
	"$CC" $flags "$WORK/$1.o" "$WORK/kcrt.o" -lpthread -o "$WORK/$1" || { echo "FAIL (link of $1)"; exit 1; }
}

build thermal 1
build bare 0

if [ "${GATE_ONLY:-0}" = 1 ]; then
	echo "PASS (gate only; nothing was run)"
	exit 0
fi

failed=0
for program in thermal bare; do
	names=$("$WORK/$program") || exit 1
	for name in $names; do
		if timeout 60 "$WORK/$program" "$name" >"$WORK/$program-$name.log" 2>&1; then
			tail -n 1 "$WORK/$program-$name.log"
		else
			echo "$program $name: FAIL ($(grep -m 1 FAIL "$WORK/$program-$name.log"))"
			failed=1
		fi
	done
done
if [ "$failed" -ne 0 ]; then
	echo "FAIL"
	exit 1
fi
echo "PASS"
