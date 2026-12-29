#!/bin/sh
# Builds and runs tests/fdt-read-host-test.c against fdt-read.c and fdt-cpu.c
# under ASan and UBSan, compiling test DTS blobs with dtc when available.
# Last line: PASS or FAIL.
#   sh tests/fdt-read-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
work=${1:-${TMPDIR:-build/tmp}/fdt-read-host-test}
mkdir -p "$work"

${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -isystem include \
    tests/fdt-read-host-test.c \
    userland/base/common/fdt-read.c \
    userland/base/lscpu/fdt-cpu.c \
    -o "$work/test" || { echo "FAIL (build)"; exit 1; }

if command -v dtc >/dev/null 2>&1; then
	cat > "$work/arm.dts" << 'EOF'
/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
	cpus {
		#address-cells = <1>;
		#size-cells = <0>;
		cpu@0 {
			device_type = "cpu";
			compatible = "arm,cortex-a76", "arm,armv8";
			reg = <0>;
			d-cache-size = <0x10000>;
			d-cache-line-size = <64>;
			d-cache-sets = <256>;
			i-cache-size = <0x10000>;
			i-cache-line-size = <64>;
			i-cache-sets = <256>;
			next-level-cache = <&l2>;
		};
		cpu@1 {
			device_type = "cpu";
			compatible = "arm,cortex-a76", "arm,armv8";
			reg = <1>;
			d-cache-size = <0x10000>;
			d-cache-line-size = <64>;
			d-cache-sets = <256>;
			i-cache-size = <0x10000>;
			i-cache-line-size = <64>;
			i-cache-sets = <256>;
			next-level-cache = <&l2>;
		};
		l2: l2-cache0 {
			compatible = "cache";
			cache-level = <2>;
			cache-unified;
			cache-size = <0x80000>;
			cache-line-size = <64>;
			cache-sets = <1024>;
		};
	};
	memory@0 {
		device_type = "memory";
		reg = <0x0 0x0 0x0 0x40000000
		       0x1 0x0 0x0 0x80000000>;
	};
};
EOF
	cat > "$work/riscv.dts" << 'EOF'
/dts-v1/;
/ {
	cpus {
		cpu@0 {
			device_type = "cpu";
			compatible = "sifive,u74-mc", "riscv";
			riscv,isa = "rv64imafdc_zicsr";
			riscv,isa-extensions = "i", "m", "a", "f", "d", "c", "zifencei";
			mmu-type = "riscv,sv39";
		};
	};
	memory@80000000 {
		device_type = "memory";
		reg = <0x0 0x80000000 0x40000000>;
	};
};
EOF
	dtc -q -I dts -O dtb -o "$work/arm.dtb" "$work/arm.dts" || { echo "FAIL (dtc arm)"; exit 1; }
	dtc -q -I dts -O dtb -o "$work/riscv.dtb" "$work/riscv.dts" || { echo "FAIL (dtc riscv)"; exit 1; }
	timeout 60 "$work/test" "$work/arm.dtb" "$work/riscv.dtb"
else
	timeout 60 "$work/test"
fi
