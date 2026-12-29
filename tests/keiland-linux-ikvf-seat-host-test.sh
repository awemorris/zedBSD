#!/bin/sh
# Builds and runs tests/keiland-linux-ikvf-seat-host-test.c against
# apps/keiland/linux/backend/seat-linux.c, apps/keiland/linux-ikvf/seat-ikvf.c,
# userland/desktop/wayland/backend/zedbsd/display-zedbsd.c and
# userland/desktop/wayland/os.c with stdin connected to a pipe.
# Also verifies a mutated copy returning ENOTSUP fails the test.
#   sh tests/keiland-linux-ikvf-seat-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."

out=${1:-build/tmp/keiland-linux-ikvf-seat}
mkdir -p "$out"

export ZEDBSD_DIRECT_PYTHON=1
export TMPDIR="$out"

# Prepare uapi and Vulkan header copies in the test build directory so the
# test never reads host /usr/include/vulkan headers.
make -f apps/keiland/linux-ikvf/Makefile KEILAND_LINUX_BUILD="$out/hdrs" prepare >/dev/null

# Create a regular file used to test direct input device open/close.
sample="$out/sample-device"
printf 'sample\n' > "$sample"

build_seat_test() {
	seat_src=$1
	bin_out=$2
	${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
		-ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=open \
		-I. -Iapps/keiland/include -Iuserland/desktop/wayland -I"$out/hdrs/include" \
		tests/keiland-linux-ikvf-seat-host-test.c \
		apps/keiland/linux/backend/seat-linux.c \
		"$seat_src" \
		userland/desktop/wayland/backend/zedbsd/display-zedbsd.c \
		userland/desktop/wayland/os.c \
		-o "$bin_out"
}

# Build and run the real seat-ikvf.c with stdin from a pipe.
build_seat_test apps/keiland/linux-ikvf/seat-ikvf.c "$out/test-real"
printf '' | timeout 60 "$out/test-real" "$sample"

# Build a mutated copy whose linux_logind_seat_open returns ENOTSUP and verify it fails.
/usr/bin/python3 - apps/keiland/linux-ikvf/seat-ikvf.c "$out/seat-ikvf-enotsup.c" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
with open(src, "r", encoding="utf-8") as fh:
    text = fh.read()
marker = "/* Fails with ENODEV instead of ENOTSUP so the compositor aborts startup. */\n\treturn ENODEV;"
if marker not in text:
    raise SystemExit("mutation setup failed for seat-ikvf.c")
text = text.replace(marker, "/* Mutated to return ENOTSUP to verify the test catches it. */\n\treturn ENOTSUP;", 1)
with open(dst, "w", encoding="utf-8") as fh:
    fh.write(text)
PY

build_seat_test "$out/seat-ikvf-enotsup.c" "$out/test-mutated"
if printf '' | timeout 60 "$out/test-mutated" "$sample" >"$out/mutated.log" 2>&1; then
	echo "FAIL: mutated seat-ikvf (ENOTSUP) unexpectedly passed"
	exit 1
fi
echo "MUTATION_OK: seat-ikvf returning ENOTSUP failed as expected"
echo "PASS"
