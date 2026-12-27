#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds and runs the disk_snapshot host test with ASan and UBSan.
#   sh tests/disk-snapshot-host-test.sh [OUTDIR]
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
cc=${CC:-gcc}
out=${1:-$(mktemp -d "${TMPDIR:-/tmp}/disk-snapshot.XXXXXX")}
mkdir -p "$out"

awk '
/^unsigned$/ { held = $0; next }
held != "" && /^disk_snapshot\($/ { print held; printing = 1 }
{ held = "" }
printing { print }
printing && /^}/ { exit }
' "$root/src/kern/block/disk.c" > "$out/disk-snapshot.inc"

"$cc" -std=gnu99 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$out" \
	"$root/tests/disk-snapshot-host-test.c" \
	-o "$out/disk-snapshot-host-test"

"$out/disk-snapshot-host-test"
