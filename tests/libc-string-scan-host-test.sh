#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Cuts memchr() and strlen() out of the C library and compares them with byte
# loops, for 64-bit words and, where the host has the headers, 32-bit ones.
#
#   sh tests/libc-string-scan-host-test.sh

set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
work=$root/build/tmp/libc-string-scan
mkdir -p "$work"

# The word macros, the word type and the two functions with their return types.
{
	grep -E '^#define STRING_WORD_(SIZE|MASK|ONES|HIGHS) ' "$root/src/libc/string.c"
	grep '^typedef unsigned long string_word ' "$root/src/libc/string.c"
	awk '
	/^(memchr|strlen)\($/ { print held; printing = 1 }
	{ held = $0 }
	printing { print }
	printing && /^}/ { printing = 0 }
	' "$root/src/libc/string.c"
} > "$work/libc-string-scan-under-test.c"

flags="-std=c99 -O2 -Wall -Wextra -Werror -fno-builtin -I$work"
${CC:-cc} $flags "$root/tests/libc-string-scan-host-test.c" -o "$work/scan"
"$work/scan"
if ${CC:-cc} -m32 $flags "$root/tests/libc-string-scan-host-test.c" -o "$work/scan32" 2>/dev/null; then
	"$work/scan32"
fi
