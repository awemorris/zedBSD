#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs tests/boot-gpt-host-test.c: the loader's GPT reader
# (bootloader/common/gpt-read.c) beside the kernel's readers
# (src/drivers/disklabel/{pcat,gpt,mbr}.c), and builds the loader's reader for
# riscv64 to see that it needs no C library.
#
#     sh tests/boot-gpt-host-test.sh [OUTDIR]
#     GPT_READ_C=/path/to/gpt-read.c sh tests/boot-gpt-host-test.sh [OUTDIR]
#
# GPT_READ_C names another gpt-read.c to test instead.  The host build runs
# with gcc and with clang, both with the address and undefined behaviour
# sanitizers.  The riscv64 build is made with the gcc cross compiler and with
# the tree's clang and zcc (CLANG and ZCC name them; by default build/llvm and
# build/zcc).  The disks of sgdisk and sfdisk are read when those tools are
# there.  Without a tool of the riscv64 builds it runs the rest and exits 77.
# Nothing is removed.  The last line is "PASS" or "FAIL".

set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
RISCV=${RISCV:-riscv64-linux-gnu-}
CLANG=${CLANG:-$ROOT/build/llvm/bin/clang}
ZCC=${ZCC:-$ROOT/build/zcc/bin/cc}
READER=${GPT_READ_C:-$ROOT/bootloader/common/gpt-read.c}
SGDISK=${SGDISK:-/usr/sbin/sgdisk}
SFDISK=${SFDISK:-/usr/sbin/sfdisk}

for tool in gcc clang truncate "${RISCV}gcc" "${RISCV}ld" "${RISCV}nm" "${RISCV}size"; do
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
NAMES="$ROOT/bootloader/common/fat32-read.c $ROOT/bootloader/bios/fat-directory.c"
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT/include -I$ROOT"

for cc in gcc clang; do
	$cc $FLAGS "$ROOT/tests/boot-gpt-host-test.c" "$READER" $NAMES $KERNEL -o "$WORK/test-$cc" || fail "BUILD FAILED ($cc)"
done
for cc in gcc clang; do
	echo "== $cc =="
	mkdir -p "$WORK/run-$cc" || fail "cannot make $WORK/run-$cc"
	timeout 1800 "$WORK/test-$cc" "$WORK/run-$cc" "$sg" "$sf" || fail "test FAILED ($cc)"
done

# The reader links into one object that needs nothing else.
RVFLAGS="-march=rv64ima_zicsr_zifencei -mabi=lp64 -ffreestanding -Os -Wall -Wextra -Werror -I$ROOT"

# Builds the reader with one compiler: NAME COMPILER...
riscv_build() {
	name=$1
	shift
	echo "== riscv64 $name =="
	out="$WORK/riscv64-$name"
	mkdir -p "$out"
	"$@" $RVFLAGS -c "$READER" -o "$out/gpt-read.o" || fail "riscv64 build ($name)"
	undefined=$(${RISCV}nm -u "$out/gpt-read.o") || fail "nm ($name)"
	[ -z "$undefined" ] || fail "undefined symbols ($name): $undefined"
	${RISCV}size "$out/gpt-read.o" || fail "size ($name)"
}

riscv_build gcc ${RISCV}gcc
RVFLAGS="$RVFLAGS -mcmodel=medany -fno-pic"
missing=""
if [ -x "$CLANG" ]; then
	riscv_build clang "$CLANG" --target=riscv64-unknown-elf
else
	missing="$missing clang ($CLANG)"
fi
if [ -x "$ZCC" ]; then
	riscv_build zcc "$ZCC" --target=riscv64-unknown-zedbsd -nostdinc -isystem "$ROOT/include/libc"
else
	missing="$missing zcc ($ZCC)"
fi

if [ -n "$missing" ]; then
	echo "skip: riscv64 builds not made:$missing"
	exit 77
fi

echo PASS
