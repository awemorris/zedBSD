#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds synthetic device trees with valid and out-of-range cell counts and
# runs tests/dtb-cells-bounds-host-test.c against the seven driver FDT readers.
#
#   sh tests/dtb-cells-bounds-host-test.sh [WORKDIR]
#
# Without WORKDIR a new directory is created under build/tmp.  Nothing is
# removed.  Requires clang (or CC) and dtc.

set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/dtb-cells-bounds.XXXXXX")}
mkdir -p "$WORK"
export TMPDIR="$WORK"

for tool in "$CC" dtc; do
	if ! command -v "$tool" >/dev/null 2>&1; then
		echo "SKIP: missing $tool"
		exit 77
	fi
done

compile_dts() {
	name=$1
	cat >"$WORK/$name.dts"
	timeout 60 dtc -q -f -I dts -O dtb -o "$WORK/$name.dtb" "$WORK/$name.dts"
}

# --- 1. pci-ecam-fdt ---
make_ecam() {
	name=$1
	child_irq=$2
	ctrl_addr=$3
	compile_dts "$name" <<EOF
/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
	intc: interrupt-controller@10000000 {
		phandle = <1>;
		#address-cells = <$ctrl_addr>;
		#interrupt-cells = <1>;
		interrupt-controller;
	};
	pcie@30000000 {
		status = "okay";
		compatible = "pci-host-ecam-generic";
		#address-cells = <3>;
		#size-cells = <2>;
		#interrupt-cells = <$child_irq>;
		reg = <0 0x30000000 0 0x01000000>;
		bus-range = <0 1>;
		ranges = <0x02000000 0 0x40000000 0 0x40000000 0 0x01000000>;
		interrupt-map-mask = <0xf800 0 0 7>;
		interrupt-map = <0 0 0 1 1 1>;
	};
};
EOF
}
make_ecam ecam-valid 1 0
make_ecam ecam-child-cap 9 0
make_ecam ecam-child-wrap 0xfffffffd 0
make_ecam ecam-ctrl-cap 1 5
make_ecam ecam-ctrl-wrap 1 0x3fffffff

# --- 2. pci-plda ---
make_plda() {
	name=$1
	child_irq=$2
	ctrl_addr=$3
	compile_dts "$name" <<EOF
/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
	intc: interrupt-controller@10000000 {
		phandle = <1>;
		#address-cells = <$ctrl_addr>;
		#interrupt-cells = <1>;
		interrupt-controller;
	};
	pcie@2b000000 {
		status = "okay";
		compatible = "starfive,jh7110-pcie";
		#address-cells = <3>;
		#size-cells = <2>;
		#interrupt-cells = <$child_irq>;
		reg = <0 0x94000000 0 0x01000000 0 0x2b000000 0 0x00100000>;
		reg-names = "cfg", "apb";
		interrupts = <56>;
		ranges = <0x02000000 0 0x30000000 0 0x30000000 0 0x01000000>;
		interrupt-map-mask = <0xf800 0 0 7>;
		interrupt-map = <0 0 0 1 1 1>;
	};
};
EOF
}
make_plda plda-valid 1 0
make_plda plda-child-cap 9 0
make_plda plda-child-wrap 0xfffffffd 0
make_plda plda-ctrl-cap 1 5
make_plda plda-ctrl-wrap 1 0x3fffffff

# --- 3. pci-brcmstb ---
make_brcmstb() {
	name=$1
	child_irq=$2
	ctrl_addr=$3
	ctrl_irq=$4
	pin=$5
	compile_dts "$name" <<EOF
/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
	gic: interrupt-controller@107fff9000 {
		phandle = <1>;
		#address-cells = <$ctrl_addr>;
		#interrupt-cells = <$ctrl_irq>;
		interrupt-controller;
	};
	pcie@1000120000 {
		status = "okay";
		compatible = "brcm,bcm2711-pcie";
		#address-cells = <3>;
		#size-cells = <2>;
		#interrupt-cells = <$child_irq>;
		reg = <0x10 0x00120000 0 0x9310>;
		ranges = <0x02000000 0 0x80000000 0x1c 0x00000000 0 0x40000000>;
		dma-ranges = <0x02000000 0 0x00000000 0 0x00000000 1 0x00000000>;
		interrupt-map = <0 0 0 $pin 1 0 100 4>;
	};
};
EOF
}
make_brcmstb brcmstb-valid 1 0 3 1
make_brcmstb brcmstb-child-cap 9 0 3 1
make_brcmstb brcmstb-child-wrap 0xfffffffd 0 3 1
make_brcmstb brcmstb-ctrl-addr-cap 1 5 3 1
make_brcmstb brcmstb-ctrl-addr-wrap 1 0x3fffffff 3 1
make_brcmstb brcmstb-ctrl-irq-cap 1 0 9 5
make_brcmstb brcmstb-ctrl-irq-wrap 1 0 0x3fffffff 5

# --- 4. vf2-crg ---
make_vf2_input() {
	name=$1
	first_cells=$2
	compile_dts "$name" <<EOF
/dts-v1/;
/ {
	clk0: clk0 {
		phandle = <1>;
		#clock-cells = <$first_cells>;
	};
	osc: osc {
		phandle = <2>;
		#clock-cells = <0>;
		clock-frequency = <24000000>;
	};
	syscrg {
		compatible = "starfive,jh7110-syscrg";
		clock-names = "first", "osc";
		clocks = <1 2>;
	};
};
EOF
}
make_vf2_input vf2-input-valid 0
make_vf2_input vf2-input-cap 9
make_vf2_input vf2-input-wrap 0x3fffffff

make_vf2_spec() {
	name=$1
	first_cells=$2
	compile_dts "$name" <<EOF
/dts-v1/;
/ {
	clk0: clk0 {
		phandle = <1>;
		#clock-cells = <$first_cells>;
	};
	syscrg: syscrg {
		compatible = "starfive,jh7110-syscrg";
		phandle = <2>;
		#clock-cells = <1>;
	};
	consumer {
		compatible = "test,consumer";
		clocks = <1 2 7>;
	};
};
EOF
}
make_vf2_spec vf2-spec-valid 0
make_vf2_spec vf2-spec-cap 9
make_vf2_spec vf2-spec-wrap 0xffffffff

# --- 5. rpi5-hdmi-audio ---
make_hdmi() {
	name=$1
	first_cells=$2
	compile_dts "$name" <<EOF
/dts-v1/;
/ {
	clk0: clk0 {
		phandle = <1>;
		#clock-cells = <$first_cells>;
	};
	clk1: clk1 {
		phandle = <2>;
		#clock-cells = <1>;
	};
	hdmi {
		compatible = "test,hdmi";
		clocks = <1 2 42>;
	};
};
EOF
}
make_hdmi hdmi-valid 0
make_hdmi hdmi-cap 9
make_hdmi hdmi-wrap 0xffffffff

# --- 6. rpi5-pcie ---
make_pcie_reset() {
	name=$1
	first_cells=$2
	compile_dts "$name" <<EOF
/dts-v1/;
/ {
	rst0: rst0 {
		phandle = <1>;
		#reset-cells = <$first_cells>;
	};
	rst1: rst1 {
		phandle = <2>;
		#reset-cells = <1>;
	};
	pcie {
		compatible = "test,pcie-reset";
		reset-names = "first", "bridge";
		resets = <1 2 5>;
	};
};
EOF
}
make_pcie_reset pcie-reset-valid 0
make_pcie_reset pcie-reset-cap 9
make_pcie_reset pcie-reset-wrap 0x3fffffff

# --- 7. rp1 ---
make_rp1() {
	name=$1
	parent_cells=$2
	ranges_val=$3
	compile_dts "$name" <<EOF
/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
	pcie@1000120000 {
		status = "okay";
		compatible = "brcm,bcm2712-pcie";
		#address-cells = <$parent_cells>;
		#size-cells = <2>;
		reg = <0x10 0x00120000 0 0x9310>;
		rp1 {
			compatible = "simple-bus";
			interrupt-controller;
			#address-cells = <2>;
			#size-cells = <1>;
			ranges = <$ranges_val>;
		};
	};
};
EOF
}
make_rp1 rp1-valid 3 "0 0 0x02000000 0 0 0x00400000"
make_rp1 rp1-zero 0 "0 0 0x00400000"
make_rp1 rp1-cap 4 "0 0 0x02000000 0 0 0 0x00400000"
make_rp1 rp1-wrap 0x3fffffff "0 0 0x02000000 0 0 0x00400000"

# Thin wrappers for the three static-only platform driver readers.
cat >"$WORK/wrap-vf2-crg.c" <<'EOF'
#include "src/drivers/platform/visionfive2/vf2-crg.c"

int
test_vf2_input_rate(
	const void *blob,
	size_t size,
	const char *compatible,
	const char *input,
	uint64_t *rate)
{
	uint32_t node;
	int error;
	static uint32_t dummy_reg;

	error = drv_fdt_open(&crg_tree, blob, size);
	if (error != 0)
		return error;
	error = drv_fdt_find_compatible(&crg_tree, compatible, 0U, &node);
	if (error != 0)
		return error;
	crg_instances[DRV_VF2_CRG_SYS].node = node;
	crg_instances[DRV_VF2_CRG_SYS].registers = (volatile uint8_t *)&dummy_reg;
	return input_rate(DRV_VF2_CRG_SYS, input, rate);
}

int
test_vf2_lookup_specifier(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *list,
	const char *cells_name,
	unsigned position,
	uint32_t *index)
{
	enum drv_vf2_crg crg;
	uint32_t syscrg_node;
	int error;
	static uint32_t dummy_reg;

	error = drv_fdt_find_compatible(fdt, "starfive,jh7110-syscrg", 0U, &syscrg_node);
	if (error != 0)
		return error;
	crg_instances[DRV_VF2_CRG_SYS].node = syscrg_node;
	crg_instances[DRV_VF2_CRG_SYS].registers = (volatile uint8_t *)&dummy_reg;
	return lookup_specifier(fdt, node, list, cells_name, position, &crg, index);
}
EOF

cat >"$WORK/wrap-hdmi-audio.c" <<'EOF'
#include "src/drivers/platform/rpi5/rpi5-hdmi-audio.c"

int
test_hdmi_einval(
	void)
{
	return EINVAL;
}

int
test_hdmi_find_entry(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *list,
	const char *cells,
	unsigned wanted,
	uint32_t *provider,
	uint32_t *argument)
{
	return find_entry(fdt, node, list, cells, wanted, provider, argument);
}
EOF

cat >"$WORK/wrap-rpi5-pcie.c" <<'EOF'
#include "src/drivers/platform/rpi5/rpi5-pcie.c"

int
test_pcie_find_reset(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *name,
	uint32_t *controller,
	uint32_t *line)
{
	return find_reset(fdt, node, name, controller, line);
}
EOF

CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections -fsanitize=address,undefined -fno-sanitize-recover=all"
INCLUDES="-I$ROOT/include -I$ROOT/src -I$ROOT"

"$CC" $CFLAGS $INCLUDES -c "$ROOT/src/drivers/generic/fdt.c" -o "$WORK/fdt.o"
"$CC" $CFLAGS $INCLUDES -c "$ROOT/src/drivers/pci/pci-ecam-fdt.c" -o "$WORK/pci-ecam-fdt.o"
"$CC" $CFLAGS $INCLUDES -c "$ROOT/src/drivers/pci/pci-plda.c" -o "$WORK/pci-plda.o"
"$CC" $CFLAGS $INCLUDES -c "$ROOT/src/drivers/pci/pci-brcmstb.c" -o "$WORK/pci-brcmstb.o"
"$CC" $CFLAGS $INCLUDES -c "$ROOT/src/drivers/platform/rpi5/rp1.c" -o "$WORK/rp1.o"
"$CC" $CFLAGS $INCLUDES -c "$WORK/wrap-vf2-crg.c" -o "$WORK/wrap-vf2-crg.o"
"$CC" $CFLAGS -DKERN_UAPI_NATIVE -D_POSIX_C_SOURCE=0 $INCLUDES -c "$WORK/wrap-hdmi-audio.c" -o "$WORK/wrap-hdmi-audio.o"
"$CC" $CFLAGS $INCLUDES -c "$WORK/wrap-rpi5-pcie.c" -o "$WORK/wrap-rpi5-pcie.o"
"$CC" $CFLAGS $INCLUDES -c "$ROOT/tests/dtb-cells-bounds-host-test.c" -o "$WORK/test.o"

"$CC" $CFLAGS -Wl,--gc-sections \
	"$WORK/test.o" "$WORK/fdt.o" \
	"$WORK/pci-ecam-fdt.o" "$WORK/pci-plda.o" "$WORK/pci-brcmstb.o" "$WORK/rp1.o" \
	"$WORK/wrap-vf2-crg.o" "$WORK/wrap-hdmi-audio.o" "$WORK/wrap-rpi5-pcie.o" \
	-o "$WORK/dtb-cells-bounds-host-test"

timeout 60 "$WORK/dtb-cells-bounds-host-test" "$WORK"
