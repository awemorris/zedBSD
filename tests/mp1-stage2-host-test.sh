#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Tests stage 2 of the Moonphaser SoC v1 boot loader on the host
# (tests/mp1-stage2-host-test.c and tests/mp1-place.c), and links it for the
# SoC with clang and zcc.
#
#     sh tests/mp1-stage2-host-test.sh WORKDIR
#
# WORKDIR is made if it is missing and nothing is removed from it.  The last
# line is PASS or FAIL; the status is 77 when a tool is missing.  It needs
# build/llvm, build/zcc ("make toolchain-zcc"), gcc, clang, dtc, mtools and
# /usr/bin/python3.

set -u

if [ $# -ne 1 ]; then
	echo "usage: $0 WORKDIR" >&2
	exit 2
fi

root=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1" || exit 2
work=$(cd "$1" && pwd)
llvm="$root/build/llvm/bin"
zcc="$root/build/zcc/bin"
export TMPDIR="$work"

for tool in gcc clang dtc mformat mmd mcopy truncate /usr/bin/python3 "$llvm/clang" "$llvm/ld.lld" "$zcc/cc" "$zcc/ld"; do
	if ! command -v "$tool" >/dev/null 2>&1; then
		echo "SKIP: no $tool"
		exit 77
	fi
done

failed=0

fail() {
	echo "FAIL: $*"
	failed=1
}

# The sources of the loader's part that runs on a host, and the include paths.
core="$root/bootloader/mp1/boot-plan.c $root/bootloader/mp1/fdt-fill.c $root/bootloader/common/fat32-read.c \
$root/bootloader/common/gpt-read.c \
$root/bootloader/bios/fat-directory.c $root/bootloader/common/fdt-walk.c $root/bootloader/uefi/zedbsd-config.c \
$root/bootloader/uefi/elf64.c"
includes="-I $root -I $root/bootloader/mp1"
warnings="-std=gnu11 -g -Wall -Wextra -Werror"
sanitizers="-fsanitize=address,undefined -fno-sanitize-recover=all"

# Makes the files the card carries, the trees expected after loading and the
# partition tables.  The expected trees are compiled by dtc from the same
# source with the values written by hand.
mkdir -p "$work/files" || exit 2
/usr/bin/python3 -I - "$work" <<'PYTHON' || exit 2
import os
import random
import struct
import subprocess
import sys
import zlib

work = sys.argv[1]
files = os.path.join(work, "files")


def put(name, data):
    with open(os.path.join(files, name), "wb") as stream:
        stream.write(data)


generator = random.Random(488)
put("sbi.bin", generator.randbytes(30001))
ramdisk = generator.randbytes(100003)
put("ramdisk.img", ramdisk)

# A kernel with three segments and bss, the second not page aligned, and more
# bytes after them as symbols.
BASE = 0xffffffff80000000
image = bytearray(generator.randbytes(0xb001 + 5000))
segments = [(0x1000, 0x80200000, 0x5003, 0x5003, 5),
            (0x7000, 0x80210010, 0x2345, 0x2345, 4),
            (0xa000, 0x80220000, 0x1001, 0x9000, 6)]
header = struct.pack("<4sBBBB8xHHIQQQIHHHHHH", b"\x7fELF", 2, 1, 1, 0, 2, 243, 1,
                     BASE, 64, 0, 0, 64, 56, len(segments), 0, 0, 0)
table = b""
for offset, paddr, filesz, memsz, flags in segments:
    table += struct.pack("<IIQQQQQQ", 1, flags, offset, BASE + paddr - 0x80200000, paddr,
                         filesz, memsz, 0x1000)
image[:len(header + table)] = header + table
put("vmunix", bytes(image))

put("zedbsd.cfg", b"kernel=boot/zed/vmunix\nrootpart=PARTLABEL=zedBSD-root\ncpus=1\n")

# The command line the loader must write, worked out from the configuration.
COMMAND = b"boot0=UUID=4D50-3146 rootpart=PARTLABEL=zedBSD-root cpus=1"
assert len(COMMAND) == 58
START = 0x88000000
END = START + len(ramdisk)


# The clock rates of the card's trees, and the ones the loader is given.
BUILT = (200000000, 100000000)
LOADED = (300000000, 150000000)


def tree(name, bootargs, initrd, rates=BUILT, timebase=True):
    cpu, peripheral = rates
    lines = ["/dts-v1/;", "/ {", "\t#address-cells = <2>;", "\t#size-cells = <2>;", "\tchosen {"]
    if bootargs is not None:
        lines.append("\t\tbootargs = [%s];" % " ".join("%02x" % byte for byte in bootargs))
    if initrd is not None:
        lines.append("\t\tlinux,initrd-start = <%s>;" % initrd[0])
        if initrd[1] is not None:
            lines.append("\t\tlinux,initrd-end = <%s>;" % initrd[1])
    lines += ["\t};", "\tcpus {", "\t\t#address-cells = <1>;", "\t\t#size-cells = <0>;"]
    if timebase:
        lines.append("\t\ttimebase-frequency = <%d>;" % cpu)
    for hart in (0, 1):
        lines += ["\t\tcpu@%d {" % hart, "\t\t\treg = <%d>;" % hart, "\t\t\tclock-frequency = <%d>;" % cpu,
                  "\t\t};"]
    lines += ["\t};", "\tclock-periph {", "\t\tclock-frequency = <%d>;" % peripheral, "\t};",
              "\tsoc {", "\t\tserial@10000000 {", "\t\t\tclock-frequency = <%d>;" % peripheral, "\t\t};", "\t};",
              "\tmemory@80000000 {", "\t\tdevice_type = \"memory\";",
              "\t\treg = <0x0 0x80000000 0x0 0x40000000>;", "\t};", "};", ""]
    source = os.path.join(files, name + ".dts")
    with open(source, "w") as stream:
        stream.write("\n".join(lines))
    subprocess.run(["dtc", "-q", "-I", "dts", "-O", "dtb", "-o", os.path.join(files, name + ".dtb"), source],
                   check=True, timeout=60)


def cells(value):
    return "0x%x 0x%x" % (value >> 32, value & 0xffffffff)


def room(text, size):
    return text + bytes(size - len(text))


empty = (cells(0), cells(0))
used = (cells(START), cells(END))
# The card's tree holds old values, so that what the loader does not write shows.
old = (cells(0x1111111122222222), cells(0x3333333344444444))
tree("mp1", b"x" * 3071 + bytes(1), old)
tree("expected", room(COMMAND, 3072), used, LOADED)
tree("expected-kept", room(COMMAND, 3072), used)
tree("expected-cpu-only", room(COMMAND, 3072), used, (LOADED[0], BUILT[1]))
tree("expected-noramdisk", room(COMMAND, 3072), empty, LOADED)
tree("notimebase", bytes(3072), (old[0], old[1]), timebase=False)
tree("nobootargs", None, empty)
tree("short", bytes(58), empty)
tree("exact", bytes(59), empty)
tree("expected-exact", room(COMMAND, 59), used, LOADED)
tree("noinitrd", bytes(3072), None)
tree("expected-noinitrd", room(COMMAND, 3072), None, LOADED)
tree("initrd4", bytes(3072), ("0x0", "0x0 0x0"))
tree("noend", bytes(3072), (old[0], None))
tree("expected-noend", room(COMMAND, 3072), (empty[0], None), LOADED)
tree("end4", bytes(3072), (old[0], "0x0"))


def mbr(path, sectors):
    block = bytearray(512)
    block[440:444] = struct.pack("<I", 0x4d503153)
    block[446 + 4] = 0x0c
    block[446 + 8:446 + 16] = struct.pack("<II", 2048, sectors)
    block[510:512] = b"\x55\xaa"
    with open(path, "r+b") as stream:
        stream.write(block)


def gpt(path, total, sectors):
    """A GPT of one basic data partition from block 2048, with its backup."""
    entries = bytearray(128 * 128)
    entries[0:16] = bytes.fromhex("a2a0d0ebe5b9334487c068b6b72699c7")
    entries[16:32] = bytes(range(1, 17))
    entries[32:48] = struct.pack("<QQ", 2048, 2048 + sectors - 1)
    table_crc = zlib.crc32(entries)

    def header(own, other, table):
        fields = struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, own, other,
                             2048, total - 34, bytes(range(17, 33)), table, 128, 128, table_crc)
        return fields[:16] + struct.pack("<I", zlib.crc32(fields)) + fields[20:] + bytes(512 - len(fields))

    protective = bytearray(512)
    protective[446 + 4] = 0xee
    protective[446 + 8:446 + 16] = struct.pack("<II", 1, total - 1)
    protective[510:512] = b"\x55\xaa"
    with open(path, "r+b") as stream:
        stream.write(protective + header(1, total - 1, 2) + entries)
        stream.seek((total - 33) * 512)
        stream.write(entries + header(total - 1, 1, total - 33))


# 34 MiB of 512-byte clusters, and 1030 MiB of 16 KiB clusters for the
# ramdisk's limit (the file is sparse), on GPT cards; and the small one again
# on a card with an MBR.
for name, sectors in (("disk.img", 69632), ("big.img", 2109440), ("mbr.img", 69632)):
    path = os.path.join(work, name)
    total = 2048 + sectors + (0 if name == "mbr.img" else 2048)
    with open(path, "wb") as stream:
        stream.truncate(total * 512)
    if name == "mbr.img":
        mbr(path, sectors)
    else:
        gpt(path, total, sectors)
PYTHON

# Puts the files on the two FAT32 volumes.
fill_volume() {
	image="$1@@1M"
	sectors=$2
	cluster=$3
	timeout 120 mformat -i "$image" -F -c "$cluster" -T "$sectors" -N 4d503146 :: || return 1
	timeout 60 mmd -i "$image" ::boot ::boot/zed || return 1
	for name in zedbsd.cfg sbi.bin ramdisk.img; do
		timeout 60 mcopy -i "$image" "$work/files/$name" "::$name" || return 1
	done
	timeout 60 mcopy -i "$image" "$work/files/mp1.dtb" ::mp1.dtb || return 1
	timeout 60 mcopy -i "$image" "$work/files/vmunix" ::boot/zed/vmunix
}
fill_volume "$work/disk.img" 69632 1 || { echo "FAIL: the small volume"; exit 1; }
fill_volume "$work/big.img" 2109440 32 || { echo "FAIL: the large volume"; exit 1; }
fill_volume "$work/mbr.img" 69632 1 || { echo "FAIL: the MBR card's volume"; exit 1; }

# The tests of the plan, under both sanitizers, with each compiler.
for compiler in gcc clang; do
	out="$work/$compiler"
	mkdir -p "$out" || exit 2
	objects=""
	for source in $core; do
		object="$out/$(basename "$source" .c).o"
		timeout 300 $compiler $warnings $sanitizers -D__riscv $includes -c "$source" -o "$object" || fail "$compiler: compile $source"
		objects="$objects $object"
	done
	timeout 300 $compiler $warnings $sanitizers $includes "$root/tests/mp1-stage2-host-test.c" $objects -o "$out/test" \
		|| fail "$compiler: link the test"
	timeout 1800 "$out/test" "$work" || fail "$compiler: the test"
done

# stage2.c against stand-ins for the machine, with physical memory mapped at its
# own addresses.  The address sanitizer cannot take those addresses.
out="$work/console"
mkdir -p "$out" || exit 2
objects=""
for source in $core "$root/bootloader/mp1/stage2.c"; do
	object="$out/$(basename "$source" .c).o"
	timeout 300 gcc $warnings -fsanitize=undefined -fno-sanitize-recover=all -D__riscv -DMP1_CONSOLE_TEST $includes \
		-c "$source" -o "$object" || fail "console: compile $source"
	objects="$objects $object"
done
timeout 300 gcc $warnings -fsanitize=undefined -fno-sanitize-recover=all -DMP1_CONSOLE_TEST $includes \
	"$root/tests/mp1-stage2-host-test.c" $objects -o "$out/test" || fail "console: link the test"
timeout 600 "$out/test" "$work" || fail "console: the test"

# mp1-place puts the same things as the loader into files.
out="$work/place"
mkdir -p "$out/out" || exit 2
timeout 300 gcc $warnings $sanitizers -D__riscv $includes "$root/tests/mp1-place.c" $core -o "$out/mp1-place" \
	|| fail "place: build"
timeout 300 "$out/mp1-place" "$work/disk.img" "$out/out" || fail "place: run"
cmp "$out/out/sbi.bin" "$work/files/sbi.bin" || fail "place: sbi.bin"
cmp "$out/out/ramdisk.bin" "$work/files/ramdisk.img" || fail "place: ramdisk.bin"
cmp "$out/out/dtb.bin" "$work/files/expected-kept.dtb" || fail "place: dtb.bin"
if timeout 60 dtc -q -I dtb -O dts "$out/out/dtb.bin" >"$out/dtb.dts"; then
	grep -q 'linux,initrd-start = <0x00 0x88000000>;' "$out/dtb.dts" || fail "place: the initrd start dtc reads"
else
	fail "place: dtc cannot read dtb.bin"
fi
# The layout, worked out from the memory map and the sizes of the files.
cat >"$out/layout.expected" <<EOF
0x80000000 30001 sbi.bin
0x80100000 $(stat -c %s "$work/files/mp1.dtb") dtb.bin
0x80200000 $((0x80220000 + 0x9000 - 0x80200000)) kernel-0x80200000.bin
0x88000000 100003 ramdisk.bin
EOF
cmp "$out/out/layout.txt" "$out/layout.expected" || fail "place: layout.txt"

# Links stage 2 and stage 1 for the SoC with both compilers.
scanner="$work/rvcscan"
timeout 120 cc -O1 -o "$scanner" "$root/userland/base/cc/tests/rvcscan.c" || fail "build rvcscan"
target_flags="-march=rv64ima_zicsr_zifencei -mabi=lp64 -mcmodel=medany -ffreestanding -fno-pic -Os -Wall -Wextra -Werror -I $root"
loader="$root/bootloader/mp1"
shared="$root/bootloader/common/fat32-read.c $root/bootloader/common/gpt-read.c $root/bootloader/bios/fat-directory.c \
$root/bootloader/common/fdt-walk.c \
$root/bootloader/uefi/zedbsd-config.c $root/bootloader/uefi/elf64.c"
common="$loader/sd.c $loader/uart.c $loader/crc32.c $loader/stop.c"
for name in clang zcc; do
	out="$work/riscv-$name"
	mkdir -p "$out" || exit 2
	if [ "$name" = clang ]; then
		compile="$llvm/clang --target=riscv64-unknown-elf"
		link="$llvm/ld.lld"
		objcopy="$llvm/llvm-objcopy"
	else
		compile="$zcc/cc --target=riscv64-unknown-zedbsd -nostdinc -isystem $root/include/libc"
		link="$zcc/ld -m elf64lriscv"
		objcopy="$zcc/objcopy"
	fi
	for stage in stage1 stage2; do
		if [ "$stage" = stage1 ]; then
			sources="$loader/stage1.S $loader/stage1.c $common"
		else
			sources="$loader/stage2.S $loader/stage2.c $loader/boot-plan.c $loader/fdt-fill.c $common $shared"
		fi
		objects=""
		for source in $sources; do
			object="$out/$stage-$(basename "$source" | tr . -).o"
			messages=$(timeout 300 $compile $target_flags -c "$source" -o "$object" 2>&1) || fail "$name: compile $source"
			[ -z "$messages" ] || fail "$name: warnings in $source: $messages"
			objects="$objects $object"
		done
		messages=$(timeout 300 $link -T "$loader/$stage.ld" -o "$out/$stage.elf" $objects 2>&1) || fail "$name: link $stage"
		[ -z "$messages" ] || fail "$name: link messages of $stage: $messages"
		timeout 60 $objcopy -O binary "$out/$stage.elf" "$out/$stage.bin" || fail "$name: flatten $stage"
		undefined=$(timeout 60 "$llvm/llvm-nm" -u "$out/$stage.elf")
		[ -z "$undefined" ] || fail "$name: $stage has undefined symbols: $undefined"
		timeout 60 "$scanner" --linked "$out/$stage.elf" >"$out/$stage.scan" || fail "$name: $stage has compressed instructions"
		echo "$name: $stage is $(stat -c %s "$out/$stage.bin") bytes"
	done
	[ "$(stat -c %s "$out/stage2.bin")" -le 491520 ] || fail "$name: stage 2 is too large"
	timeout 60 /usr/bin/python3 "$loader/tools/mp1-stage.py" seal "$out/stage2.bin" "$out/stage2.sealed" || fail "$name: seal"
	cp --sparse=always "$work/disk.img" "$out/card.img" || fail "$name: copy the card"
	timeout 120 /usr/bin/python3 "$loader/tools/mp1-stage.py" install --stage1 "$out/stage1.bin" --stage2 "$out/stage2.sealed" \
		"$out/card.img" || fail "$name: install"
	timeout 120 /usr/bin/python3 "$loader/tools/mp1-stage.py" check "$out/card.img" || fail "$name: check"
done

if [ "$failed" -ne 0 ]; then
	echo FAIL
	exit 1
fi
echo PASS
