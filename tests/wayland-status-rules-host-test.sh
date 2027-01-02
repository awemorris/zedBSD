#!/bin/sh
# Builds and runs the host check of the measures of the system indicator's
# popup (userland/desktop/wayland/status-rules.c), under the sanitizers.
#
#   sh tests/wayland-status-rules-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-status-rules-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The rules reach nothing else, so nothing is left unresolved.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
	-fsanitize=address,undefined -fno-sanitize-recover=all -no-pie \
	tests/wayland-status-rules-host-test.c -o "$out/status-rules"
timeout 60 "$out/status-rules"
