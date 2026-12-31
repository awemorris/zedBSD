#!/bin/sh
# Checks that accountd's processes really run as users of their own: it builds
# the daemon and tests/accountd-separate-host-test.c for the host, and runs
# them as root of a new user namespace, where the users 78, 82, 83, 1000 and
# 1001 are real users the kernel keeps apart.  The programs and the daemon's
# directory live on a new file system in memory, /run is hidden so that the
# host's log gets nothing, and a password file of the test's own, with a name
# for the two people, covers /etc/passwd inside the namespace.
#
#   sh tests/accountd-separate-host-test.sh OUTDIR
#
# Nothing is removed.  The last line is "accountd-separate: PASS" or
# "accountd-separate: FAIL (number)"; where a user namespace cannot be made it
# is "accountd-separate: not run (no user namespace)" and the exit status 77.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
if [ $# -eq 2 ] && [ "$1" = inside ]; then
	OUT=$2
else
	if [ $# -ne 1 ]; then
		echo "usage: $0 OUTDIR" >&2
		exit 2
	fi
	ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
	mkdir -p "$1"
	OUT=$(cd "$1" && pwd -P)
	CC=${CC:-cc}

	# crypto-openssl.c and libonline include <crypto/*.h> and <ssl/*.h>; on the host they are OpenSSL's own.
	mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl"
	for header in core_names crypto err evp hmac kdf params rand x509; do
		printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
	done
	printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

	A="$ROOT/userland/desktop/accountd"
	KEILAND="$ROOT/userland/desktop/libkeiland"
	FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
	INCLUDES="-I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim -idirafter $ROOT/include/libc"
	OAUTH="$A/refresh.c $A/keep.c $A/https.c $ROOT/userland/desktop/libonline/tls.c $ROOT/userland/desktop/libonline/http.c $A/provider.c $A/provider-table.c $A/oauth.c $A/authorize.c $A/identity.c $A/loopback.c $A/signin.c $A/apple.c $ROOT/userland/desktop/mediastorage/json.c"
	# The peer of a socket is asked with SO_PEERCRED on the host, which needs _GNU_SOURCE.
	# shellcheck disable=SC2086
	"$CC" $FLAGS -D_GNU_SOURCE $INCLUDES -include "$ROOT/tests/accountd-peer-host.h" -c "$A/store.c" -o "$OUT/store.o" ||
		{ echo "accountd-separate: FAIL (build)"; exit 1; }
	# shellcheck disable=SC2086
	"$CC" $FLAGS $INCLUDES "$A/main.c" "$A/privsep.c" "$OUT/store.o" "$A/state.c" "$A/ops.c" "$A/worker.c" $OAUTH \
		"$A/records.c" "$A/vault.c" "$A/key.c" "$A/protocol.c" "$ROOT/userland/base/libpasskey/crypto-openssl.c" \
		-o "$OUT/accountd" -lssl -lcrypto -pthread ||
		{ echo "accountd-separate: FAIL (build)"; exit 1; }
	# pipe2, thread names and SO_PEERCRED need _GNU_SOURCE on the host.
	# shellcheck disable=SC2086
	"$CC" $FLAGS -D_GNU_SOURCE $INCLUDES -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix.o" ||
		{ echo "accountd-separate: FAIL (build)"; exit 1; }
	# shellcheck disable=SC2086
	"$CC" $FLAGS -D_GNU_SOURCE $INCLUDES -c "$KEILAND/online-account/connection.c" -o "$OUT/connection.o" ||
		{ echo "accountd-separate: FAIL (build)"; exit 1; }
	# shellcheck disable=SC2086
	"$CC" $FLAGS $INCLUDES -pthread "$ROOT/tests/accountd-separate-host-test.c" "$A/privsep.c" "$A/protocol.c" \
		"$KEILAND/online-account/online-account.c" "$KEILAND/online-account/answer.c" \
		"$KEILAND/online-account/secret.c" "$OUT/connection.o" "$OUT/platform-posix.o" \
		-o "$OUT/accountd-separate-host-test" ||
		{ echo "accountd-separate: FAIL (build)"; exit 1; }

	if ! unshare --user --map-root-user --map-auto --mount true 2> "$OUT/unshare.log"; then
		cat "$OUT/unshare.log"
		echo "accountd-separate: not run (no user namespace)"
		exit 77
	fi
	exec timeout 120 unshare --user --map-root-user --map-auto --mount sh "$ROOT/tests/accountd-separate-host-test.sh" inside "$OUT"
fi

# From here on: root of the namespace.
failed=0
daemon= ; holder= ; sleeper= ; netholder= ; parent= ; worker= ; other_listener=
# Nothing of the run stays behind, however it ends.
trap 'kill $holder $sleeper $netholder $parent $worker $other_listener $daemon 2> /dev/null' EXIT
fail() {
	echo "FAIL: $*"
	failed=$((failed + 1))
}

mount -t tmpfs tmpfs /run && mount -t tmpfs tmpfs /mnt ||
	{ echo "accountd-separate: not run (no user namespace)"; exit 77; }
mkdir /mnt/bin
cp "$OUT/accountd" "$OUT/accountd-separate-host-test" /mnt/bin/
chmod 0755 /mnt /mnt/bin /mnt/bin/*
HELPER=/mnt/bin/accountd-separate-host-test
export ASAN_OPTIONS=detect_leaks=0

# The people of the namespace, by name, without the daemon's users; only the namespace sees it.
printf 'root:x:0:0:root:/root:/bin/sh\nfirst:x:1000:1000::/:/bin/sh\nsecond:x:1001:1001::/:/bin/sh\n' > /mnt/passwd
chmod 0644 /mnt/passwd
mount --bind /mnt/passwd /etc/passwd || { echo "accountd-separate: not run (no user namespace)"; exit 77; }

# as_user UID COMMAND...: runs the command as that user and group, with no other group.
as_user() {
	who=$1
	shift
	setpriv --reuid "$who" --regid "$who" --clear-groups "$@"
}
ids_of() {
	awk -v kind="$2:" '$1 == kind { print $2, $3, $4, $5 }' "/proc/$1/status"
}
groups_of() {
	sed -n 's/^Groups:[[:space:]]*//p' "/proc/$1/status" | tr -d '[:space:]'
}
children_of() {
	ps -o pid= --ppid "$1" | tr -d ' '
}
# The descriptors above 2 of a process, one "number link" a line.
above_two() {
	for entry in "/proc/$1/fd/"*; do
		number=${entry##*/}
		if [ "$number" -gt 2 ]; then
			printf '%s %s\n' "$number" "$(readlink "$entry")"
		fi
	done
}
standard_numbers() {
	ls "/proc/$1/fd" | tr '\n' ' '
}
wait_for() {
	count=0
	while ! "$@" > /dev/null 2>&1; do
		count=$((count + 1))
		if [ "$count" -ge 100 ]; then
			return 1
		fi
		sleep 0.1
	done
}
# status_is PID UID: all four of the user and group numbers, and no other group.
separated() {
	[ "$(ids_of "$1" Uid)" = "$2 $2 $2 $2" ] || fail "$3: Uid is $(ids_of "$1" Uid), not $2"
	[ "$(ids_of "$1" Gid)" = "$2 $2 $2 $2" ] || fail "$3: Gid is $(ids_of "$1" Gid), not $2"
	[ -z "$(groups_of "$1")" ] || fail "$3: has other groups $(groups_of "$1")"
}

# The daemon.  The host's /etc/passwd has no _account: the fixed numbers are used.
/mnt/bin/accountd -d -s /mnt/sock -D /mnt/db > /mnt/daemon.log 2>&1 &
daemon=$!
wait_for as_user 1000 "$HELPER" connect /mnt/sock || fail "the daemon did not answer"
# setpriv itself runs in the background, so that $! is the program it becomes.
setpriv --reuid 1000 --regid 1000 --clear-groups "$HELPER" hold /mnt/sock &
holder=$!
sleep 0.5

store= ; net=
for child in $(children_of "$daemon"); do
	if above_two "$child" | grep -q ' /mnt/db/users$'; then
		store=$child
	else
		net=$child
	fi
done
[ -n "$store" ] && [ -n "$net" ] || fail "the store and the workers' parent were not found"
grep -q "no user _account in /etc/passwd: using 82" /mnt/daemon.log || fail "the fixed number 82 was not said"
grep -q "no user _accountnet in /etc/passwd: using 83" /mnt/daemon.log || fail "the fixed number 83 was not said"

[ "$(ids_of "$daemon" Uid)" = "0 0 0 0" ] || fail "the starting process is not root: $(ids_of "$daemon" Uid)"
[ "$(ids_of "$daemon" Gid)" = "0 0 0 0" ] || fail "the starting process's group is not 0"
separated "$store" 82 "the store"
separated "$net" 83 "the workers' parent"

[ "$(standard_numbers "$daemon")" = "0 1 2 3 " ] || fail "the starting process holds $(standard_numbers "$daemon")"
parent_life=$(above_two "$daemon" | awk '$1 == 3 { print $2 }')
case "$parent_life" in
pipe:*) ;;
*) fail "the starting process's fd 3 is not a pipe: $parent_life" ;;
esac
above_two "$net" > /mnt/net.fds
[ "$(grep -c . /mnt/net.fds)" = 5 ] && [ "$(grep -c ' socket:' /mnt/net.fds)" = 1 ] &&
	[ "$(grep -c ' pipe:' /mnt/net.fds)" = 4 ] || fail "the workers' parent holds: $(tr '\n' ' ' < /mnt/net.fds)"
above_two "$store" > /mnt/store.fds
# The listening socket, the channel and the client, and perhaps the log's socket; the users'
# directory; the write end of the store's life pipe and the read end of the starting process's pipe.
sockets=$(grep -c ' socket:' /mnt/store.fds)
[ "$sockets" -ge 3 ] && [ "$sockets" -le 4 ] && [ "$(grep -c ' /mnt/db/users$' /mnt/store.fds)" = 1 ] &&
	[ "$(grep -c ' pipe:' /mnt/store.fds)" = 2 ] &&
	[ "$(grep -c . /mnt/store.fds)" = $((sockets + 3)) ] || fail "the store holds: $(tr '\n' ' ' < /mnt/store.fds)"

[ -n "$parent_life" ] && grep -qF " $parent_life" /mnt/store.fds || fail "the store does not have the starting process's pipe"
[ -n "$parent_life" ] && grep -qF " $parent_life" /mnt/net.fds || fail "the workers' parent does not have the starting process's pipe"
life=$(grep ' pipe:' /mnt/store.fds | awk -v p="$parent_life" '$2 != p { print $2 }')
[ -n "$life" ] && grep -qF " $life" /mnt/net.fds || fail "the workers' parent does not have the store's pipe"

[ "$(stat -c '%a %u %g' /mnt/db/users)" = "700 82 82" ] || fail "users is $(stat -c '%a %u %g' /mnt/db/users)"
[ "$(stat -c '%a %u %g' /mnt/db/key)" = "600 0 0" ] || fail "key is $(stat -c '%a %u %g' /mnt/db/key)"
[ "$(stat -c '%a %u' /mnt/db)" = "711 0" ] || fail "the directory is $(stat -c '%a %u' /mnt/db)"

# A person reads no secret, traces neither process, and may connect.
as_user 1000 cat /mnt/db/key > /dev/null 2>&1 && fail "a person read the key"
as_user 1000 ls /mnt/db/users > /dev/null 2>&1 && fail "a person listed the users' files"
as_user 82 cat /mnt/db/key > /dev/null 2>&1 && fail "the store's user read the key file"
as_user 1000 "$HELPER" attach "$store" || fail "a person traces the store"
as_user 1000 "$HELPER" attach "$net" || fail "a person traces the workers' parent"
as_user 82 "$HELPER" attach "$net" || fail "the store's user traces the workers' parent"
as_user 83 "$HELPER" attach "$net" || fail "the network user traces the workers' parent"
as_user 1000 "$HELPER" connect /mnt/sock || fail "a person cannot connect"

# Each person has secrets of their own, and the services' users are not served.
as_user 1000 "$HELPER" save /mnt/sock || fail "a person cannot save a secret"
as_user 1000 "$HELPER" load /mnt/sock 0 || fail "a person cannot load the saved secret"
as_user 1001 "$HELPER" load /mnt/sock 1 || fail "another person sees the secret"
[ -f /mnt/db/users/1000 ] && [ ! -e /mnt/db/users/1001 ] || fail "the users' files are not as saved"
[ "$(stat -c '%a %u' /mnt/db/users/1000)" = "600 82" ] || fail "the user's file is $(stat -c '%a %u' /mnt/db/users/1000)"
as_user 78 "$HELPER" refused /mnt/sock || fail "the greeter's user is served"
as_user 82 "$HELPER" refused /mnt/sock || fail "the store's user is served"

# libkeiland checks the listening peer's user before sending any byte.
mkdir -m 1777 /mnt/open
as_user 1000 "$HELPER" client-allowed /mnt/sock || fail "libkeiland client could not use root-listened socket"
as_user 1000 "$HELPER" peer-self /mnt/open/self.sock || fail "libkeiland client did not enforce override peer rule"
setpriv --reuid 1001 --regid 1001 --clear-groups "$HELPER" listen-count /mnt/open/other.sock /mnt/open/other.out > /mnt/open/other.ready &
other_listener=$!
wait_for test -s /mnt/open/other.ready || fail "the second user's listener did not start"
as_user 1000 "$HELPER" client-refused /mnt/open/other.sock || fail "libkeiland client did not refuse another user's socket"
kill -TERM "$other_listener" 2> /dev/null
wait "$other_listener" 2> /dev/null
other_listener=
if [ -s /mnt/open/other.out ]; then
	read -r other_conns other_bytes < /mnt/open/other.out
	[ "${other_conns:-0}" -ge 2 ] || fail "the second user's listener saw only ${other_conns:-0} connections"
	[ "${other_bytes:-1}" -eq 0 ] || fail "the second user's listener received ${other_bytes} bytes"
else
	fail "the second user's listener did not write its counters"
fi

# That attaching is possible here at all.
setpriv --reuid 82 --regid 82 --clear-groups sleep 30 &
sleeper=$!
sleep 0.3
as_user 82 "$HELPER" attachable "$sleeper" || fail "ptrace does not attach to an ordinary process here"
kill "$sleeper"

# A worker: the parent of the workers as the daemon starts it, with one job.
"$HELPER" net > /mnt/net.pid &
netholder=$!
wait_for test -s /mnt/net.pid || fail "the helper did not start the workers' parent"
parent=$(cat /mnt/net.pid)
sleep 0.5
worker=$(children_of "$parent")
[ -n "$worker" ] || fail "no worker runs"
separated "$parent" 83 "the helper's workers' parent"
separated "$worker" 83 "the worker"
above_two "$worker" > /mnt/worker.fds
[ "$(grep -c . /mnt/worker.fds)" = 1 ] && [ "$(grep -c '^3 socket:' /mnt/worker.fds)" = 1 ] ||
	fail "the worker holds: $(tr '\n' ' ' < /mnt/worker.fds)"
for number in 0 1 2; do
	[ "$(readlink "/proc/$worker/fd/$number")" = /dev/null ] || fail "the worker's $number is not /dev/null"
done
as_user 1000 "$HELPER" attach "$worker" || fail "a person traces a worker"
as_user 83 "$HELPER" attach "$worker" || fail "the network user traces a worker"
kill "$netholder" "$parent" "$worker" 2> /dev/null

# The daemon told to end.
kill "$holder"
kill -TERM "$daemon"
wait "$daemon"
[ $? = 0 ] || fail "the daemon told to end did not end with 0"
kill -0 "$store" 2> /dev/null && fail "the store is left"
kill -0 "$net" 2> /dev/null && fail "the workers' parent is left"

# Without -d the two separated processes have /dev/null as their standard three.
/mnt/bin/accountd -s /mnt/sock2 -D /mnt/db > /mnt/daemon2.log 2>&1 &
daemon=$!
wait_for as_user 1000 "$HELPER" connect /mnt/sock2 || fail "the daemon without -d did not answer"
for child in $(children_of "$daemon"); do
	for number in 0 1 2; do
		[ "$(readlink "/proc/$child/fd/$number")" = /dev/null ] || fail "without -d a child's $number is not /dev/null"
	done
done
kill -TERM "$daemon"
wait "$daemon"

if [ "$failed" -ne 0 ]; then
	sed 's/^/daemon: /' /mnt/daemon.log
	echo "accountd-separate: FAIL ($failed)"
	exit 1
fi
echo "accountd-separate: PASS"
