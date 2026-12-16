#!/bin/sh
# Builds and runs tests/devfs-block-ioctl-host-test.c against block_ioctl cut
# out of src/kern/dev/devfs.c, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/devfs-block-ioctl-host-test.sh [WORKDIR [DEVFS_C]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
work=${1:-${TMPDIR:-build/tmp}/devfs-block-ioctl}
src=${2:-src/kern/dev/devfs.c}
mkdir -p "$work"
# Cuts the definition of block_ioctl (from its return type line to the closing brace).
SRC=$src OUT=$work/block-ioctl.inc /usr/bin/python3 -I -c '
import os, re
s = open(os.environ["SRC"]).read()
m = re.search(r"^static DEVFS_HIGH int\nblock_ioctl\(\n.*?^}\n", s, re.S | re.M)
if m is None:
    raise SystemExit("block_ioctl definition not found")
open(os.environ["OUT"], "w").write(m.group(0))
' || { echo "FAIL (extract)"; exit 1; }
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iinclude -DBLOCK_IOCTL_SOURCE="\"$work/block-ioctl.inc\"" \
    tests/devfs-block-ioctl-host-test.c -o "$work/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$work/test"
