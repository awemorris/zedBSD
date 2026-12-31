#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
#
# Builds and runs the fuzz host test of the SMB client, with the tree's
# libcrypto and libntlm.  The client and libntlm run under ASan and UBSan;
# libcrypto, which has its own tests and wipes the client's memory after
# every run, is built without them, for speed.
#
#   sh tests/smb-fuzz-host-test.sh [SEED [SECONDS]]
#
# SEED and SECONDS are those of the random changes (1 and 40).
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=$root/build/tmp/smb-fuzz
mkdir -p "$out/include" "$out/obj" "$out/run"
TMPDIR=$out
export TMPDIR
PYTHONUTF8=1
PYTHONDONTWRITEBYTECODE=1
export PYTHONUTF8 PYTHONDONTWRITEBYTECODE
cc=${HOST_CC:-cc}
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

objects=""
for file in $crypto; do
	o=$out/obj/crypto-$(basename "$file" .c).o
	timeout 300 "$cc" -std=gnu11 -O2 -g -w -D_GNU_SOURCE \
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
	-I"$out/include" -I"$root" -o "$out/smb-fuzz-host-test" \
	"$root/tests/smb-fuzz-host-test.c" "$root/tests/smb-client-link.c" $objects -lpthread

status=0
timeout 110 "$out/smb-fuzz-host-test" "$root/tests/smb-server-fake.py" "$out/run" "$@" || status=$?
if [ $status -ne 0 ]; then
	echo "smb-fuzz: FAIL (status $status)"
	exit 1
fi
echo "smb-fuzz: PASS"
