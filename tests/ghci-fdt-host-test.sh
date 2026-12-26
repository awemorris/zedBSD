#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the device tree binding of the GHCI driver, ghci.c and the device
# tree reader against fake registers, plain and with the address and
# undefined behavior sanitizers, and runs every scenario of both
# (tests/ghci-fdt-host-test.c).  It needs clang (or CC) and dtc.
#   sh tests/ghci-fdt-host-test.sh OUTDIR [FDT_ATTACH [GHCI]]
# FDT_ATTACH and GHCI are the sources to check, fdt-attach.c and ghci.c of
# src/drivers/gpu/ghci by default.
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
driver=$root/src/drivers/gpu/ghci
attach=${2:-$driver/fdt-attach.c}
core=${3:-$driver/ghci.c}
cc=${CC:-clang}
mkdir -p "$out"

# A tree with a /soc node holding the GPU's node: tree NAME SOC_LINES NODE
tree() {
	{
		printf '/dts-v1/;\n/ {\n\t#address-cells = <2>;\n\t#size-cells = <2>;\n'
		printf '\tsoc {\n\t\t#address-cells = <2>;\n\t\t#size-cells = <2>;\n\t\tranges;\n\t\t%s\n' "$2"
		printf '\t\t%s\n\t};\n};\n' "$3"
	} > "$out/$1.dts"
	dtc -q -I dts -O dtb -o "$out/$1.dtb" "$out/$1.dts"
}

# node ADDRESS BYTES INTERRUPTS STATUS MORE
node() {
	printf 'gpu@20000000 { compatible = "lumiere,mp1-gpu"; reg = <0x0 %s 0x0 %s>; %s %s %s };' "$1" "$2" "$3" "$4" "$5"
}

lines='interrupts = <1>;'
okay='status = "okay";'
tree none "" ""
tree disabled "" "$(node 0x20000000 0x100000 "$lines" 'status = "disabled";' '')"
tree smallreg "" "$(node 0x20000000 0x800 "$lines" "$okay" '')"
tree unaligned "" "$(node 0x20000800 0x100000 "$lines" "$okay" '')"
tree nointerrupts "" "$(node 0x20000000 0x100000 '' "$okay" '')"
tree zerointerrupt "" "$(node 0x20000000 0x100000 'interrupts = <0>;' "$okay" '')"
tree okay "" "$(node 0x20000000 0x100000 "$lines" "$okay" '')"
tree nostatus "" "$(node 0x20000000 0x100000 "$lines" '' '')"
tree coherent "" "$(node 0x20000000 0x100000 "$lines" "$okay" 'dma-coherent;')"
tree noncoherentparent "dma-noncoherent;" "$(node 0x20000000 0x100000 "$lines" "$okay" '')"
tree coherentparent "dma-coherent;" "$(node 0x20000000 0x100000 "$lines" "$okay" '')"
tree coherentchild "dma-noncoherent;" "$(node 0x20000000 0x100000 "$lines" "$okay" 'dma-coherent;')"

# build OUTPUT FLAGS: ghci.c keeps only what the test reaches, and its
# ghci_device_start() gives way to the test's stand-in.  The sources are built
# as the kernel builds them, against zedBSD's own headers, and linked with the
# host's C library.
build() {
	flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections $2"
	flags="$flags -ffreestanding -nostdinc -isystem $("$cc" -print-resource-dir)/include"
	flags="$flags -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64"
	includes="-I$root/include -I$root/include/libc -I$root/src -I$driver"
	"$cc" $flags $includes -Dghci_device_start=ghci_real_device_start -c "$core" -o "$1.ghci.o"
	"$cc" $flags $includes -c "$attach" -o "$1.attach.o"
	"$cc" $flags $includes "$root/tests/ghci-fdt-host-test.c" "$root/src/drivers/generic/fdt.c" \
		"$1.ghci.o" "$1.attach.o" -Wl,--gc-sections -o "$1"
}

build "$out/ghci-fdt-host-test" ""
build "$out/ghci-fdt-host-test-san" "-fsanitize=address,undefined -fno-sanitize-recover=all"

status=0
for binary in "$out/ghci-fdt-host-test" "$out/ghci-fdt-host-test-san"; do
	passed=0
	failed=0
	for scenario in $("$binary" list); do
		if timeout 60 "$binary" "$scenario" "$out" > "$out/$scenario.log" 2>&1; then
			passed=$((passed + 1))
		else
			failed=$((failed + 1))
			status=1
			echo "== $scenario"
			grep -E '^FAIL|: FAIL|ERROR|runtime error' "$out/$scenario.log" || tail -5 "$out/$scenario.log"
		fi
	done
	echo "$(basename "$binary"): $passed scenarios passed, $failed failed"
done
exit $status
