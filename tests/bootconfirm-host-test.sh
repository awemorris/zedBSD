#!/bin/sh
# Builds and runs tests/bootconfirm-host-test.c against
# userland/base/bootconfirm/confirm.c, copy.c and login.c, with the loader's choice and
# parsers (bootloader/common and bootloader/uefi).  A directory stands for the
# volume, and the calls that change it are counted, cut and failed.
#
#   sh tests/bootconfirm-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# It is never run as root.  Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
user=$(id -u)
if [ "$user" = 0 ] || [ -z "$user" ]; then
	echo "FAIL (not to be run as root)"
	exit 1
fi
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/bootconfirm.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT"
$CC $FLAGS "$ROOT/tests/bootconfirm-host-test.c" "$ROOT/bootloader/common/boot-choice.c" \
    "$ROOT/bootloader/common/boot-config-edit.c" "$ROOT/bootloader/uefi/zedbsd-config.c" \
    "$ROOT/bootloader/uefi/root-config.c" "$ROOT/userland/base/service/zsv1-client.c" \
    "$ROOT/userland/base/service/zsv1-protocol.c" -o "$WORK/test" || { echo "FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 600 "$WORK/test" "$WORK" || { echo "FAIL"; exit 1; }
echo PASS
