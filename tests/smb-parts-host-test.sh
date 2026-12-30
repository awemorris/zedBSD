#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
#
# Builds and runs the host test of the SMB client's wire, names and statuses
# under ASan and UBSan.  The parts need no library.
#
#   sh tests/smb-parts-host-test.sh
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=$root/build/tmp/smb-parts
mkdir -p "$out"
TMPDIR=$out
export TMPDIR
cc=${HOST_CC:-cc}

# smb-status.c is included by the test, which looks at its table.
timeout 300 "$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$root" -I"$root/tests" -o "$out/smb-parts-host-test" \
	"$root/tests/smb-parts-host-test.c" \
	"$root/userland/base/libsmbclient/smb-wire.c" \
	"$root/userland/base/libsmbclient/smb-name.c"

status=0
timeout 300 "$out/smb-parts-host-test" "$root/tests/data/smb-vectors.txt" || status=$?
if [ $status -ne 0 ]; then
	echo "smb-parts: FAIL"
	exit 1
fi
echo "smb-parts: PASS"
