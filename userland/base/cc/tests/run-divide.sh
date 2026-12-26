#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Generates a C test program covering constant integer division and remainder
# across 8/16/32/64-bit signed and unsigned types with volatile dividends,
# compiles it with zcc (-O2 and -Os) and clang (-O0), runs the host x86_64
# binaries, and checks that all outputs match byte for byte.
#
# usage: sh run-divide.sh --zcc PATH --out DIR
#

set -u

usage="usage: sh run-divide.sh --zcc PATH --out DIR"

zcc=
out=
while [ $# -gt 0 ]; do
	if [ $# -lt 2 ]; then
		echo "$usage" >&2
		exit 2
	fi
	case $1 in
	--zcc) zcc=$2 ;;
	--out) out=$2 ;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
	shift 2
done

if [ -z "$zcc" ] || [ -z "$out" ]; then
	echo "$usage" >&2
	exit 2
fi
if [ ! -x "$zcc" ]; then
	echo "run-divide: no compiler at $zcc" >&2
	exit 2
fi

mkdir -p "$out"

/usr/bin/python3 - "$out/divide_prog.c" << 'PYEOF'
import sys

out_path = sys.argv[1]

# Representative and edge divisors: small, powers of 2, 2^k +/- 1..3, 3*2^k, 10*2^k,
# 64-bit s==0 (641, 274177), 64-bit M>=2^64 fallback (7, 19, 107), near-max, min, negative.
u8_divs = [1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 13, 15, 16, 17, 31, 32, 64, 127, 128, 129, 254, 255]
s8_divs = [1, 2, 3, 4, 5, 7, 8, 10, 16, 64, 126, 127, -2, -3, -4, -5, -7, -8, -10, -16, -64, -127, -128]

u16_divs = [1, 2, 3, 5, 7, 8, 10, 16, 100, 1000, 32767, 32768, 32769, 65534, 65535]
s16_divs = [1, 2, 3, 5, 7, 8, 10, 100, 16384, 32766, 32767, -2, -3, -7, -8, -10, -100, -16384, -32767, -32768]

u32_divs = [
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 17, 19, 25, 100, 107, 641, 1000,
    65535, 65536, 65537, 1000000, 0x7ffffffe, 0x7fffffff, 0x80000000, 0x80000001,
    0xfffffffe, 0xffffffff, 3 * (1 << 29), 10 * (1 << 27),
]
s32_divs = [
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 13, 17, 19, 100, 1000, 65536, 1000000,
    0x3fffffff, 0x40000000, 0x7ffffffe, 0x7fffffff,
    -2, -3, -4, -5, -7, -8, -10, -13, -100, -65536, -0x40000000, -0x7fffffff, -0x80000000,
]

u64_divs = [
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 17, 19, 25, 100, 107, 641, 1000,
    274177, 6700417, 1000000000, 0xffffffff, 0x100000000, 0x100000001,
    3 * (1 << 60), 10 * (1 << 59),
    (1 << 63) - 1, 1 << 63, (1 << 63) + 1,
    (1 << 64) - 2, (1 << 64) - 1,
]
s64_divs = [
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 17, 19, 100, 641, 1000,
    1000000000, (1 << 32), (1 << 62), (1 << 63) - 2, (1 << 63) - 1,
    -2, -3, -4, -5, -7, -8, -10, -13, -19, -100, -1000000000,
    -(1 << 62), -((1 << 63) - 1), -(1 << 63),
]

lines = []
lines.append("int printf(const char *fmt, ...);")
lines.append("typedef unsigned char u8;")
lines.append("typedef signed char s8;")
lines.append("typedef unsigned short u16;")
lines.append("typedef short s16;")
lines.append("typedef unsigned int u32;")
lines.append("typedef int s32;")
lines.append("typedef unsigned long u64;")
lines.append("typedef long s64;")
lines.append("")
lines.append("static u64 hash = 0xcbf29ce484222325UL;")
lines.append("static void mix(u64 v) { hash ^= v; hash *= 0x100000001b3UL; }")
lines.append("static u64 rng = 0x51a7f3c9d2e40b17UL;")
lines.append("static u64 next_r(void) { u64 x = rng; x ^= x >> 12; x ^= x << 25; x ^= x >> 27; rng = x; return x * 0x2545f4914f6cdd1dUL; }")
lines.append("")

def emit_group(prefix, ctype, divs, fmt_div, is_signed, bits):
    for i, d in enumerate(divs):
        if is_signed and d == -(1 << (bits - 1)):
            d_lit = f"(-({ctype})0x{(1 << (bits - 1)) - 1:x}{'UL' if bits == 64 else 'U'} - 1)"
        elif d < 0:
            d_lit = f"(-({ctype}){-d}{'UL' if bits == 64 else 'U'})"
        else:
            d_lit = f"(({ctype})0x{d:x}{'UL' if bits == 64 else 'U'})"
        lines.append(f"static void {prefix}_{i}(volatile {ctype} *p) {{")
        lines.append(f"    {ctype} x = *p;")
        lines.append(f"    {ctype} q = x / {d_lit};")
        lines.append(f"    {ctype} r = x % {d_lit};")
        lines.append(f"    mix((u64)(u{bits})q);")
        lines.append(f"    mix((u64)(u{bits})r);")
        lines.append("}")

emit_group("fu8", "u8", u8_divs, "u", False, 8)
emit_group("fs8", "s8", s8_divs, "d", True, 8)
emit_group("fu16", "u16", u16_divs, "u", False, 16)
emit_group("fs16", "s16", s16_divs, "d", True, 16)
emit_group("fu32", "u32", u32_divs, "u", False, 32)
emit_group("fs32", "s32", s32_divs, "d", True, 32)
emit_group("fu64", "u64", u64_divs, "lu", False, 64)
emit_group("fs64", "s64", s64_divs, "ld", True, 64)

lines.append("int main(void) {")
lines.append("    int i;")
lines.append("    static const u64 edges[] = {")
lines.append("        0UL, 1UL, 2UL, 3UL, 7UL, 8UL, 9UL, 10UL, 15UL, 16UL, 127UL, 128UL, 129UL, 255UL,")
lines.append("        32767UL, 32768UL, 65535UL, 0x7fffffffUL, 0x80000000UL, 0x80000001UL, 0xfffffffeUL, 0xffffffffUL,")
lines.append("        0x7fffffffffffffffUL, 0x8000000000000000UL, 0x8000000000000001UL, 0xfffffffffffffffeUL, 0xffffffffffffffffUL")
lines.append("    };")
lines.append("    for (i = 0; i < 256; i++) {")
lines.append("        volatile u8 vu8 = (u8)i;")
lines.append("        volatile s8 vs8 = (s8)i;")
for i in range(len(u8_divs)):
    lines.append(f"        fu8_{i}(&vu8);")
for i in range(len(s8_divs)):
    lines.append(f"        fs8_{i}(&vs8);")
lines.append("    }")
lines.append("    for (i = 0; i < (int)(sizeof(edges) / sizeof(edges[0])) + 64; i++) {")
lines.append("        u64 v = (i < (int)(sizeof(edges) / sizeof(edges[0]))) ? edges[i] : next_r();")
lines.append("        volatile u16 vu16 = (u16)v;")
lines.append("        volatile s16 vs16 = (s16)v;")
lines.append("        volatile u32 vu32 = (u32)v;")
lines.append("        volatile s32 vs32 = (s32)v;")
lines.append("        volatile u64 vu64 = v;")
lines.append("        volatile s64 vs64 = (s64)v;")
for i in range(len(u16_divs)):
    lines.append(f"        fu16_{i}(&vu16);")
for i in range(len(s16_divs)):
    lines.append(f"        fs16_{i}(&vs16);")
for i in range(len(u32_divs)):
    lines.append(f"        fu32_{i}(&vu32);")
for i in range(len(s32_divs)):
    lines.append(f"        fs32_{i}(&vs32);")
for i in range(len(u64_divs)):
    lines.append(f"        fu64_{i}(&vu64);")
for i in range(len(s64_divs)):
    lines.append(f"        fs64_{i}(&vs64);")
lines.append("    }")
lines.append("    printf(\"%016lx\\n\", (unsigned long)hash);")
lines.append("    return 0;")
lines.append("}")

with open(out_path, "w") as f:
    f.write("\n".join(lines) + "\n")
PYEOF

if ! clang -std=c99 -w -O0 -o "$out/ref.bin" "$out/divide_prog.c"; then
	echo "run-divide: FAIL (clang -O0 build)"
	exit 1
fi
"$out/ref.bin" > "$out/ref.out" || { echo "run-divide: FAIL (ref run)"; exit 1; }

for level in O2 Os; do
	if ! "$zcc" -nostdinc -std=c99 -$level -c -o "$out/zcc-$level.o" "$out/divide_prog.c"; then
		echo "run-divide: FAIL (zcc -$level compile)"
		exit 1
	fi
	if ! clang -w -o "$out/zcc-$level.bin" "$out/zcc-$level.o"; then
		echo "run-divide: FAIL (zcc -$level link)"
		exit 1
	fi
	"$out/zcc-$level.bin" > "$out/zcc-$level.out" || { echo "run-divide: FAIL (zcc -$level run)"; exit 1; }
	if ! cmp -s "$out/ref.out" "$out/zcc-$level.out"; then
		echo "run-divide: FAIL (zcc -$level mismatch: ref=$(cat "$out/ref.out") got=$(cat "$out/zcc-$level.out"))"
		exit 1
	fi
done

echo "run-divide: PASS (O2 Os hash=$(cat "$out/ref.out"))"
exit 0
