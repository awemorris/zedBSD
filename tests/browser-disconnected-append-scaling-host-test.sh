#!/bin/sh
# Builds dom/select.c and dom/shadow.c with -finstrument-functions and verifies
# that bottom-up disconnected appendChild scales linearly (deterministic call
# counts, not wall clock).
# Last line: browser-disconnected-append-scaling-host-test: PASS or FAIL.
#   sh tests/browser-disconnected-append-scaling-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-disconnected-append-scaling}
mkdir -p "$out" || exit 1
cc=${CC:-cc}
san=${SAN_FLAGS:-}

$cc -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $san \
    -finstrument-functions \
    -Iuserland/desktop/libbrowser -Iapps/keiland/include -I. \
    -c userland/desktop/libbrowser/dom/select.c -o "$out/select.o" || {
	echo "browser-disconnected-append-scaling-host-test: FAIL (build select)"
	exit 1
}
$cc -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $san \
    -finstrument-functions \
    -Iuserland/desktop/libbrowser -Iapps/keiland/include -I. \
    -c userland/desktop/libbrowser/dom/shadow.c -o "$out/shadow.o" || {
	echo "browser-disconnected-append-scaling-host-test: FAIL (build shadow)"
	exit 1
}
$cc -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $san \
    -Iuserland/desktop/libbrowser -Iapps/keiland/include -I. \
    tests/browser-disconnected-append-scaling-host-test.c \
    "$out/select.o" "$out/shadow.o" -o "$out/test" || {
	echo "browser-disconnected-append-scaling-host-test: FAIL (link)"
	exit 1
}
timeout 60 "$out/test"
