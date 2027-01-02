#!/bin/sh
# Builds and runs the host check of which fingers are a window's own
# (userland/desktop/libkeiland/ui/window.c).
#
#   sh tests/libkeiland-touch-foreign-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libkeiland-touch-foreign}
CC=${CC:-cc}

mkdir -p "$WORK"
cd "$ROOT"

# The libraries the checked paths do not reach are left unresolved.
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -I. -Iuserland/desktop/libkeiland/ui -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/libkeiland-touch-foreign-host-test.c \
    userland/desktop/libkeiland/ui/chrome-none.c \
    -o "$WORK/touch-foreign"
timeout 60 "$WORK/touch-foreign"
