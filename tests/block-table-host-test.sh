#!/bin/sh
# Builds and runs tests/block-table-host-test.c against src/kern/block/block-table.c
# and sysctl_fdt_sanitize extracted from src/kern/sysctl.c under ASan and UBSan.
# Last line: PASS or FAIL.
#   sh tests/block-table-host-test.sh [WORKDIR [SYSCTL_C]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
work=${1:-${TMPDIR:-build/tmp}/block-table-host-test}
sysctl_src=${2:-src/kern/sysctl.c}
mkdir -p "$work"

SRC=$sysctl_src OUT=$work/fdt-sanitize.inc /usr/bin/python3 -I -c '
import os, re
s = open(os.environ["SRC"]).read()
m0 = re.search(r"^#define SYSCTL_FDT_MAX\b.*$", s, re.M)
m1 = re.search(r"^/\* Decodes one big-endian.*?\nstatic uint32_t\nsysctl_fdt_be32\(\n.*?^}\n", s, re.S | re.M)
m2 = re.search(r"^/\*\n \* Validates a copied device tree blob.*?\nstatic int\nsysctl_fdt_sanitize\(\n.*?^}\n", s, re.S | re.M)
m3 = re.search(r"^/\* Locates the boot FDT physical address.*?\nstatic int\nsysctl_fdt_handoff\(\n.*?^}\n", s, re.S | re.M)
if m0 is None or m1 is None or m2 is None or m3 is None:
    raise SystemExit("sysctl_fdt definitions not found")
open(os.environ["OUT"], "w").write(m0.group(0) + "\n\n" + m1.group(0) + "\n" + m2.group(0) + "\n" + m3.group(0))
' || { echo "FAIL (extract)"; exit 1; }

${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -isystem include -DFDT_SANITIZE_SOURCE="\"$work/fdt-sanitize.inc\"" \
    tests/block-table-host-test.c -o "$work/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$work/test"
