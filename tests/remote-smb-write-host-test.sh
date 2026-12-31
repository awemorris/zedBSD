#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
#
# Builds and runs tests/remote-smb-write-host-test.c: the writing of the SMB
# backend of Remote Files (userland/desktop/remotefiles/smb.c and smb-write.c)
# against the fake server (tests/smb-server-fake.py), and, where there is a
# Samba, against one of our own (tests/smb-samba-server.sh, with a second share
# on a small disk) on a high port of 127.0.0.1; once with the address and
# undefined behaviour sanitizers and once with the thread sanitizer.  No root is
# used and the host's Samba is not touched.  The times of the connection are
# shortened 20 times.
#
#   sh tests/remote-smb-write-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-smb-write of the tree when it is not given; its path
# has to be short for Samba.  The last line is "remote-smb-write: PASS" or
# "remote-smb-write: FAIL (number)", with "without Samba" after PASS where there
# is none.
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
outdir=${1:-$root/build/tmp/remote-smb-write}
mkdir -p "$outdir"
base=$(cd "$outdir" && pwd -P)
out=$(mktemp -d "$base/r.XXXXXX")
chmod 700 "$out"
TMPDIR=$out
export TMPDIR
PYTHONUTF8=1
PYTHONDONTWRITEBYTECODE=1
export PYTHONUTF8 PYTHONDONTWRITEBYTECODE
cc=${HOST_CC:-cc}
rf=$root/userland/desktop/remotefiles
mkdir -p "$out/include"
ln -sfn "$root/include/libc/crypto" "$out/include/crypto"

# The source lists of libcrypto, libntlm and libsmbclient, as their users read them.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
crypto="$(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)"
ntlm="$(list userland/base/libntlm/sources.mk LIBNTLM_SOURCES)"
smbclient="$(list userland/base/libsmbclient/sources.mk LIBSMBCLIENT_SOURCES)"

# build VARIANT SANITIZER-FLAGS
build() {
	variant=$1
	sanitize=$2
	objects=""
	mkdir -p "$out/$variant"
	for file in $crypto; do
		o=$out/$variant/crypto-$(basename "$file" .c).o
		# shellcheck disable=SC2086
		timeout 300 "$cc" -std=gnu11 -O2 -g -w -D_GNU_SOURCE $sanitize -I"$out/include" \
			-I"$root/userland/base/libcrypto" -c "$root/$file" -o "$o"
		objects="$objects $o"
	done
	for file in $ntlm $smbclient; do
		o=$out/$variant/$(basename "$file" .c).o
		# shellcheck disable=SC2086
		timeout 300 "$cc" -std=c11 -O1 -g -Wall -Wextra -Werror $sanitize -I"$out/include" -I"$root" \
			-c "$root/$file" -o "$o"
		objects="$objects $o"
	done
	for file in "$rf/link.c" "$rf/call.c" "$rf/smb-link.c" "$rf/smb-connect.c" "$rf/smb.c" "$rf/smb-read.c" "$rf/smb-write.c" "$rf/smb-browse.c" \
		"$root/tests/remote-smb-write-host-test.c" "$root/tests/remote-backend-check.c" "$root/tests/smb-client-link.c"; do
		o=$out/$variant/$(basename "$file" .c).o
		# shellcheck disable=SC2086
		timeout 300 "$cc" -std=c17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -pthread -DRF_TIME_DIV=20LL \
			$sanitize -I"$out/include" -I"$root" -c "$file" -o "$o"
		objects="$objects $o"
	done
	# shellcheck disable=SC2086
	timeout 300 "$cc" $sanitize -pthread -Wl,--wrap=rf_smb_ask_new $objects -o "$out/test-$variant"
}
build asan "-fsanitize=address,undefined -fno-sanitize-recover=all"
build tsan "-fsanitize=thread"

failed=0
for variant in asan tsan; do
	mkdir -p "$out/run-$variant/share"
	TSAN_OPTIONS=halt_on_error=1 timeout 250 "$out/test-$variant" fake "$root/tests/smb-server-fake.py" \
		"$out/run-$variant" "$out/run-$variant/share" "$root/tests/smb-samba-peer.py" > "$out/$variant.log" 2>&1 || failed=$((failed + 1))
	cat "$out/$variant.log"
done

# The same checks against a real server.
server=$root/tests/smb-samba-server.sh
samba=""
run=""
cleanup() {
	if [ -n "$run" ]; then
		sh "$server" stop "$run" || true
		: >"$run/private/password" 2>/dev/null || true
		run=""
	fi
}
trap cleanup EXIT
trap 'echo "remote-smb-write: FAIL (interrupted)"; exit 1' INT TERM HUP
if [ -x /usr/sbin/smbd ] && [ -x /usr/bin/pdbedit ]; then
	for variant in asan tsan; do
		run=$out/s-$variant
		mkdir -p "$run"
		sh "$server" account "$run"
		# The write bit of a file is shown as the read-only attribute.
		printf '\tstore dos attributes = no\n\tmap readonly = yes\n\tstrict allocate = yes\n' >"$run/global"
		printf '[ro]\n\tpath = %s/share\n\tread only = yes\n' "$run" >"$run/shares"
		port=""
		small=4m
		for attempt in 1 2 3 4; do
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
			sh "$server" start "$run" "$port" "$run/global" "$run/shares" $small || status=$?
			if [ "$status" -eq 0 ]; then
				break
			fi
			sh "$server" stop "$run" || true
			# 77: this host gives no disk of our own, so there is no small share.
			if [ "$status" -eq 77 ]; then
				small=""
			fi
			port=""
		done
		if [ -z "$port" ]; then
			echo "FAIL: Samba did not start"
			failed=$((failed + 1))
		else
			has_small=0
			if [ -n "$small" ]; then
				has_small=1
			fi
			TSAN_OPTIONS=halt_on_error=1 timeout 200 "$out/test-$variant" samba "$port" "$run/private/password" \
				"$run" "$run/share" "$root/tests/smb-samba-peer.py" "$has_small" > "$out/samba-$variant.log" 2>&1 || failed=$((failed + 1))
			cat "$out/samba-$variant.log"
		fi
		sh "$server" stop "$run" || true
		if grep -q -r -F -f "$run/private/password" "$out"/*.log "$run/log"; then
			echo "FAIL: the password of Samba is in a log"
			failed=$((failed + 1))
		fi
		: >"$run/private/password"
		run=""
	done
else
	samba=" (without Samba)"
fi

# No password of the fake server's accounts may show in any log.
if grep -r -l -e 'Xq7-amber-kettle' "$out"/*.log "$out"/run-*/log-*; then
	echo "FAIL: a secret is in a log"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "remote-smb-write: FAIL ($failed)"
	exit 1
fi
echo "remote-smb-write: PASS$samba"
