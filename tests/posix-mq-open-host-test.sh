#!/bin/sh
# Builds and runs tests/posix-mq-open-host-test.c, which takes in the kernel's
# POSIX message queues (src/kern/ipc/posix-mq.c, unchanged), under ASan and
# UBSan, with cc and clang.
#
#   sh tests/posix-mq-open-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run.  Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)

mkdir -p "$ROOT/build/tmp" || exit 1
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/posix-mq-open.XXXXXX")}
mkdir -p "$WORK" || exit 1
echo "work directory: $WORK"

flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -I$ROOT/include -I$ROOT/src
    -fsanitize=address,undefined -fno-sanitize-recover=all"

for cc in cc clang; do
	"$cc" $flags "$ROOT/src/kern/ipc/ipc-logic.c" "$ROOT/src/kern/ipc/posix-mq-logic.c" \
		"$ROOT/tests/posix-mq-open-host-test.c" -o "$WORK/test.$cc" ||
		{ echo "FAIL (build, $cc)"; exit 1; }
	timeout 60 "$WORK/test.$cc" || { echo "FAIL ($cc)"; exit 1; }
done
echo "PASS"
