#!/bin/sh
# Builds and runs, under ASan and UBSan and from the top of the tree:
# tests/sessiond-power-host-test.c (sessiond's real power.c, power-rules.c and
# service.c and the real account.c, with init's socket, the signals and the
# group file mocked) and
# tests/sessiond-power-client-host-test.c (the deadline of the real
# zsv1-client.c against a server that never answers).
#
#   sh tests/sessiond-power-host-test.sh [BUILD_DIR]
#
# The first test stands in for a machine that is turned off, so the programs
# are built to objects first and nothing is run unless every call that could
# act on the host (a signal, a new program, a restart; in the tests' own
# objects also a file change or an ioctl) is absent from them.  It is never
# run as root.
#
# SESSIOND_POWER_C, SESSIOND_POWER_RULES_C, SESSIOND_SERVICE_C, ACCOUNT_C and
# ZSV1_CLIENT_C name other copies of those sources and TEST_C another copy of
# the first test (the mutation check uses them).  GATE_ONLY=1 stops after the check of the objects and links
# nothing.  Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/sessiond-power}

user=$(id -u)
if [ "$user" = 0 ] || [ -z "$user" ]; then
	echo "FAIL (not to be run as root)"
	exit 1
fi

mkdir -p "$out" || exit 1

# The calls no object of this test may refer to, and those the tests' own may not either.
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
    -I. -Iuserland/desktop/sessiond"

# The check is tried on an object that calls kill; that object is never linked.
printf '#include <signal.h>\nint probe(void);\nint probe(void) { return kill(1, 0); }\n' > "$out/probe.c" || exit 1
${CC:-cc} $flags -c "$out/probe.c" -o "$out/probe.o" || { echo "FAIL (build of the probe)"; exit 1; }
if gate "$out/probe.o" "$host_calls" > "$out/probe.log"; then
	echo "FAIL (the check of the objects does not work)"
	exit 1
fi

# The power test's object.
defines=
if [ -n "${SESSIOND_POWER_C:-}" ]; then
	defines="$defines -DSESSIOND_POWER_C=\"$SESSIOND_POWER_C\""
fi
if [ -n "${SESSIOND_POWER_RULES_C:-}" ]; then
	defines="$defines -DSESSIOND_POWER_RULES_C=\"$SESSIOND_POWER_RULES_C\""
fi
${CC:-cc} $flags $defines -c "${TEST_C:-tests/sessiond-power-host-test.c}" -o "$out/test.o" ||
	{ echo "FAIL (build)"; exit 1; }
gate "$out/test.o" "$test_calls" || { echo "FAIL (gate: nothing was run)"; exit 1; }

# The real account.c and service.c, what would act on the host renamed to mocks.
${CC:-cc} $flags -Dgetgrnam=test_getgrnam -c "${ACCOUNT_C:-userland/base/common/account.c}" -o "$out/account.o" ||
	{ echo "FAIL (build)"; exit 1; }
${CC:-cc} $flags -Dfork=service_fork -Dexecv=service_execv -Dwaitpid=service_waitpid -Dwrite=service_write \
	-Dsyslog=service_syslog -Dfopen=service_fopen -Dzsv1_client_call=service_call -include stdint.h \
	-c "${SESSIOND_SERVICE_C:-userland/desktop/sessiond/service.c}" -o "$out/service.o" ||
	{ echo "FAIL (build)"; exit 1; }
${CC:-cc} $flags -c userland/desktop/sessiond/service-rules.c -o "$out/service-rules.o" ||
	{ echo "FAIL (build)"; exit 1; }
for object in "$out/account.o" "$out/service.o" "$out/service-rules.o"; do
	gate "$object" "$host_calls" || { echo "FAIL (gate: nothing was run)"; exit 1; }
done

# The client test's object and the real client and protocol.
${CC:-cc} $flags -c tests/sessiond-power-client-host-test.c -o "$out/client-test.o" ||
	{ echo "FAIL (build)"; exit 1; }
gate "$out/client-test.o" "$test_calls" || { echo "FAIL (gate: nothing was run)"; exit 1; }
objects=$out/client-test.o
for source in "${ZSV1_CLIENT_C:-userland/base/service/zsv1-client.c}" userland/base/service/zsv1-protocol.c; do
	object=$out/$(basename "$source" .c).o
	${CC:-cc} $flags -c "$source" -o "$object" || { echo "FAIL (build)"; exit 1; }
	gate "$object" "$host_calls" || { echo "FAIL (gate: nothing was run)"; exit 1; }
	objects="$objects $object"
done

if [ "${GATE_ONLY:-0}" = 1 ]; then
	echo "PASS (gate only; nothing was run)"
	exit 0
fi

${CC:-cc} $flags "$out/test.o" "$out/account.o" "$out/service.o" "$out/service-rules.o" -lcrypt -o "$out/test" ||
	{ echo "FAIL (link)"; exit 1; }
${CC:-cc} $flags $objects -o "$out/client-test" || { echo "FAIL (link)"; exit 1; }
if ! timeout 60 "$out/test"; then
	echo "FAIL"
	exit 1
fi

# The socket goes into a directory of its own, new in every run.
socket_dir=$(mktemp -d "$out/socket.XXXXXX") || { echo "FAIL (no directory for the socket)"; exit 1; }
if ! timeout 10 "$out/client-test" "$socket_dir"; then
	echo "FAIL"
	exit 1
fi

echo "PASS"
