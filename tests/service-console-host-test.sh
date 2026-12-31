#!/bin/sh
# Host test of the service command's console: the keys that edit a line at a
# terminal, and the lines of a pipe.
#
#   sh tests/service-console-host-test.sh [WORKDIR]
#
# Builds the console with the line editor and drives it on a pseudo terminal
# (tests/service-console-host-test.py).  The last line is
# `service-console-host-test: ok` or a failure line.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/service-console-host}
mkdir -p "$work" || exit 2
b=userland/base/service
timeout 300 cc -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iuserland/base/libedit \
	tests/service-console-host-test.c $b/service-console.c $b/service-command.c $b/service-config.c \
	$b/service-option.c $b/rcconf.c $b/zsv1-protocol.c $b/zsv1-client.c userland/base/libedit/readline.c \
	-o "$work/console" >"$work/build.log" 2>&1 ||
	{ cat "$work/build.log"; echo "service-console-host-test: FAIL (does not build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 /usr/bin/python3 -I tests/service-console-host-test.py "$work/console"
