#!/bin/sh
# Builds and runs tests/init-resident-host-test.c, which takes in init's
# resident.c (userland/base/init/resident.c, unchanged), under ASan and UBSan.
#
#   sh tests/init-resident-host-test.sh [WORKDIR]
#
# Nothing of the host is locked: mlock is a mock.  Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/init-resident}
mkdir -p "$out" || exit 1

if ! ${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iuserland/base/init tests/init-resident-host-test.c -o "$out/test"; then
	echo "FAIL (build)"
	exit 1
fi

# The stack has to be the real one, whose place the test looks at.
ASAN_OPTIONS=detect_stack_use_after_return=0 timeout 60 "$out/test"
