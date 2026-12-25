#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks that the HAL's device tree readers refuse cell counts that no whole
# tree has (tests/hal-fdt-cells-host-test.c).
#
#     sh tests/hal-fdt-cells-host-test.sh WORKDIR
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

# A tree with a node of each kind the three readers read an address from.
cat >"$work/tree.dts" <<'EOF' || fail "write the tree"
/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;

	cpus {
		#address-cells = <1>;
		#size-cells = <0>;
		timebase-frequency = <10000000>;

		cpu@0 {
			device_type = "cpu";
			compatible = "riscv";
			reg = <0 0 0 0 0>;
			riscv,isa = "rv64imafdc";
			mmu-type = "riscv,sv39";
		};
	};

	memory@80000000 {
		device_type = "memory";
		reg = <0 0x80000000 0 0x40000000>;
	};

	reserved-memory {
		#address-cells = <2>;
		#size-cells = <2>;
		ranges;

		firmware@80000000 {
			reg = <0 0x80000000 0 0x100000>;
			no-map;
		};
	};

	soc {
		#address-cells = <2>;
		#size-cells = <2>;
		compatible = "simple-bus";
		ranges;

		interrupt-controller@8000000 {
			compatible = "arm,cortex-a15-gic";
			reg = <0 0x08000000 0 0x10000 0 0x08010000 0 0x10000>;
		};

		plic@c000000 {
			compatible = "sifive,plic-1.0.0";
			reg = <0 0x0c000000 0 0x04000000>;
			riscv,ndev = <31>;
		};

		serial@9000000 {
			compatible = "arm,pl011";
			reg = <0 0x09000000 0 0x1000>;
		};

		serial@10000000 {
			compatible = "ns16550a";
			reg = <0 0x10000000 0 0x100>;
		};
	};
};
EOF
timeout 60 dtc -q -f -I dts -O dtb -o "$work/tree.dtb" "$work/tree.dts" || fail "dtc"

flags="-std=gnu11 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
includes="-I $root/include -I $root/src -I $root"
objects=""
for source in src/hal/riscv64/fdt.c src/hal/riscv32/fdt.c src/hal/armv7/fdt.c tests/hal-fdt-cells-host-test.c; do
	object="$work/$(echo "$source" | tr / -).o"
	timeout 300 cc $flags $includes -c "$root/$source" -o "$object" || fail "compile $source"
	objects="$objects $object"
done
timeout 300 cc $flags $objects -o "$work/hal-fdt-cells-host-test" || fail "link"
timeout 300 "$work/hal-fdt-cells-host-test" "$work/tree.dtb" || fail "the test"
echo "PASS"
