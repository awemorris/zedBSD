#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-clipboard-items-host-test.c against it, from the top of the tree.
# MIKUSCAPE_LINUX_BUILD names another build of it, and MIKUSCAPE_LINUX_SANITIZE
# builds both with a sanitizer (with another build directory than the plain one).
# Last line: browser-clipboard-items-host-test: PASS or FAIL.
#   sh tests/browser-clipboard-items-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-clipboard-items}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
case $build in
/*) lib=$build/lib ;;
*) lib=$PWD/$build/lib ;;
esac
sanitize=${MIKUSCAPE_LINUX_SANITIZE:-}
san_flags=
if [ -n "$sanitize" ]; then
	san_flags="-fsanitize=$sanitize -fno-omit-frame-pointer -shared-libsan"
	runtime=$(${CC:-clang} -print-file-name=libclang_rt.asan-x86_64.so 2>/dev/null)
	export LD_LIBRARY_PATH="$(dirname -- "$runtime")${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" MIKUSCAPE_LINUX_BUILD="$build" \
    MIKUSCAPE_LINUX_SANITIZE="$sanitize" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
# shellcheck disable=SC2086
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $san_flags \
    -Iapps/keiland/include -I. tests/browser-clipboard-items-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 300 "$out/test" "$out"
