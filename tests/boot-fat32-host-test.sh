#!/bin/sh
# Builds and runs tests/boot-fat32-host-test.c against
# bootloader/common/fat32-read.c and bootloader/bios/fat-directory.c, and
# builds the reader for riscv64 to see that it needs no C library.
#
#   sh tests/boot-fat32-host-test.sh [OUTDIR]
#
# The riscv64 build is made with the gcc cross compiler, and also with the
# tree's clang and zcc (CLANG and ZCC name them; by default build/llvm and
# build/zcc).  Without either of those two it runs the rest and exits 77.
# The FAT32 images are made with mtools (mformat, mmd, mcopy); without them,
# or without the riscv64 cross compiler, it says so and exits 77.  Nothing is
# removed: without an OUTDIR a new directory is made under build/tmp each
# run, and its path is printed; with one, its files are rewritten.  The host
# build runs with gcc and with clang, both with the address and undefined
# behaviour sanitizers.  The last line is "PASS" or "FAIL".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
RISCV=${RISCV:-riscv64-linux-gnu-}
CLANG=${CLANG:-$ROOT/build/llvm/bin/clang}
ZCC=${ZCC:-$ROOT/build/zcc/bin/cc}

for tool in mformat mmd mcopy gcc clang "${RISCV}gcc" "${RISCV}ld" "${RISCV}nm" "${RISCV}size"; do
    command -v "$tool" >/dev/null 2>&1 || { echo "skip: $tool is not on this host"; exit 77; }
done

mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/boot-fat32.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
echo "work directory: $WORK"
export TMPDIR="$WORK"
export MTOOLS_SKIP_CHECK=1

fail() {
    echo "$*"
    echo FAIL
    exit 1
}

SOURCES="$ROOT/bootloader/common/fat32-read.c $ROOT/bootloader/bios/fat-directory.c"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -D_DEFAULT_SOURCE -I$ROOT"

for cc in gcc clang; do
    $cc $FLAGS $SOURCES "$ROOT/tests/boot-fat32-host-test.c" -o "$WORK/test-$cc" || fail "BUILD FAILED ($cc)"
done

"$WORK/test-gcc" generate "$WORK" || fail "generating the files failed"

# Sizes: at least 65525 clusters each; the images are sparse.
for shape in "1 80000" "4 300000" "64 4300000"; do
    set -- $shape
    spc=$1
    total=$2
    img="$WORK/disk-$spc.img"
    at="$img@@1M"
    truncate -s 0 "$img" && truncate -s $(( (2048 + total) * 512 )) "$img" || fail "cannot make $img"
    timeout 120 mformat -i "$at" -F -c "$spc" -T "$total" -H 2048 -N 1234abcd -v ZBOOT :: || fail "mformat $spc"
    timeout 60 mmd -i "$at" ::dir ::dir/sub ::many ::full || fail "mmd $spc"
    very_long=$(printf 'L%.0s' $(seq 1 200))
    for name in one.bin sector.bin empty.bin lower.txt big.bin \
        A-Long-File-Name.For.The.Kernel-Image.bin "$very_long"; do
        timeout 60 mcopy -i "$at" "$WORK/content/$name" "::$name" || fail "mcopy $name"
    done
    timeout 60 mcopy -i "$at" "$WORK/content/cluster-$spc.bin" ::cluster.bin || fail "mcopy cluster"
    timeout 60 mcopy -i "$at" "$WORK/content/three-$spc.bin" ::three.bin || fail "mcopy three"
    timeout 60 mcopy -i "$at" "$WORK/content/deep.bin" ::dir/sub/deep.bin || fail "mcopy deep"
    timeout 120 mcopy -i "$at" "$WORK"/content/many/* ::many/ || fail "mcopy many"
    timeout 60 mcopy -i "$at" "$WORK"/content/full/* ::full/ || fail "mcopy full"
done

for cc in gcc clang; do
    echo "== $cc =="
    timeout 600 "$WORK/test-$cc" run "$WORK" || fail "test FAILED ($cc)"
done

# The reader and the name search link into one object that needs nothing else.
RVFLAGS="-march=rv64ima_zicsr_zifencei -mabi=lp64 -ffreestanding -Os -Wall -Wextra -Werror -I$ROOT"

# Builds the reader and the name search with one compiler: NAME COMPILER...
riscv_build() {
    name=$1
    shift
    echo "== riscv64 $name =="
    out="$WORK/riscv64-$name"
    mkdir -p "$out"
    "$@" $RVFLAGS -c "$ROOT/bootloader/common/fat32-read.c" -o "$out/fat32-read.o" || fail "riscv64 build ($name)"
    "$@" $RVFLAGS -c "$ROOT/bootloader/bios/fat-directory.c" -o "$out/fat-directory.o" || fail "riscv64 build ($name)"
    ${RISCV}ld -r "$out/fat32-read.o" "$out/fat-directory.o" -o "$out/fat32.o" || fail "riscv64 link ($name)"
    undefined=$(${RISCV}nm -u "$out/fat32.o") || fail "nm ($name)"
    [ -z "$undefined" ] || fail "undefined symbols ($name): $undefined"
    ${RISCV}size "$out/fat32-read.o" "$out/fat-directory.o" "$out/fat32.o" || fail "size ($name)"
}

riscv_build gcc ${RISCV}gcc

# The loaders are built without position independence and reach anywhere.
RVFLAGS="$RVFLAGS -mcmodel=medany -fno-pic"
missing=""
if [ -x "$CLANG" ]; then
    riscv_build clang "$CLANG" --target=riscv64-unknown-elf
else
    missing="$missing clang ($CLANG)"
fi
if [ -x "$ZCC" ]; then
    # zcc carries no headers of its own; the tree's are those of its sysroot.
    riscv_build zcc "$ZCC" --target=riscv64-unknown-zedbsd -nostdinc -isystem "$ROOT/include/libc"
else
    missing="$missing zcc ($ZCC)"
fi

if [ -n "$missing" ]; then
    echo "skip: riscv64 builds not made:$missing"
    exit 77
fi

echo PASS
