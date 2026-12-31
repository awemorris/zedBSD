#!/bin/sh
# Host test of the keeping of a picture of the user's own for the wallpaper
# (userland/desktop/settings/wallpaper-own.c), with the address and undefined
# behavior sanitizers.
#
#   sh tests/settings-wallpaper-own-host-test.sh [OUTPUT]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."
top="$(pwd -P)"
base="${1:-$top/build/tmp/settings-wallpaper-own-host}"
mkdir -p "$base"
out="$(mktemp -d "$base/run-XXXXXX")"
mkdir -p "$out/files"

${CC:-cc} -O1 -g -std=gnu89 -Wall -Wextra -Werror -D_GNU_SOURCE -I. \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-c userland/desktop/settings/wallpaper-own.c -o "$out/wallpaper-own.o"
${CC:-cc} -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation -D_GNU_SOURCE -I. \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	tests/settings-wallpaper-own-host-test.c "$out/wallpaper-own.o" -o "$out/own-test"

timeout 60 "$out/own-test" "$out/files"
echo "settings-wallpaper-own-host-test: PASS"
