#!/bin/sh
# Builds and runs tests/lsirq-host-test.c against lsirq/group.c and lstable.c.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/lsirq-host-test.XXXXXX")}
mkdir -p "$WORK"

${CC:-cc} -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -O1 -g \
	-I"$ROOT" -isystem "$ROOT/include" -I"$ROOT/tests/ls-commands" \
	"$ROOT/tests/lsirq-host-test.c" \
	"$ROOT/userland/base/lsirq/group.c" \
	"$ROOT/userland/base/common/lstable.c" \
	-o "$WORK/lsirq-host-test"

timeout 60 "$WORK/lsirq-host-test" "$WORK"
