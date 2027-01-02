#!/bin/sh
# Builds and runs the host check of the bar's popups and of the frame of the
# system indicator's popup (userland/desktop/wayland/status-panel.c, with its
# other ways in, its drawing, its rules, its drawn parts and its top pages),
# under the sanitizers.
#
#   sh tests/bar-popups-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: bar-popups-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The frame is checked with pages under the top ones too, which the test puts
# into its table of pages: the copy under test differs only in that the table
# can be written.
sed 's/^static const struct kwl_status_page_ops \*const status_pages\[/static const struct kwl_status_page_ops *status_pages[/' \
	userland/desktop/wayland/status-panel.c > "$out/status-panel-under-test.c"
if ! grep -q '^static const struct kwl_status_page_ops \*status_pages\[' "$out/status-panel-under-test.c"; then
	echo "bar-popups: status-panel.c has no table of pages" >&2
	exit 1
fi

# The parts the check does not reach are dropped, or left without a body.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include -I"$out" \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/bar-popups-host-test.c \
	userland/desktop/wayland/status-rules.c \
	userland/desktop/wayland/status-draw.c \
	userland/desktop/wayland/status-frame.c \
	userland/desktop/wayland/status-input.c \
	userland/desktop/wayland/status-top.c \
	userland/desktop/wayland/plane.c \
	-lm -o "$out/bar-popups"
timeout 60 "$out/bar-popups" "$out/bar-popups.log"
