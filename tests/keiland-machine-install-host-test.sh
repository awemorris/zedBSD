#!/bin/sh
# Host test for machine time zone reading, install stub, system view, and
# manager version 40 vs 41 wire behavior under ASan and UBSan.
#   sh tests/keiland-machine-install-host-test.sh [OUTPUT]
# Last line: keiland-machine-install-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."
top=$(pwd -P)
base=${1:-"$top/build/tmp/keiland-machine-install-host"}
mkdir -p "$base"
out=$(mktemp -d "$base/run-XXXXXX")
mkdir -p "$out/include/keiland" "$out/include/wayland" "$out/work"
cp include/libc/keiland/keiland*.h "$out/include/keiland/"
# system.c reads the window's header, which needs the tree's xdg-shell header over the host's wayland headers.
cp include/libc/xdg-shell-client-protocol.h "$out/include/"
cp include/libc/wayland/xdg-shell-client-protocol.h "$out/include/wayland/"
printf '#include <wayland-client-core.h>\n' > "$out/include/wayland/wayland-client-core.h"
printf '#include <wayland-client-protocol.h>\n' > "$out/include/wayland/wayland-client-protocol.h"
${CC:-cc} -std=gnu99 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
	-I. -I"$out/include" \
	tests/keiland-machine-install-host-test.c \
	userland/desktop/wayland/backend/machine/time-zone.c \
	userland/desktop/wayland/backend/unsupported/install-unsupported.c \
	userland/desktop/libkeiland/system/system.c \
	userland/desktop/libkeiland/system/system-view.c \
	userland/desktop/libkeiland/system/system-protocol.c \
	-lwayland-server -lwayland-client -lpthread \
	-o "$out/keiland-machine-install-host-test"
if ASAN_OPTIONS=detect_leaks=0 timeout 60 "$out/keiland-machine-install-host-test" "$out/work"; then
	echo "keiland-machine-install-host-test: PASS"
else
	echo "keiland-machine-install-host-test: FAIL"
	exit 1
fi
