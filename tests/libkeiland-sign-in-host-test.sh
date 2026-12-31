#!/bin/sh
# Host test for libkeiland's sign-in calls (kl_system_account_pin_state and
# kl_system_account_change) against a fake compositor, under ASan and UBSan.
# The tree's keiland headers and its xdg-shell header (which reaches the
# host's wayland headers through two forwarding headers) are copied into the
# output's include directory; the tree's wayland-client.h is zedBSD's, the
# host's is the one to link with.
#   sh tests/libkeiland-sign-in-host-test.sh [OUTPUT]
# Last line: libkeiland-sign-in-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."
top=$(pwd -P)
base=${1:-"$top/build/tmp/libkeiland-sign-in-host"}
mkdir -p "$base"
out=$(mktemp -d "$base/run-XXXXXX")
mkdir -p "$out/include/keiland" "$out/include/wayland"
cp include/libc/keiland/keiland*.h "$out/include/keiland/"
cp include/libc/xdg-shell-client-protocol.h "$out/include/"
cp include/libc/wayland/xdg-shell-client-protocol.h "$out/include/wayland/"
printf '#include <wayland-client-core.h>\n' > "$out/include/wayland/wayland-client-core.h"
printf '#include <wayland-client-protocol.h>\n' > "$out/include/wayland/wayland-client-protocol.h"
if ! ${CC:-cc} -std=gnu99 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
	-I. -I"$out/include" \
	tests/libkeiland-sign-in-host-test.c \
	userland/desktop/libkeiland/system/system.c \
	userland/desktop/libkeiland/system/system-view.c \
	userland/desktop/libkeiland/system/system-protocol.c \
	-lwayland-server -lwayland-client -lpthread \
	-o "$out/libkeiland-sign-in-host-test"; then
	echo "libkeiland-sign-in-host-test: FAIL"
	exit 1
fi
if ASAN_OPTIONS=detect_leaks=0 timeout 60 "$out/libkeiland-sign-in-host-test"; then
	echo "libkeiland-sign-in-host-test: PASS"
else
	echo "libkeiland-sign-in-host-test: FAIL"
	exit 1
fi
