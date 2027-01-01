#!/bin/sh
# Builds and runs, from the top of the tree, tests/sessiond-banner-host-test.c
# with sessiond's real main.c: the system's line on the text console before
# the first desktop of a boot.
#
#   sh tests/sessiond-banner-host-test.sh [BUILD_DIR]
#
# SESSIOND_MAIN_C names another copy of main.c.  Last line: PASS or FAIL.
# Copyright (C) 2026-2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
top=$(pwd)
out=${1:-build/tmp/sessiond-banner}
mkdir -p "$out/include/sys" || exit 1
[ -e "$out/include/uapi" ] || ln -s "$top/include/uapi" "$out/include/uapi" || exit 1

# The host's C library has no sysctl; the test gives the call.
printf '#include <stddef.h>\nint sysctlbyname(const char *, void *, size_t *, const void *, size_t);\n' > "$out/include/sys/sysctl.h" || exit 1

main_flag=
if [ -n "${SESSIOND_MAIN_C:-}" ]; then
	main_flag="-DSESSIOND_MAIN_C=\"$SESSIOND_MAIN_C\""
fi

# Sections and their collection leave out what of main.c the test does not reach.
flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections
    -I. -I$out/include -Iuserland/desktop/sessiond"
${CC:-cc} $flags $main_flag -Wl,--gc-sections tests/sessiond-banner-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
if ! timeout 30 "$out/test"; then
	echo "FAIL"
	exit 1
fi

echo "PASS"
