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
# The tree's source and the boot loader's parts that write it are
# lumiere-gpu's, taken from MP1_LUMIERE_DIR or from the cache of the build.
# WORKDIR is made if it is missing and nothing is removed from it.  The last
# line is PASS or FAIL; the status is 77 when a tool or the source is missing.
# It needs cc and dtc.

set -u

if [ $# -ne 1 ]; then
	echo "usage: $0 WORKDIR" >&2
	exit 2
fi

root=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1" || exit 2
work=$(cd "$1" && pwd)
export TMPDIR="$work"

# lumiere-gpu's source: MP1_LUMIERE_DIR, or the cache of the commit
# firmware.mk names (make PLATFORM=mp1 firmware).
lumiere=${MP1_LUMIERE_DIR:-}
if [ -z "$lumiere" ]; then
	revision=$(sed -n 's/^override MP1_LUMIERE_REVISION := //p' "$root/mk/platform-mp1/firmware.mk")
	lumiere=$root/build/sources/firmware/lumiere-gpu/$revision
fi
if [ ! -d "$lumiere/fw/mp1-bootloader" ]; then
	echo "SKIP: no lumiere-gpu source in $lumiere; run \"make PLATFORM=mp1 firmware\" or set MP1_LUMIERE_DIR"
	exit 77
fi
lumiere=$(cd "$lumiere" && pwd)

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
timeout 60 cc -E -undef -x assembler-with-cpp -P "$lumiere/fw/mp1-bootloader/dts/mp1.dts" -o "$dts" || fail "preprocess"
[ "$(grep -c 'dma-noncoherent;' "$dts")" = 1 ] || fail "one dma-noncoherent in the tree"
sed 's/dma-noncoherent;/dma-coherent;/' "$dts" >"$work/coherent.pp.dts" || fail "make the coherent tree"
sed 's/dma-noncoherent;//' "$dts" >"$work/silent.pp.dts" || fail "make the silent tree"
for name in mp1 coherent silent; do
	messages=$(timeout 60 dtc -W no-chosen_node_bootargs -I dts -O dtb -o "$work/$name.dtb" "$work/$name.pp.dts" 2>&1) \
		|| fail "dtc $name: $messages"
	[ -z "$messages" ] || fail "dtc warnings for $name: $messages"
done

# The trees of the clock checks: the same source with other frequencies, and
# with a place for a rate missing or of another size.  The time base and both
# cpu nodes are built at 200 MHz, the peripheral clock and the serial port at
# 100 MHz.
clocks="$work/clocks"
mkdir -p "$clocks" || exit 2
[ "$(grep -c 'frequency = <200000000>;' "$dts")" = 3 ] || fail "three 200 MHz frequencies in the tree"
[ "$(grep -c 'frequency = <100000000>;' "$dts")" = 2 ] || fail "two 100 MHz frequencies in the tree"

# clock_tree NAME CPU_HZ PERIPHERAL_HZ SOURCE
clock_tree() {
	sed -e "s/frequency = <200000000>;/frequency = <$2>;/" -e "s/frequency = <100000000>;/frequency = <$3>;/" \
		"$4" >"$clocks/$1.pp.dts" || fail "make the tree $1"
}

# edited_tree NAME VALUE NUMBER REPLACEMENT: the source with the NUMBER'th line
# that gives a frequency of VALUE replaced, or left out when there is none.
edited_tree() {
	awk -v value="frequency = <$2>;" -v number="$3" -v replacement="$4" '
		index($0, value) && ++seen == number {
			if (replacement != "")
				print replacement
			next
		}
		{ print }
	' "$dts" >"$clocks/$1.pp.dts" || fail "make the tree $1"
}

cp "$dts" "$clocks/mp1.pp.dts" || fail "copy the tree"
clock_tree c300 300000000 100000000 "$dts"
clock_tree c400p200 400000000 200000000 "$dts"
clock_tree p150 200000000 150000000 "$dts"
clock_tree edges 10000000 1000000000 "$dts"
clock_tree swapped 1000000000 10000000 "$dts"
sed 's/timebase-frequency = <200000000>;//' "$dts" >"$clocks/notimebase.pp.dts" || fail "make notimebase"
clock_tree notimebase-p150 200000000 150000000 "$clocks/notimebase.pp.dts"
sed 's/timebase-frequency = <200000000>;/timebase-frequency = <0 200000000>;/' "$dts" >"$clocks/timebase8.pp.dts" \
	|| fail "make timebase8"
edited_tree nocpu0rate 200000000 2 ""
edited_tree nocpu1rate 200000000 3 ""
edited_tree cpu0rate8 200000000 2 "clock-frequency = <0 200000000>;"
edited_tree cpu1rate8 200000000 3 "clock-frequency = <0 200000000>;"
sed -e 's/cpu@0 {/hart@0 {/' -e 's/cpu@1 {/hart@1 {/' "$dts" >"$clocks/nocpus.pp.dts" || fail "make nocpus"
edited_tree noperipheral 100000000 1 ""
edited_tree peripheral8 100000000 1 "clock-frequency = <0 100000000>;"
edited_tree noserial 100000000 2 ""
edited_tree serial8 100000000 2 "clock-frequency = <0 100000000>;"
clock_tree noserial-new 300000000 150000000 "$clocks/noserial.pp.dts"
clock_tree noperipheral-c300 300000000 100000000 "$clocks/noperipheral.pp.dts"
for source in "$clocks"/*.pp.dts; do
	name=${source%.pp.dts}
	timeout 60 dtc -q -I dts -O dtb -o "$name.dtb" "$source" || fail "dtc $name"
done

flags="-std=gnu11 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
includes="-I $root/include -I $root/src -I $root -I $lumiere/fw"
objects=""
for source in "$root/src/hal/riscv64/fdt.c" "$root/src/hal/riscv64/bootinfo.c" "$root/src/hal/riscv64/loader.c" \
	"$root/src/drivers/generic/fdt.c" "$lumiere/fw/mp1-bootloader/fdt-fill.c" \
	"$lumiere/fw/mp1-common/fdt-walk.c" "$lumiere/fw/mp1-sbi/dtb.c" "$root/tests/mp1-fdt-host-test.c"; do
	object="$work/$(basename "$(dirname "$source")")-$(basename "$source").o"
	timeout 300 cc $flags -DHAL_ARCH_RISCV64 -DRISCV64_SYSTEM_WITHOUT_C $includes -c "$source" -o "$object" || fail "compile $source"
	objects="$objects $object"
done
timeout 300 cc $flags $objects -o "$work/mp1-fdt-host-test" || fail "link"
timeout 300 "$work/mp1-fdt-host-test" "$work/mp1.dtb" "$work/coherent.dtb" "$work/silent.dtb" "$clocks" || fail "the test"
echo "PASS"
