#!/bin/sh
# Builds and runs tests/imageview-transparent-host-test.c from the top of the tree
# (keiland-preview built from the tree, which reads the picture).
#   sh tests/imageview-transparent-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 2
. tests/preview-view-helper.sh
out="${1:-$(pwd -P)/build/tmp/imageview-transparent}"
P=userland/desktop/preview
mkdir -p "$out/runtime" || exit 2
# The temporary files of the callers' side go under the build directory.
XDG_RUNTIME_DIR="$out/runtime"
export XDG_RUNTIME_DIR
preview_view_helper "$out" "$out/keiland-preview" . || { head -5 "$out/build.log"; echo "FAIL (build of the helper)"; exit 2; }
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
    -I. -I"$out/include" -DKEILAND_LIBEXECDIR="\"$out\"" \
    tests/imageview-transparent-host-test.c \
    userland/desktop/imageview/image.c \
    $P/client.c $P/view.c $P/view-read.c $P/linux/spawn.c \
    userland/desktop/picture/png-write.c \
    userland/base/libz/*.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 2; }
timeout 60 "$out/test" "$out"
