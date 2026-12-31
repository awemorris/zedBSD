#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
#
# Builds the SMB client (under ASan and UBSan, with the tree's libcrypto and
# libntlm) and runs it against a Samba of our own (tests/smb-samba-server.sh)
# on a high port of 127.0.0.1, one configuration after another.  No root is
# used and the host's Samba is not touched.  Ends with 77 where there is no
# Samba.
#
#   sh tests/smb-samba-host-test.sh
#   sh tests/smb-samba-host-test.sh fake
#
# With "fake" the groups whose expectations the fake server (tests/smb-server-fake.py)
# shares with Samba (remove, rename, share) run against it instead, to see
# that the two behave alike; no Samba is needed.
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
mode=${1:-samba}
cc=${HOST_CC:-cc}
case $mode in
samba)
	out=$root/build/tmp/smb-samba
	run=$out/run
	;;
fake)
	out=$root/build/tmp/smb-samba-fake
	run=$out/run-$$
	;;
*)
	echo "usage: sh tests/smb-samba-host-test.sh [fake]" >&2
	exit 2
	;;
esac

if [ "$mode" = samba ] && { [ ! -x /usr/sbin/smbd ] || [ ! -x /usr/bin/pdbedit ]; }; then
	echo "smb-samba: SKIP (no smbd and pdbedit)"
	exit 77
fi
mkdir -p "$out/include" "$out/obj" "$out/conf" "$run"
TMPDIR=$out
PYTHONUTF8=1
PYTHONDONTWRITEBYTECODE=1
export TMPDIR PYTHONUTF8 PYTHONDONTWRITEBYTECODE
ln -sfn "$root/include/libc/crypto" "$out/include/crypto"
cd "$root"

# The source lists of libcrypto, libntlm and libsmbclient, as their users read them.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
crypto="$(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)"
ntlm="$(list userland/base/libntlm/sources.mk LIBNTLM_SOURCES)"
smbclient="$(list userland/base/libsmbclient/sources.mk LIBSMBCLIENT_SOURCES)"

objects=""
for file in $crypto; do
	o=$out/obj/crypto-$(basename "$file" .c).o
	timeout 300 "$cc" -std=gnu11 -O2 -g -w -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root/userland/base/libcrypto" -c "$root/$file" -o "$o"
	objects="$objects $o"
done
for file in $ntlm $smbclient; do
	o=$out/obj/$(basename "$file" .c).o
	timeout 300 "$cc" -std=c11 -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root" -c "$root/$file" -o "$o"
	objects="$objects $o"
done

# shellcheck disable=SC2086
timeout 300 "$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$out/include" -I"$root" -o "$out/smb-samba-host-test" \
	"$root/tests/smb-samba-host-test.c" "$root/tests/smb-client-link.c" $objects -lpthread

server=$root/tests/smb-samba-server.sh
version=fake
if [ "$mode" = samba ]; then
	version=$(/usr/sbin/smbd --version | awk '{print $2}' | sed 's/\(-Debian\).*/\1/')
fi
output=$out/output.log
: >"$output"

# Ends what runs, also when the run is interrupted.
child=""
fake=""
cleanup() {
	if [ -n "$child" ]; then
		kill "$child" 2>/dev/null || true
		child=""
	fi
	if [ -n "$fake" ]; then
		kill "$fake" 2>/dev/null || true
		fake=""
	fi
	[ "$mode" = samba ] || return 0
	sh "$server" stop "$run" || true
	: >"$run/private/password" 2>/dev/null || true
}
trap cleanup EXIT
trap 'echo "smb-samba: FAIL (interrupted)"; exit 1' INT TERM HUP

if [ "$mode" = samba ]; then
	sh "$server" account "$run"
fi

total=0
failed=0
skipped=""
port=0

# Starts Samba with the lines in $globals and $shares, and the small disk when $1 is given.
start() {
	small=${1:-}
	tries=0
	while :; do
		port=$(timeout 20 /usr/bin/python3 -I -c 'import random, socket
for _ in range(100):
    number = random.randint(20000, 60000)
    with socket.socket() as probe:
        try:
            probe.bind(("127.0.0.1", number))
        except OSError:
            continue
    print(number)
    break')
		status=0
		sh "$server" start "$run" "$port" "$globals" "$shares" $small || status=$?
		[ $status -eq 0 ] && return 0
		sh "$server" stop "$run"
		[ $status -eq 77 ] && return 77
		tries=$((tries + 1))
		[ $tries -ge 3 ] && return 1
	done
}

# Writes the two files of extra lines: GLOBAL SHARE, "\n" parting lines.
configure() {
	globals=$out/conf/global
	shares=$out/conf/share
	printf '%b\n' "$1" >"$globals"
	printf '%b\n' "$2" >"$shares"
}

# One group of checks against the running Samba.
group() {
	status=0
	timeout 200 "$out/smb-samba-host-test" "$port" "$run/private/password" "$run" "$@" >"$out/group.log" 2>&1 &
	child=$!
	wait "$child" || status=$?
	child=""
	cat "$out/group.log"
	cat "$out/group.log" >>"$output"
	counts=$(grep '^smb-samba-test: ' "$out/group.log" | tail -n 1)
	checks=$(printf '%s\n' "$counts" | awk '{print $2}')
	total=$((total + ${checks:-0}))
	if [ $status -ne 0 ] || [ -z "$counts" ]; then
		failed=1
		echo "smb-samba: group $1: FAIL (rc $status)" | tee -a "$output"
	fi
}

stop() {
	sh "$server" stop "$run"
}

# The fake server in place of Samba: the share "files" and the account that runs
# this, until its standard input, a fifo of this run, is closed.
if [ "$mode" = fake ]; then
	mkdir -p "$run/share" "$run/private"
	printf '%s' fake-password >"$run/private/password"
	mkfifo "$run/fake.in"
	timeout 280 /usr/bin/python3 "$root/tests/smb-server-fake.py" --share "files=$run/share" \
		--user "$(id -un):fake-password" --list-follows-links --log "$run/fake.log" \
		<"$run/fake.in" >"$run/fake.out" &
	fake=$!
	exec 9>"$run/fake.in"
	tries=0
	until grep -q '^port ' "$run/fake.out" 2>/dev/null; do
		tries=$((tries + 1))
		[ $tries -lt 100 ] || { echo "smb-samba-fake: FAIL (the server did not start)"; exit 1; }
		sleep 0.1
	done
	port=$(awk '/^port /{print $2; exit}' "$run/fake.out")
	group remove
	group rename
	group share
	exec 9>&-
	wait "$fake" || failed=1
	fake=""
	if grep -q '^violation ' "$run/fake.log"; then
		grep '^violation ' "$run/fake.log"
		failed=1
	fi
	if [ $failed -ne 0 ]; then
		echo "smb-samba-fake: FAIL ($total checks)"
		exit 1
	fi
	echo "smb-samba-fake: PASS ($total checks)"
	exit 0
fi

# The configuration of most rows.
configure "" ""
start
group login plain
group dialect client -
group read
group write
group remove
group rename
group atomic
group share
group oplock GMAC 0
group oplock encrypted 4
group cut "$server" "$globals" "$shares"
stop

# Signing other than GMAC, for a waiting open.
for signing in aes-128-cmac:CMAC hmac-sha256:HMAC; do
	configure "server smb3 signing algorithms = ${signing%:*}" ""
	start
	group oplock "${signing#*:}" 0
	stop
done

# The server's maximum dialect.
for dialect in SMB2_10:0210 SMB3_00:0300 SMB3_02:0302; do
	configure "server max protocol = ${dialect%:*}" ""
	start
	group dialect server "${dialect#*:}"
	if [ "${dialect%:*}" = SMB2_10 ]; then
		group noencrypt
	fi
	stop
done

# Every cipher with every way to sign.
for cipher in AES-128-GCM:2 AES-128-CCM:1 AES-256-GCM:4 AES-256-CCM:3; do
	for signing in aes-128-gmac:GMAC:2 aes-128-cmac:CMAC:1 hmac-sha256:HMAC:0; do
		rest=${signing#*:}
		configure "server smb3 encryption algorithms = ${cipher%:*}\nserver smb3 signing algorithms = ${signing%%:*}" ""
		start
		group cipher "${cipher%:*}" "${cipher#*:}" "${rest%:*}" "${rest#*:}"
		stop
	done
done

# Encryption that the server asks for.
configure "smb encrypt = required" ""
start
group required "global section"
stop
configure "" "smb encrypt = required"
start
group required share
stop

# Guests.
configure "map to guest = bad user" "guest ok = yes\n[private]\n\tpath = $run/share\n\tread only = no"
start
group login guest
stop

# A file the server hides.
configure "" "veto files = /veto*/"
start
group veto
stop

# Few credits.
for credits in 1 2 3; do
	configure "smb2 max credits = $credits" ""
	start
	group credits "$credits" dead
	stop
done
for credits in 4 8; do
	configure "smb2 max credits = $credits" ""
	start
	group credits "$credits" work
	stop
done

# A small disk, where one can be made.
configure "" ""
status=0
start 4m || status=$?
if [ $status -eq 77 ]; then
	skipped=", small disk not tested"
else
	[ $status -eq 0 ]
	group full
	stop
	configure "strict allocate = yes" ""
	start 4m
	group strict
	stop
fi

# The password is in no log.
if grep -q -r -F -f "$run/private/password" "$output" "$run/log"; then
	echo "smb-samba: FAIL (the password is in a log)"
	exit 1
fi

if [ $failed -ne 0 ]; then
	echo "smb-samba: FAIL ($version, $total checks$skipped)"
	exit 1
fi
echo "smb-samba: PASS ($version, $total checks$skipped)"
