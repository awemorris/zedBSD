#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
#
# Builds and runs the host test of the SMB client's keys, signatures and
# encryption against the tree's libcrypto under ASan and UBSan.
#
#   sh tests/smb-crypto-host-test.sh
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=$root/build/tmp/smb-crypto
mkdir -p "$out/include" "$out/obj"
TMPDIR=$out
export TMPDIR
cc=${HOST_CC:-cc}
ln -sfn "$root/include/libc/crypto" "$out/include/crypto"

# The source list of libcrypto, as its Makefile reads it.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}
crypto="$(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)"

objects=""
for file in $crypto; do
	o=$out/obj/crypto-$(basename "$file" .c).o
	timeout 300 "$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root/userland/base/libcrypto" -c "$root/$file" -o "$o"
	objects="$objects $o"
done

# shellcheck disable=SC2086
timeout 300 "$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$out/include" -I"$root" -I"$root/tests" -o "$out/smb-crypto-host-test" \
	"$root/tests/smb-crypto-host-test.c" \
	"$root/userland/base/libsmbclient/smb-crypto.c" \
	"$root/userland/base/libsmbclient/smb-wire.c" \
	$objects -lpthread

status=0
timeout 300 "$out/smb-crypto-host-test" "$root/tests/data/smb-vectors.txt" || status=$?
if [ $status -ne 0 ]; then
	echo "smb-crypto: FAIL"
	exit 1
fi
echo "smb-crypto: PASS"
