#!/bin/sh
# zedBSD
# Copyright (C) 2027 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs the host test of what hid.touch-log=1 logs of a touch pad's
# fingers (src/drivers/generic/hid-input.c).  The kernel's HID files are
# compiled freestanding as the kernel compiles them; the test supplies the
# input layer, the log and the boot parameters.
set -eu
cd "$(dirname "$0")/.."
out=build/host-tests/hid-touch-log
mkdir -p "$out"
cc=${CC:-clang}
kflags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdlibinc -fno-builtin \
	-ffunction-sections -fdata-sections -D__ZEDBSD__ -DKERN_USER_ABI_LP64 -Iinclude -Isrc"
for file in hid-report hid-digitizer hid-touch hid-input; do
	$cc $kflags -c "src/drivers/generic/$file.c" -o "$out/$file.o"
done
$cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Iinclude -c tests/hid-touch-log-host-test.c -o "$out/test.o"
$cc -Wl,--gc-sections "$out/test.o" "$out/hid-report.o" "$out/hid-digitizer.o" "$out/hid-touch.o" \
	"$out/hid-input.o" -o "$out/hid-touch-log-host-test"
"$out/hid-touch-log-host-test"
