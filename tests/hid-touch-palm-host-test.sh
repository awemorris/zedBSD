#!/bin/sh
# zedBSD
# Copyright (C) 2027 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs the host test of a touch pad's palms in the touch state
# machine (src/drivers/generic/hid-touch.c) with ASan and UBSan.
set -eu
cd "$(dirname "$0")/.."
out=build/host-tests
mkdir -p "$out"
${CC:-cc} -std=gnu11 -g -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	tests/hid-touch-palm-host-test.c src/drivers/generic/hid-touch.c \
	-o "$out/hid-touch-palm-host-test"
"$out/hid-touch-palm-host-test"
