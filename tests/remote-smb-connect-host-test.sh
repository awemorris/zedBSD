#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
#
# Builds and runs tests/remote-smb-connect-host-test.c: the SMB connection and sign-in of Remote
# Files (userland/desktop/remotefiles/smb-link.c and smb-connect.c) against the fake server
# (tests/smb-server-fake.py), with the tree's libcrypto, libntlm and libsmbclient, once with the
# address and undefined behaviour sanitizers and once with the thread sanitizer.  The times of the
# connection are shortened 20 times.  Nothing outside the output directory is written.
#
#   sh tests/remote-smb-connect-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-smb-connect of the tree when it is not given.  The last line is
# "remote-smb-connect: PASS" or "remote-smb-connect: FAIL (number)".
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
outdir=${1:-$root/build/tmp/remote-smb-connect}
mkdir -p "$outdir"
base=$(cd "$outdir" && pwd -P)
out=$(mktemp -d "$base/run.XXXXXX")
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
		timeout 300 "$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE $sanitize -I"$out/include" \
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
	for file in "$rf/link.c" "$rf/call.c" "$rf/smb-link.c" "$rf/smb-connect.c" \
		"$root/tests/remote-smb-connect-host-test.c" "$root/tests/smb-client-link.c"; do
		o=$out/$variant/$(basename "$file" .c).o
		# shellcheck disable=SC2086
		timeout 300 "$cc" -std=c17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -pthread -DRF_TIME_DIV=20LL \
			$sanitize -I"$out/include" -I"$root" -c "$file" -o "$o"
		objects="$objects $o"
	done
	# shellcheck disable=SC2086
	timeout 300 "$cc" $sanitize -pthread $objects -o "$out/test-$variant"
}
build asan "-fsanitize=address,undefined -fno-sanitize-recover=all"
build tsan "-fsanitize=thread"

failed=0
for variant in asan tsan; do
	share=$out/share-$variant
	mkdir -p "$out/run-$variant" "$share/sub/dir" "$share/locked/inner" "$share/bound"
	echo text > "$share/file.txt"
	ln -s sub "$share/link"
	chmod 000 "$share/locked"
	TSAN_OPTIONS=halt_on_error=1 timeout 120 "$out/test-$variant" "$root/tests/smb-server-fake.py" \
		"$out/run-$variant" "$share" > "$out/$variant.log" 2>&1 || failed=$((failed + 1))
	chmod 700 "$share/locked"
	cat "$out/$variant.log"
done

# No password may show in any log: the test's and the servers'.
if grep -r -l -e 'Xq7-amber-kettle' -e 'Zz9-wrong-kettle' "$out"/*.log "$out"/run-*; then
	echo "FAIL: a secret is in a log"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "remote-smb-connect: FAIL ($failed)"
	exit 1
fi
echo "remote-smb-connect: PASS"
