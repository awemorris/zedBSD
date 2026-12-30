#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Host test of the decimal numbers of bc.  Every case is a value worked out
# by hand from POSIX; where the host has a bc, a set of random calculations is
# compared with its answers too.
#
#   sh tests/bc-decimal-host-test.sh

set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build/tmp || exit 1
tmp=$(mktemp -d "${TMPDIR:-build/tmp}/bc-decimal.XXXXXX") || exit 1
tmp=$(cd "$tmp" && pwd)

cc -std=c99 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I. \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    tests/bc-decimal-host-test.c userland/base/bc/decimal.c userland/base/bc/number.c \
    -o "$tmp/bc-decimal" || exit 1

"$tmp/bc-decimal" || exit 1

# The host's bc is used only to compare answers.
if command -v bc >/dev/null 2>&1; then
	/usr/bin/python3 -I tests/bc-decimal-host-test.py "$tmp/bc-decimal" || exit 1
else
	echo "bc-decimal: no bc on this host, the comparison is skipped"
fi
