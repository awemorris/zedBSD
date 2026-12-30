#!/bin/sh
# Builds and runs tests/security-node-host-test.c against
# src/drivers/generic/security.c and the security node's mode choice cut out
# of src/kern/dev/devfs.c, under ASan and UBSan, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/security-node-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-${TMPDIR:-build/tmp}/security-node}
mkdir -p "$work"
# Cuts the node's name tests and devfs_cdev_inode, from the return type line to the closing brace.
OUT=$work/devfs.inc /usr/bin/python3 -I -c '
import os, re
s = open("src/kern/dev/devfs.c").read()
names = ["event_name", "hidraw_name", "bridge_name", "smartcard_name", "bluetooth_name",
         "serial_port_name", "camera_name", "gpu_name", "backlight_name", "security_name",
         "devfs_cdev_inode"]
parts = []
for name in names:
    m = re.search(r"^static DEVFS_HIGH int\n" + name + r"\(\n.*?^}\n", s, re.S | re.M)
    if m is None:
        raise SystemExit(name + " definition not found")
    parts.append(m.group(0))
open(os.environ["OUT"], "w").write("".join(parts))
' || { echo "FAIL (extract)"; exit 1; }
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iinclude -Isrc \
    -DSECURITY_SOURCE="\"$root/src/drivers/generic/security.c\"" \
    -DDEVFS_SOURCE="\"$(cd "$work" && pwd)/devfs.inc\"" \
    tests/security-node-host-test.c -o "$work/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$work/test"
