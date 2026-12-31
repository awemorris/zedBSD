#!/bin/sh
# Builds and runs tests/init-power-host-test.c, which takes in init's main.c
# (userland/base/init/main.c, unchanged), under ASan and UBSan, from the top
# of the tree.
#
#   sh tests/init-power-host-test.sh [BUILD_DIR]
#
# The test stops a pretend system, so it is built to objects first and nothing
# is run unless every call that could act on the host (a signal, a new
# program, a restart; in the test's own object also a file change or an ioctl)
# is absent from them.  It is never run as root.
#
# INIT_MAIN_C names another copy of main.c and TEST_C another copy of the test
# (the mutation check uses both).  GATE_ONLY=1 stops after the check of the
# objects and links nothing.  Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/init-power}

user=$(id -u)
if [ "$user" = 0 ] || [ -z "$user" ]; then
	echo "FAIL (not to be run as root)"
	exit 1
fi

mkdir -p "$out" || exit 1

# The calls no object of this test may refer to, and those the test's own may not either.
host_calls='kill|killpg|raise|sigqueue|tgkill|tkill|pthread_kill|pthread_sigqueue|pidfd_send_signal|abort|syscall|fork|vfork|_Fork|clone|popen|daemon|fexecve|exec[a-z]*|posix_spawn[a-z_]*|system|reboot'
test_calls="$host_calls|open|open64|openat|fopen|ioctl|unlink|unlinkat|rename|remove|rmdir|mkdir"

# gate OBJECT CALLS: succeeds only when the object refers to none of the calls.
gate() {
	listing=$(nm -u "$1") || return 1
	found=$(printf '%s\n' "$listing" | awk '{ print $NF }' | sed 's/@.*//' |
		grep -E "^(__)?($2)(64)?(_2)?\$")
	[ -z "$found" ] && return 0
	echo "refused: $1 refers to:" $found
	return 1
}

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror
    -fsanitize=address,undefined -fno-sanitize-recover=all
    -Itests/init-power-host-include -I. -Iinclude -Iuserland/base/init"

# The check is tried on an object that calls kill; that object is never linked.
printf '#include <signal.h>\nint probe(void);\nint probe(void) { return kill(1, 0); }\n' > "$out/probe.c" || exit 1
${CC:-cc} $flags -c "$out/probe.c" -o "$out/probe.o" || { echo "FAIL (build of the probe)"; exit 1; }
if gate "$out/probe.o" "$host_calls" > "$out/probe.log"; then
	echo "FAIL (the check of the objects does not work)"
	exit 1
fi

# The test's object.
main_flag=
if [ -n "${INIT_MAIN_C:-}" ]; then
	main_flag="-DINIT_MAIN_C=\"$INIT_MAIN_C\""
fi
${CC:-cc} $flags $main_flag -c "${TEST_C:-tests/init-power-host-test.c}" -o "$out/test.o" ||
	{ echo "FAIL (build)"; exit 1; }
gate "$out/test.o" "$test_calls" || { echo "FAIL (gate: nothing was run)"; exit 1; }

# The objects linked with it.
objects=$out/test.o
for source in userland/base/init/child-wake.c userland/base/service/service-config.c \
	userland/base/service/service-option.c userland/base/service/rcconf.c userland/base/service/zsv1-protocol.c \
	userland/base/service/zsv1-server.c; do
	object=$out/$(basename "$source" .c).o
	${CC:-cc} $flags -c "$source" -o "$object" || { echo "FAIL (build)"; exit 1; }
	gate "$object" "$host_calls" || { echo "FAIL (gate: nothing was run)"; exit 1; }
	objects="$objects $object"
done

if [ "${GATE_ONLY:-0}" = 1 ]; then
	echo "PASS (gate only; nothing was run)"
	exit 0
fi

${CC:-cc} $flags $objects -o "$out/test" || { echo "FAIL (link)"; exit 1; }
if ! timeout 60 "$out/test"; then
	echo "FAIL"
	exit 1
fi
