#!/bin/sh
# Builds tests/browser-video-commit-host-test.c with the browser shell's
# present.c and video.c, with UBSan, and runs it, from the top of the tree.
# The Vulkan, the view and the window's video are the test's own; the calls
# the cases do not make are left unresolved.
# Last line: browser-video-commit-host-test: PASS or FAIL.
#   sh tests/browser-video-commit-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-video-commit-host-test
out=${1:-build/tmp/browser-video-commit}
shell=${SHELL_DIR:-userland/desktop/browser/shell}
mkdir -p "$out/include"
ln -sfn "$PWD/include/libc/vulkan" "$out/include/vulkan"
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=all \
    -I. -Iapps/keiland/include -Iuserland/desktop/browser -I"$out/include" \
    tests/browser-video-commit-host-test.c "$shell/present.c" "$shell/video.c" \
    -no-pie -Wl,--unresolved-symbols=ignore-all -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
