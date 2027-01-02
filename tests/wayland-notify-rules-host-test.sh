#!/bin/sh
# Builds and runs the host check of the notifications' rules
# (userland/desktop/wayland/notify-rules.c, with notify.c and language.c
# over the catalogs of the tree), with ASan and UBSan.
#
#   sh tests/wayland-notify-rules-host-test.sh OUTDIR
#
# Nothing is removed.  The last line is "PASS" or "FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-notify-rules-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The parts the check does not reach are dropped, or left without a body.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
	-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-notify-rules-host-test.c \
	userland/desktop/wayland/notify.c userland/desktop/wayland/language.c \
	userland/desktop/libkeiland/translate.c \
	-o "$out/notify-rules"
timeout 60 "$out/notify-rules"
