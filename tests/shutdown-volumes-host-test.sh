#!/bin/sh
# Builds tests/shutdown-volumes-host-test.c with src/kern/shutdown.c under ASan
# and UBSan and runs its scenarios.  SHUTDOWN_C (default: src/kern/shutdown.c)
# names the source that is built.  Nothing is removed.  From the top of the
# tree.  Last line: PASS or FAIL.
#   sh tests/shutdown-volumes-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
work=${1:-${TMPDIR:-build/tmp}/shutdown-volumes}
source=${SHUTDOWN_C:-src/kern/shutdown.c}
mkdir -p "$work"
CC=${CC:-clang}

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iinclude -Iinclude/libc -Isrc \
    "$source" tests/shutdown-volumes-host-test.c -o "$work/test"; then
	echo "FAIL (build)"
	exit 1
fi

failed=0
for name in $("$work/test"); do
	if timeout 60 "$work/test" "$name" >"$work/$name.log" 2>&1; then
		tail -n 1 "$work/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 FAIL "$work/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "FAIL"
	exit 1
fi
echo "PASS"
