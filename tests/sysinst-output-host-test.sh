#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds and runs the host test of what sysinst writes about its work
# (tests/sysinst-output-host-test.c).
#
#   sh tests/sysinst-output-host-test.sh

tree=$(cd "$(dirname "$0")/.." && pwd)
out=$tree/build/tmp/sysinst-output-host-test
mkdir -p "$out"
export TMPDIR="$out"

cc -std=gnu89 -Wall -Wextra -Werror -Wdeclaration-after-statement -D_GNU_SOURCE -I"$tree" -I"$tree/userland/base/sysinst" \
	"$tree/tests/sysinst-output-host-test.c" -o "$out/test" || { echo "sysinst-output-host-test: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
