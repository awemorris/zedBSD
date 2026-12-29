#!/bin/sh
# Builds and runs tests/terminal-page-home-host-test.c under AddressSanitizer
# and UndefinedBehaviorSanitizer to verify terminal's HOME/LOGNAME/USER handling.
#
#   sh tests/terminal-page-home-host-test.sh [OUTDIR]
#
# OUTDIR defaults to build/tmp/terminal-page-home.  The last line is
# "terminal-page-home: PASS" or "terminal-page-home: FAIL".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/terminal-page-home}
mkdir -p "$work"
CC=${CC:-cc}

"$CC" -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -O1 -g \
	-Wall -Wextra -Werror -Wno-format-truncation \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-Iuserland/desktop/terminal -I. -Iapps/keiland/include \
	tests/terminal-page-home-host-test.c \
	-o "$work/terminal-page-home-host-test" || {
	echo "terminal-page-home: FAIL (build)"
	exit 1
}

timeout 60 "$work/terminal-page-home-host-test"
