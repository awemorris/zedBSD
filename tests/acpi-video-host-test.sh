#!/bin/sh
# zedBSD
# Copyright (C) 2027 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs the host test of the ACPI display outputs' brightness keys
# (src/drivers/acpi/acpi-video.c) with ASan and UBSan.
set -eu
cd "$(dirname "$0")/.."
out=build/host-tests
mkdir -p "$out"
${CC:-cc} -std=gnu11 -g -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	tests/acpi-video-host-test.c -o "$out/acpi-video-host-test"
"$out/acpi-video-host-test"
