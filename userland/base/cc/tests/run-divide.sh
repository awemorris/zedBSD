#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Generates a C test program covering constant integer division and remainder
# across 8/16/32/64-bit signed and unsigned types with volatile dividends
# (including per-divisor boundary dividends j*d-1, j*d, j*d+1 for 32/64-bit),
# and products with every constant power of two (as a factor and as the
# element size of an array), compiles it with zcc (-O2 and -Os) and clang (-O0), runs the host x86_64
# binaries and (when user-mode qemu-aarch64 / qemu-riscv64 are present)
# freestanding arm64 / riscv64 binaries, and checks that all outputs match
# byte for byte.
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

def format_lit(val, ctype, is_signed, bits):
    suffix = "UL" if bits == 64 else "U"
    if is_signed and val == -(1 << (bits - 1)):
        return f"(-({ctype})0x{(1 << (bits - 1)) - 1:x}{suffix} - 1)"
    if val < 0:
        return f"(-({ctype})0x{-val:x}{suffix})"
    return f"(({ctype})0x{val:x}{suffix})"

def boundary_dividends(d, is_signed, bits):
    vals = set()
    if not is_signed:
        min_v = 0
        max_v = (1 << bits) - 1
        qmax = max_v // d
        js = [1, 2, qmax // 2, qmax - 1, qmax]
        for j in js:
            if j < 1 or j > qmax:
                continue
            base = j * d
            for delta in (-1, 0, 1):
                cand = base + delta
                if min_v <= cand <= max_v:
                    vals.add(cand)
        return sorted(vals)

    min_v = -(1 << (bits - 1))
    max_v = (1 << (bits - 1)) - 1
    ad = -d if d < 0 else d

    # Positive multiples m * |d| within [min_v, max_v].
    qp_max = max_v // ad
    if qp_max >= 1:
        for m in (1, 2, qp_max // 2, qp_max - 1, qp_max):
            if m < 1 or m > qp_max:
                continue
            base = m * ad
            for delta in (-1, 0, 1):
                cand = base + delta
                if min_v <= cand <= max_v:
                    vals.add(cand)

    # Negative multiples -m * |d| within [min_v, max_v].
    qn_max = (-min_v) // ad
    if qn_max >= 1:
        for m in (1, 2, qn_max // 2, qn_max - 1, qn_max):
            if m < 1 or m > qn_max:
                continue
            base = -m * ad
            for delta in (-1, 0, 1):
                cand = base + delta
                if min_v <= cand <= max_v:
                    vals.add(cand)

    # Always include the signed minimum value and its neighbor (skipping min_v / -1).
    if d != -1:
        vals.add(min_v)
    if min_v + 1 <= max_v:
        vals.add(min_v + 1)

    return sorted(vals)

lines = []
lines.append("#ifdef FREESTANDING")
lines.append("extern void out_bytes(const char *buf, unsigned long len);")
lines.append("#else")
lines.append("int printf(const char *fmt, ...);")
lines.append("#endif")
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
lines.append("#ifdef FREESTANDING")
lines.append("static void print_hash(u64 v) {")
lines.append("    static const char hex[] = \"0123456789abcdef\";")
lines.append("    char buf[17];")
lines.append("    int i;")
lines.append("    for (i = 0; i < 16; i++) buf[i] = hex[(v >> (60 - i * 4)) & 15UL];")
lines.append("    buf[16] = '\\n';")
lines.append("    out_bytes(buf, 17UL);")
lines.append("}")
lines.append("#else")
lines.append("static void print_hash(u64 v) {")
lines.append("    printf(\"%016lx\\n\", (unsigned long)v);")
lines.append("}")
lines.append("#endif")
lines.append("")

def emit_group(prefix, ctype, divs, is_signed, bits, with_boundaries):
    for i, d in enumerate(divs):
        d_lit = format_lit(d, ctype, is_signed, bits)
        lines.append(f"static void {prefix}_{i}(volatile {ctype} *p) {{")
        lines.append(f"    {ctype} x = *p;")
        lines.append(f"    {ctype} q = x / {d_lit};")
        lines.append(f"    {ctype} r = x % {d_lit};")
        lines.append(f"    mix((u64)(u{bits})q);")
        lines.append(f"    mix((u64)(u{bits})r);")
        lines.append("}")
        if with_boundaries:
            bvals = boundary_dividends(d, is_signed, bits)
            lits = ", ".join(format_lit(v, ctype, is_signed, bits) for v in bvals)
            lines.append(f"static void {prefix}_{i}_bounds(void) {{")
            lines.append(f"    static const {ctype} vals[] = {{ {lits} }};")
            lines.append("    unsigned k;")
            lines.append("    for (k = 0; k < (unsigned)(sizeof(vals) / sizeof(vals[0])); k++) {")
            lines.append(f"        volatile {ctype} v = vals[k];")
            lines.append(f"        {prefix}_{i}(&v);")
            lines.append("    }")
            lines.append("}")

emit_group("fu8", "u8", u8_divs, False, 8, False)
emit_group("fs8", "s8", s8_divs, True, 8, False)
emit_group("fu16", "u16", u16_divs, False, 16, False)
emit_group("fs16", "s16", s16_divs, True, 16, False)
emit_group("fu32", "u32", u32_divs, False, 32, True)
emit_group("fs32", "s32", s32_divs, True, 32, True)
emit_group("fu64", "u64", u64_divs, False, 64, True)
emit_group("fs64", "s64", s64_divs, True, 64, True)

# Every product keeps its type's conversion to 64 bits, so that a wrong
# extension of a 32-bit product shows.  Signed products stay in range.
def emit_products(prefix, ctype, is_signed, bits):
    calls = []
    top = (1 << (bits - 1)) - 1 if is_signed else (1 << bits) - 1
    low = -top - 1 if is_signed else 0
    factors = [1 << k for k in range(bits - 1 if is_signed else bits)]
    if is_signed:
        factors += [-(1 << k) for k in range(bits)]
    for i, f in enumerate(factors):
        vals = [0, 1, 2, 3, top // abs(f), top // abs(f) - 1]
        if is_signed:
            vals += [-v for v in vals] + [-(-low // abs(f))]
            vals = [v for v in vals if low <= v * f <= top]
        else:
            vals += [top // f + 1, 1 << (bits - 1), (1 << (bits - 1)) - 1, top - 1, top, top // 3]
        vals = sorted({v for v in vals if low <= v <= top})
        flit = format_lit(f, ctype, is_signed, bits)
        lits = ", ".join(format_lit(v, ctype, is_signed, bits) for v in vals)
        lines.append(f"static void {prefix}_{i}(void) {{")
        lines.append(f"    static const {ctype} vals[] = {{ {lits} }};")
        lines.append("    unsigned k;")
        lines.append("    for (k = 0; k < (unsigned)(sizeof(vals) / sizeof(vals[0])); k++) {")
        lines.append(f"        volatile {ctype} v = vals[k];")
        lines.append(f"        {ctype} x = v;")
        lines.append(f"        mix((u64)(x * {flit}));")
        lines.append(f"        mix((u64)({flit} * x));")
        lines.append("    }")
        lines.append("}")
        calls.append(f"    {prefix}_{i}();")
    return calls

product_calls = emit_products("mu32", "u32", False, 32)
product_calls += emit_products("ms32", "s32", True, 32)
product_calls += emit_products("mu64", "u64", False, 64)
product_calls += emit_products("ms64", "s64", True, 64)

# An index that is negative, or needs all 32 bits, before it is scaled.
for size in (2, 4, 8, 16, 32, 4096):
    lines.append(f"struct e{size} {{ char bytes[{size}]; }};")
    lines.append(f"static void index_{size}(struct e{size} *a, volatile s32 *sp, volatile u32 *up) {{")
    lines.append("    s32 s = *sp;")
    lines.append("    u32 u = *up;")
    lines.append("    mix((u64)((char *)&a[s] - (char *)a));")
    lines.append("    mix((u64)((char *)&a[u] - (char *)a));")
    lines.append("}")
    lines.append(f"static void indices_{size}(void) {{")
    lines.append("    static const s32 vals[] = { 0, 1, -1, 2, -2, 1000, -1000, 0x7fffffff, -0x7fffffff, -0x7fffffff - 1 };")
    lines.append("    static u64 origin[4];")
    lines.append("    unsigned k;")
    lines.append("    for (k = 0; k < (unsigned)(sizeof(vals) / sizeof(vals[0])); k++) {")
    lines.append("        volatile s32 s = vals[k];")
    lines.append("        volatile u32 u = (u32)vals[k];")
    lines.append(f"        index_{size}((struct e{size} *)(void *)origin, &s, &u);")
    lines.append("    }")
    lines.append("}")
    product_calls.append(f"    indices_{size}();")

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
for i in range(len(u32_divs)):
    lines.append(f"    fu32_{i}_bounds();")
for i in range(len(s32_divs)):
    lines.append(f"    fs32_{i}_bounds();")
for i in range(len(u64_divs)):
    lines.append(f"    fu64_{i}_bounds();")
for i in range(len(s64_divs)):
    lines.append(f"    fs64_{i}_bounds();")
lines.extend(product_calls)
lines.append("    print_hash(hash);")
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
		echo "run-divide: FAIL (zcc x86_64 -$level compile)"
		exit 1
	fi
	if ! clang -w -o "$out/zcc-$level.bin" "$out/zcc-$level.o"; then
		echo "run-divide: FAIL (zcc x86_64 -$level link)"
		exit 1
	fi
	"$out/zcc-$level.bin" > "$out/zcc-$level.out" || { echo "run-divide: FAIL (zcc x86_64 -$level run)"; exit 1; }
	if ! cmp -s "$out/ref.out" "$out/zcc-$level.out"; then
		echo "run-divide: FAIL (zcc x86_64 -$level mismatch: ref=$(cat "$out/ref.out") got=$(cat "$out/zcc-$level.out"))"
		exit 1
	fi
done

passed="x86_64"
skipped=""

run_qemu_arch() {
	arch=$1
	qemu_bin=$2
	clang_target=$3
	start_asm=$4

	if ! command -v "$qemu_bin" >/dev/null 2>&1; then
		echo "run-divide: SKIP $arch ($qemu_bin not found; not counted as PASS)"
		if [ -z "$skipped" ]; then
			skipped="$arch"
		else
			skipped="$skipped,$arch"
		fi
		return 0
	fi
	if ! command -v ld.lld >/dev/null 2>&1; then
		echo "run-divide: SKIP $arch (ld.lld not found; not counted as PASS)"
		if [ -z "$skipped" ]; then
			skipped="$arch"
		else
			skipped="$skipped,$arch"
		fi
		return 0
	fi

	if ! clang --target="$clang_target" -c -o "$out/start-$arch.o" "$start_asm"; then
		echo "run-divide: FAIL ($arch start assemble)"
		exit 1
	fi

	for level in O2 Os; do
		if ! "$zcc" --target "$arch" -nostdinc -std=c99 -DFREESTANDING -$level -c -o "$out/zcc-$arch-$level.o" "$out/divide_prog.c"; then
			echo "run-divide: FAIL (zcc $arch -$level compile)"
			exit 1
		fi
		if ! ld.lld -static -o "$out/zcc-$arch-$level.bin" "$out/start-$arch.o" "$out/zcc-$arch-$level.o"; then
			echo "run-divide: FAIL (zcc $arch -$level link)"
			exit 1
		fi
		if ! "$qemu_bin" "$out/zcc-$arch-$level.bin" > "$out/zcc-$arch-$level.out"; then
			echo "run-divide: FAIL (zcc $arch -$level run)"
			exit 1
		fi
		if ! cmp -s "$out/ref.out" "$out/zcc-$arch-$level.out"; then
			echo "run-divide: FAIL (zcc $arch -$level mismatch: ref=$(cat "$out/ref.out") got=$(cat "$out/zcc-$arch-$level.out"))"
			exit 1
		fi
	done

	passed="$passed $arch"
	return 0
}

cat > "$out/start-arm64.s" << 'EOF'
.text
.globl _start
_start:
	bl main
	mov x0, #0
	mov x8, #94
	svc #0

.globl out_bytes
out_bytes:
	mov x2, x1
	mov x1, x0
	mov x0, #1
	mov x8, #64
	svc #0
	ret
EOF

cat > "$out/start-riscv64.s" << 'EOF'
.text
.globl _start
_start:
	call main
	li a0, 0
	li a7, 94
	ecall

.globl out_bytes
out_bytes:
	mv a2, a1
	mv a1, a0
	li a0, 1
	li a7, 64
	ecall
	ret
EOF

run_qemu_arch arm64 qemu-aarch64 aarch64-linux-gnu "$out/start-arm64.s"
run_qemu_arch riscv64 qemu-riscv64 riscv64-linux-gnu "$out/start-riscv64.s"

if [ -n "$skipped" ]; then
	echo "run-divide: PASS ($passed; skipped=$skipped; O2 Os hash=$(cat "$out/ref.out"))"
else
	echo "run-divide: PASS ($passed; O2 Os hash=$(cat "$out/ref.out"))"
fi
exit 0
