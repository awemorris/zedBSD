#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Runs zedBSD mp1 peripheral drivers against Verilator-compiled RTL.
#   sh tests/mp1-rtl/run.sh RTL_DIR OUTDIR [uart|sdio]...
# Exit codes:
#   0  all requested blocks passed
#   1  a build or test failed
#   77 not run (missing verilator, RTL_DIR, or block RTL)
set -eu

if [ $# -lt 2 ]; then
	echo "usage: sh tests/mp1-rtl/run.sh RTL_DIR OUTDIR [uart|sdio]..." >&2
	exit 1
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd)
rtl_dir=$1
outdir=$2
shift 2

if [ $# -eq 0 ]; then
	blocks="uart sdio"
else
	blocks="$*"
fi

VERILATOR=${VERILATOR:-$(command -v verilator 2>/dev/null || echo /home/awe/.local/bin/verilator)}
if [ ! -x "$VERILATOR" ]; then
	echo "NOT RUN: verilator not found"
	exit 77
fi

if [ ! -d "$rtl_dir" ]; then
	echo "NOT RUN: RTL_DIR does not exist: $rtl_dir"
	exit 77
fi

JOBS=${JOBS:-1}
MP1_MMC_SOURCE=${MP1_MMC_SOURCE:-$root/src/drivers/platform/mp1/mp1-mmc.c}
mkdir -p "$outdir"

find_rtl_dir() {
	env_val=$1
	p1=$2
	p2=$3
	if [ -n "$env_val" ] && [ -d "$env_val" ]; then
		echo "$env_val"
		return 0
	fi
	if [ -d "$rtl_dir/$p1" ]; then
		echo "$rtl_dir/$p1"
		return 0
	fi
	if [ -d "$rtl_dir/$p2" ]; then
		echo "$rtl_dir/$p2"
		return 0
	fi
	return 1
}

run_uart() {
	dir=$(find_rtl_dir "${MP1_RTL_UART:-}" "rtl/soc/mp1/uart" "rtl/periph/uart" || true)
	if [ -z "$dir" ]; then
		echo "NOT RUN: UART RTL directory not found under $rtl_dir"
		exit 77
	fi
	if ! grep -rq "module mp_uart16550" "$dir"/*.v 2>/dev/null; then
		echo "NOT RUN: module mp_uart16550 not found in $dir"
		exit 77
	fi
	echo "uart RTL: $dir"

	cc -std=gnu99 -O2 -Wall -Wextra -Werror \
		-I"$root/include" -I"$root/src" -I"$root/tests/mp1-rtl" \
		-c "$root/tests/mp1-rtl/kernel-fakes.c" -o "$outdir/uart-fakes.o" || exit 1
	cc -std=gnu99 -O2 -Wall -Wextra -Werror \
		-I"$root/include" -I"$root/src" \
		-c "$root/src/drivers/generic/fdt.c" -o "$outdir/uart-fdt.o" || exit 1
	cc -std=gnu99 -O2 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE -DKERN_HEADER_DRIVER_ONLY \
		-I"$root/include" -I"$root/src" \
		-c "$root/src/drivers/serial/uart-line.c" -o "$outdir/uart-line.o" || exit 1
	cc -std=gnu99 -O2 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE -DKERN_HEADER_DRIVER_ONLY \
		-I"$root/include" -I"$root/src" \
		-c "$root/src/drivers/serial/ns16550.c" -o "$outdir/ns16550.o" || exit 1

	"$VERILATOR" --cc --exe --build -j "$JOBS" -O2 \
		-Wno-fatal -Wno-lint -Wno-PINMISSING \
		--x-assign 0 --x-initial 0 \
		--top-module mp_uart16550 --Mdir "$outdir/obj_uart" \
		-CFLAGS "-std=c++17 -O2 -Wall -Wextra -Werror -I$root/include -I$root/src -I$root/tests/mp1-rtl" \
		-LDFLAGS "$outdir/uart-fakes.o $outdir/uart-fdt.o $outdir/uart-line.o $outdir/ns16550.o" \
		"$dir"/*.v "$root/tests/mp1-rtl/bridge.cpp" "$root/tests/mp1-rtl/uart.cpp" || exit 1

	"$outdir/obj_uart/Vmp_uart16550" || exit 1
}

run_sdio() {
	dir=$(find_rtl_dir "${MP1_RTL_SDIO:-}" "rtl/soc/mp1/sdio" "rtl/periph/sdio" || true)
	if [ -z "$dir" ]; then
		echo "NOT RUN: SDIO RTL directory not found under $rtl_dir"
		exit 77
	fi
	if ! grep -rq "module mp_sdio" "$dir"/*.v 2>/dev/null; then
		echo "NOT RUN: module mp_sdio not found in $dir"
		exit 77
	fi
	echo "sdio RTL: $dir"

	cc -std=gnu99 -O2 -Wall -Wextra -Werror \
		-I"$root/include" -I"$root/src" -I"$root/tests/mp1-rtl" \
		-c "$root/tests/mp1-rtl/kernel-fakes.c" -o "$outdir/sdio-fakes.o" || exit 1
	cc -std=gnu99 -O2 -Wall -Wextra -Werror \
		-I"$root/include" -I"$root/src" \
		-c "$root/src/drivers/generic/fdt.c" -o "$outdir/sdio-fdt.o" || exit 1
	cc -std=gnu99 -O2 -Wall -Wextra -Werror \
		-I"$root/include" -I"$root/src" \
		-c "$root/src/drivers/mmc/sd-card.c" -o "$outdir/sd-card.o" || exit 1
	cc -std=gnu99 -O2 -Wall -Wextra -Werror \
		-I"$root/include" -I"$root/src" \
		-c "$MP1_MMC_SOURCE" -o "$outdir/mp1-mmc.o" || exit 1

	"$VERILATOR" --cc --exe --build -j "$JOBS" -O2 \
		-Wno-fatal -Wno-lint -Wno-PINMISSING \
		--x-assign 0 --x-initial 0 \
		--top-module mp_sdio --Mdir "$outdir/obj_sdio" \
		-CFLAGS "-std=c++17 -O2 -Wall -Wextra -Werror -I$root/include -I$root/src -I$root/tests/mp1-rtl" \
		-LDFLAGS "$outdir/sdio-fakes.o $outdir/sdio-fdt.o $outdir/sd-card.o $outdir/mp1-mmc.o" \
		"$dir"/*.v "$root/tests/mp1-rtl/bridge.cpp" "$root/tests/mp1-rtl/sdio.cpp" || exit 1

	"$outdir/obj_sdio/Vmp_sdio" || exit 1
}

for blk in $blocks; do
	case "$blk" in
	uart) run_uart ;;
	sdio) run_sdio ;;
	*)
		echo "NOT RUN: unsupported block '$blk'"
		exit 77
		;;
	esac
done
