#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The compositor's settings written more than once in a session (userland/desktop/wayland/settings-store.c).
#   sh tests/wayland-settings-save-host-test.sh

set -eu
cd "$(dirname "$0")/.."
out=build/tmp/wayland-settings-save
mkdir -p "$out/home/.config/keiland"
: > "$out/home/.config/keiland/desktop.conf"
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -g -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland \
	tests/wayland-settings-save-host-test.c userland/desktop/wayland/settings-store.c \
	userland/desktop/settings-keys/settings-keys.c -pthread -o "$out/test"
"$out/test" "$PWD/$out/home"
