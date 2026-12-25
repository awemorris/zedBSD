#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the Moonphaser SoC v1 device tree and checks what the kernel's two
# readers make of it (tests/mp1-fdt-host-test.c).
#
#     sh tests/mp1-fdt-host-test.sh WORKDIR
#
# WORKDIR is made if it is missing and nothing is removed from it.  The last
# line is PASS or FAIL; the status is 77 when a tool is missing.  It needs cc
# and dtc.

set -u

if [ $# -ne 1 ]; then
	echo "usage: $0 WORKDIR" >&2
	exit 2
fi

root=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1" || exit 2
work=$(cd "$1" && pwd)
export TMPDIR="$work"

for tool in cc dtc; do
	if ! command -v "$tool" >/dev/null 2>&1; then
		echo "SKIP: no $tool"
		exit 77
	fi
done

fail() {
	echo "FAIL: $*"
	exit 1
}

# The tree as the build makes it, and two copies that differ only in what
# /soc says of its DMA.
dts="$work/mp1.pp.dts"
timeout 60 cc -E -undef -x assembler-with-cpp -P "$root/mk/platform-mp1/mp1.dts" -o "$dts" || fail "preprocess"
[ "$(grep -c 'dma-noncoherent;' "$dts")" = 1 ] || fail "one dma-noncoherent in the tree"
sed 's/dma-noncoherent;/dma-coherent;/' "$dts" >"$work/coherent.pp.dts" || fail "make the coherent tree"
sed 's/dma-noncoherent;//' "$dts" >"$work/silent.pp.dts" || fail "make the silent tree"
for name in mp1 coherent silent; do
	messages=$(timeout 60 dtc -W no-chosen_node_bootargs -I dts -O dtb -o "$work/$name.dtb" "$work/$name.pp.dts" 2>&1) \
		|| fail "dtc $name: $messages"
	[ -z "$messages" ] || fail "dtc warnings for $name: $messages"
done

flags="-std=gnu11 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
includes="-I $root/include -I $root/src -I $root"
objects=""
for source in src/hal/riscv64/fdt.c src/drivers/generic/fdt.c bootloader/mp1/fdt-fill.c bootloader/common/fdt-walk.c \
	bootloader/sbi/dtb.c tests/mp1-fdt-host-test.c; do
	object="$work/$(echo "$source" | tr / -).o"
	timeout 300 cc $flags -DRISCV64_SYSTEM_WITHOUT_C $includes -c "$root/$source" -o "$object" || fail "compile $source"
	objects="$objects $object"
done
timeout 300 cc $flags $objects -o "$work/mp1-fdt-host-test" || fail "link"
timeout 300 "$work/mp1-fdt-host-test" "$work/mp1.dtb" "$work/coherent.dtb" "$work/silent.dtb" || fail "the test"
echo "PASS"
