#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs tests/boot-gpt-host-test.c: the GPT reader of the
# Moonphaser SoC v1 loader (lumiere-gpu's fw/mp1-bootloader/gpt-read.c) beside
# the kernel's readers (src/drivers/disklabel/{pcat,gpt,mbr}.c).
#
#     sh tests/boot-gpt-host-test.sh [OUTDIR]
#     GPT_READ_C=/path/to/gpt-read.c sh tests/boot-gpt-host-test.sh [OUTDIR]
#
# lumiere-gpu's source is taken from MP1_LUMIERE_DIR, or from the cache of the
# build (make PLATFORM=mp1 firmware).  GPT_READ_C names another gpt-read.c to
# test instead.  It builds with gcc and with clang, both with the address and
# undefined behaviour sanitizers.  The disks of sgdisk and sfdisk are read when
# those tools are there.  The status is 77 when a tool or the source is
# missing.  Nothing is removed.  The last line is "PASS" or "FAIL".

set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SGDISK=${SGDISK:-/usr/sbin/sgdisk}
SFDISK=${SFDISK:-/usr/sbin/sfdisk}

# lumiere-gpu's source: MP1_LUMIERE_DIR, or the cache of the commit
# firmware.mk names (make PLATFORM=mp1 firmware).
lumiere=${MP1_LUMIERE_DIR:-}
if [ -z "$lumiere" ]; then
	revision=$(sed -n 's/^override MP1_LUMIERE_REVISION := //p' "$ROOT/mk/platform-mp1/firmware.mk")
	lumiere=$ROOT/build/sources/firmware/lumiere-gpu/$revision
fi
if [ ! -d "$lumiere/fw/mp1-bootloader" ]; then
	echo "SKIP: no lumiere-gpu source in $lumiere; run \"make PLATFORM=mp1 firmware\" or set MP1_LUMIERE_DIR"
	exit 77
fi
lumiere=$(cd "$lumiere" && pwd)
READER=${GPT_READ_C:-$lumiere/fw/mp1-bootloader/gpt-read.c}

for tool in gcc clang truncate; do
	command -v "$tool" >/dev/null 2>&1 || { echo "skip: $tool is not on this host"; exit 77; }
done

mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/boot-gpt.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
echo "work directory: $WORK"
export TMPDIR="$WORK"

fail() {
	echo "$*"
	echo FAIL
	exit 1
}

# The disks of the partitioning tools: partition 1 is FAT32's type from block
# 2048, the two others are zedBSD's.
sg=-
if [ -x "$SGDISK" ]; then
	sg="$WORK/sgdisk.img"
	truncate -s 0 "$sg" && truncate -s 16M "$sg" || fail "cannot make $sg"
	timeout 60 "$SGDISK" -o -a 2048 -n 1:2048:+2M -t 1:0700 -c 1:mp1-boot -n 2:0:+2M -t 2:a503 \
		-n 3:0:+2M -t 3:a502 "$sg" >"$WORK/sgdisk.log" 2>&1 || fail "sgdisk"
else
	echo "skip: $SGDISK is not on this host; its disk is not read"
fi
sf=-
if [ -x "$SFDISK" ]; then
	sf="$WORK/sfdisk.img"
	truncate -s 0 "$sf" && truncate -s 16M "$sf" || fail "cannot make $sf"
	timeout 60 "$SFDISK" -q "$sf" >"$WORK/sfdisk.log" 2>&1 <<EOF || fail "sfdisk"
label: gpt
start=2048, size=4096, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="mp1-boot"
size=4096, type=516E7CB6-6ECF-11D6-8FF8-00022D09712B
size=4096, type=516E7CB5-6ECF-11D6-8FF8-00022D09712B
EOF
else
	echo "skip: $SFDISK is not on this host; its disk is not read"
fi

KERNEL="$ROOT/src/drivers/disklabel/pcat.c $ROOT/src/drivers/disklabel/gpt.c $ROOT/src/drivers/disklabel/mbr.c"
# The readers' result names.
NAMES="$lumiere/fw/mp1-bootloader/fat32-read.c $lumiere/fw/mp1-bootloader/fat-directory.c"
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT/include -I$lumiere/fw"

for cc in gcc clang; do
	$cc $FLAGS "$ROOT/tests/boot-gpt-host-test.c" "$READER" $NAMES $KERNEL -o "$WORK/test-$cc" || fail "BUILD FAILED ($cc)"
done
for cc in gcc clang; do
	echo "== $cc =="
	mkdir -p "$WORK/run-$cc" || fail "cannot make $WORK/run-$cc"
	timeout 1800 "$WORK/test-$cc" "$WORK/run-$cc" "$sg" "$sf" || fail "test FAILED ($cc)"
done

echo PASS
