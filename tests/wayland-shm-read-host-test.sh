#!/bin/sh
# Builds and runs the host check of how a wl_shm buffer's rows are read from
# its pool's file (userland/desktop/wayland/shm.c), with the address and
# undefined-behaviour sanitizers.  No Vulkan device is needed.
#
#   sh tests/wayland-shm-read-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-shm-read}
CC=${CC:-cc}

mkdir -p "$WORK"
cd "$ROOT"

# The test takes shm.c itself with the Linux backend; what the copy does not reach is left unresolved.
$CC -std=gnu11 -D_GNU_SOURCE -DTEST_SHM_HUGE_CHECK -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all -Wl,--wrap=fstatfs \
    tests/wayland-shm-read-host-test.c \
    apps/keiland/linux/backend/shared-memory-linux.c \
    -o "$WORK/shm-read"
"$WORK/shm-read"

# The same check with the POSIX backend.
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-shm-read-host-test.c \
    userland/desktop/wayland/backend/shared-memory/shared-memory-posix.c \
    -o "$WORK/shm-read-posix"
"$WORK/shm-read-posix"
