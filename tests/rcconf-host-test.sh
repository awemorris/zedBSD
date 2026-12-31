#!/bin/sh
# Host test of the reader and writer of /etc/rc.conf (userland/base/service/rcconf.c).
#
#   sh tests/rcconf-host-test.sh [WORKDIR]
#
# The last line is `rcconf-host-test: ok` or a failure line.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/rcconf-host}
mkdir -p "$work" || exit 2
timeout 300 cc -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all -I. \
	tests/rcconf-host-test.c userland/base/service/rcconf.c userland/base/service/service-config.c \
	-o "$work/test" >"$work/build.log" 2>&1 ||
	{ cat "$work/build.log"; echo "rcconf-host-test: FAIL (does not build)"; exit 1; }
timeout 60 "$work/test" "$work" userland/base/etc/rc.conf userland/base/etc/defaults/rc.conf
