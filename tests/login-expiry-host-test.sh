#!/bin/sh
# Builds tests/login-expiry-host-test.c with the account checks of login and
# sshd, and runs it.
#
#   sh tests/login-expiry-host-test.sh [WORKDIR]
#
# TREE (default: the top of this tree) names the tree the sources under test
# are read from.  Nothing is removed: without a WORKDIR a new directory is made
# under build/tmp.  The last line is "login-expiry-host-test: PASS (...)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/login-expiry.XXXXXX")}
mkdir -p "$WORK"

"$CC" -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$TREE" -I"$TREE/userland/base/ssh" \
	"$ROOT/tests/login-expiry-host-test.c" "$TREE/userland/base/login/verify.c" \
	"$TREE/userland/base/ssh/sshd-login.c" -o "$WORK/login-expiry-host-test"
timeout 60 "$WORK/login-expiry-host-test"
