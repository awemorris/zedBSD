#!/bin/sh
# Builds and runs tests/browser-os-release-host-test.c on the Linux host: memory whose unmapping fails is unmapped later.
# Last line: browser-os-release-host-test: PASS or FAIL.
#   sh tests/browser-os-release-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
work=${1:-build/tmp/browser-os-release}
mkdir -p "$work" || exit 1
flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I. -Iuserland/desktop/libbrowser"
if ${CC:-cc} $flags -Dmunmap=test_munmap -c userland/desktop/libbrowser/base/os-system-posix.c -o "$work/os.o" &&
	${CC:-cc} $flags tests/browser-os-release-host-test.c "$work/os.o" -lpthread -o "$work/test" && "$work/test"
then echo "browser-os-release-host-test: PASS"; exit 0; fi
echo "browser-os-release-host-test: FAIL"
exit 1
