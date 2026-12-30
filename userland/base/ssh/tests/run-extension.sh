#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# The tests of the extensions of sftp-client.c (posix-rename, statvfs,
# fsync, limits), built for the host with the sanitizers: the byte tables
# of test-sftp-extension unit, each extension once against the host's
# sftp-server run directly and as the subsystem of a host sshd on
# 127.0.0.1 started for the test, and zedBSD's own sftp-server, which
# tells of none.  Nothing outside the output directory is read for keys or
# written, and the port of another server is never used.
#
# usage: sh run-extension.sh OUT
#
# The crypto library of sftp-server is the host's OpenSSL 3.  CC names the
# compiler (default cc).  Last line: run-extension: PASS or FAIL.

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
ssh_dir=$(cd "$script_dir/.." && pwd)
compiler=${CC:-cc}
if [ $# -ne 1 ]; then
	echo "usage: sh run-extension.sh OUT"
	exit 2
fi
mkdir -p "$1" || exit 1
out=$(cd "$1" && pwd -P)
work=$(mktemp -d "$out/run.XXXXXX") || exit 1
export TMPDIR="$work"
checks=0
failures=0

check() {
	checks=$((checks + 1))
	if [ "$2" != 0 ]; then
		failures=$((failures + 1))
		echo "FAIL: $1"
	fi
}

flags="-std=c89 -O1 -g -Wall -Wextra -Wpedantic -Werror -D_DEFAULT_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all"

mkdir -p "$work/include/crypto" "$work/bin" || exit 1
for header in crypto evp rand; do
	echo "#include <openssl/$header.h>" > "$work/include/crypto/$header.h"
done
modules=""
for file in "$ssh_dir"/ssh-*.c; do
	case "$file" in
	*-main.c|*/ssh-client-*.c) ;;
	*) modules="$modules $file" ;;
	esac
done

build() {
	name=$1
	shift
	if ! timeout 600 $compiler $flags -I"$ssh_dir" -I"$work/include" "$@" -lcrypto -o "$work/bin/$name" > "$work/$name.log" 2>&1; then
		head -30 "$work/$name.log"
		echo "run-extension: FAIL (building $name)"
		exit 1
	fi
}

build test-sftp-extension "$script_dir/test-sftp-extension.c" "$ssh_dir/sftp-client.c" $modules
build sftp-server "$ssh_dir/sftp-server-main.c" $modules

ASAN_OPTIONS=detect_leaks=1:exitcode=99
UBSAN_OPTIONS=halt_on_error=1:exitcode=99
export ASAN_OPTIONS UBSAN_OPTIONS
T="$work/bin/test-sftp-extension"

# run LABEL ARGS...: the test within 90 seconds, with its log kept and shown.
run() {
	label=$1
	shift
	log="$work/$checks.log"
	timeout 90 "$T" "$@" > "$log" 2>&1
	status=$?
	cat "$log"
	check "$label (status $status, $log)" $status
	if grep -q "Sanitizer\|runtime error" "$log"; then
		check "no sanitizer report for $label" 1
	fi
}

run "the byte tables" unit

host_server=""
for candidate in /usr/lib/openssh/sftp-server /usr/libexec/openssh/sftp-server /usr/libexec/sftp-server; do
	if [ -x "$candidate" ]; then
		host_server=$candidate
		break
	fi
done

if [ -n "$host_server" ]; then
	mkdir -p "$work/direct" || exit 1
	run "the host's sftp-server" live "$work/direct" "$host_server"
else
	check "the host has an sftp-server" 1
fi

mkdir -p "$work/own" || exit 1
run "zedBSD's sftp-server tells of none" none "$work/own" "$work/bin/sftp-server"

sshd_program=/usr/sbin/sshd
if [ -n "$host_server" ] && [ -x "$sshd_program" ] && [ -x /usr/bin/ssh-keygen ] && [ -x /usr/bin/ssh ]; then
	N="$work/net"
	mkdir -p "$N/files" || exit 1
	chmod 700 "$N"
	/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$N/hostkey"
	/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$N/userkey"
	cp "$N/userkey.pub" "$N/authorized"
	port=$(/usr/bin/python3 -I -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')
	cat > "$N/sshd_config" <<EOF2
Port $port
ListenAddress 127.0.0.1
HostKey $N/hostkey
AuthorizedKeysFile $N/authorized
PidFile none
UsePAM no
StrictModes no
PasswordAuthentication no
KbdInteractiveAuthentication no
Subsystem sftp $host_server
EOF2
	printf '[127.0.0.1]:%s %s\n' "$port" "$(cut -d' ' -f1,2 "$N/hostkey.pub")" > "$N/known_hosts"
	cat > "$N/config" <<EOF2
IdentityFile $N/userkey
IdentitiesOnly yes
UserKnownHostsFile $N/known_hosts
GlobalKnownHostsFile /dev/null
StrictHostKeyChecking yes
BatchMode yes
EOF2
	"$sshd_program" -D -f "$N/sshd_config" -E "$N/sshd.log" &
	sshd_pid=$!
	sleep 1
	run "the subsystem of a host sshd" live "$N/files" /usr/bin/ssh -F "$N/config" -p "$port" -s 127.0.0.1 sftp
	kill "$sshd_pid"
	wait "$sshd_pid" 2>/dev/null
else
	echo "through sshd: not run (no sshd on this host)"
fi

echo "checks: $checks, failures: $failures"
if [ "$failures" = 0 ]; then
	echo "run-extension: PASS"
	exit 0
fi
echo "run-extension: FAIL"
exit 1
