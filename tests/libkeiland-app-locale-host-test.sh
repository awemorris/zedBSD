#!/bin/sh
# Builds and runs the host check of an application's language on a desktop
# that does not tell one (userland/desktop/libkeiland/ui/app.c).
#
#   sh tests/libkeiland-app-locale-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libkeiland-app-locale}
CC=${CC:-cc}

mkdir -p "$WORK"
cd "$ROOT"

# The libraries the checked paths do not reach are left unresolved.
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -I. -Iuserland/desktop/libkeiland/ui -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/libkeiland-app-locale-host-test.c \
    userland/desktop/libkeiland/translate.c \
    userland/desktop/libkeiland/ui/chrome-none.c \
    -o "$WORK/app-locale"
timeout 60 "$WORK/app-locale"
