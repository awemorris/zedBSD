#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Compares integer-only C99 programs built by the host's clang -O0 with
# the same programs built by zcc for powerpc64, linked with a minimal
# startup object and run under qemu-ppc64.
#
# usage: sh run-ppc64.sh --seeds A-B --zcc PATH --out DIR [--levels O1,O2,...]
#                        [--jobs N] [--timeout SEC]
#
# Outputs "run-ppc64: SKIP (no qemu-ppc64)" with exit 0 if qemu-ppc64 is
# not installed.  Otherwise ends with "run-ppc64: PASS <seeds>" or
# "run-ppc64: FAIL <seed:reason>...".
#

set -u

usage="usage: sh run-ppc64.sh --seeds A-B --zcc PATH --out DIR [--levels O1,...] [--jobs N] [--timeout SEC]"

seeds=
zcc=
out=
levels=O1
jobs=4
limit=60

while [ $# -gt 0 ]; do
	if [ $# -lt 2 ]; then
		echo "$usage" >&2
		exit 2
	fi
	case $1 in
	--seeds) seeds=$2 ;;
	--zcc) zcc=$2 ;;
	--out) out=$2 ;;
	--levels) levels=$2 ;;
	--jobs) jobs=$2 ;;
	--timeout) limit=$2 ;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
	shift 2
done

if [ -z "$seeds" ] || [ -z "$zcc" ] || [ -z "$out" ]; then
	echo "$usage" >&2
	exit 2
fi
if [ ! -x "$zcc" ]; then
	echo "run-ppc64: no compiler at $zcc" >&2
	exit 2
fi
zcc_dir=$(cd "$(dirname "$zcc")" && pwd)
zcc="$zcc_dir/$(basename "$zcc")"
if [ ! -x "$zcc_dir/as" ] || [ ! -x "$zcc_dir/ld" ]; then
	echo "run-ppc64: as and ld must sit beside $zcc" >&2
	exit 2
fi

first=${seeds%%-*}
last=${seeds##*-}
case $first$last$jobs in
'' | *[!0-9]*)
	echo "run-ppc64: bad seed range or job count" >&2
	exit 2
	;;
esac
if [ "$first" -gt "$last" ] || [ "$jobs" -lt 1 ] || [ "$jobs" -gt 4 ]; then
	echo "run-ppc64: bad seed range or job count (1 to 4 jobs)" >&2
	exit 2
fi

if ! command -v qemu-ppc64 > /dev/null 2>&1; then
	echo "run-ppc64: SKIP (no qemu-ppc64)"
	exit 0
fi

mkdir -p "$out"

# Minimal powerpc64 ELFv2 startup and write(1, &val, 8) helper for qemu-ppc64.
cat > "$out/start.s" << 'EOF'
	.abiversion 2
	.text
	.globl _start
	.type _start,@function
_start:
	bl 1f
1:	mflr 12
	addi 12,12,-4
	addis 2,12,(.TOC.-_start)@ha
	addi 2,2,(.TOC.-_start)@l
	clrrdi 1,1,4
	stdu 1,-64(1)
	addis 12,2,prog@toc@ha
	addi 12,12,prog@toc@l
	mtctr 12
	bctrl
	li 3,0
	li 0,1
	sc
	.globl out
	.type out,@function
out:
	std 3,-16(1)
	li 3,1
	addi 4,1,-16
	li 5,8
	li 0,4
	sc
	blr
EOF

if ! "$zcc_dir/as" --target=powerpc64 -o "$out/start.o" "$out/start.s" > "$out/start.log" 2>&1; then
	echo "run-ppc64: FAIL (assemble start.s)"
	exit 1
fi

# Host harness matching the powerpc64 startup: writes 8 big-endian bytes per out() call.
cat > "$out/harness.c" << 'EOF'
#include <stdio.h>
extern void prog(void);
void out(unsigned long long v) {
	unsigned char buf[8];
	int i;
	for (i = 7; i >= 0; i--) {
		buf[i] = (unsigned char)(v & 0xffU);
		v >>= 8;
	}
	fwrite(buf, 1, 8, stdout);
}
int main(void) {
	prog();
	return 0;
}
EOF

if ! clang -std=c99 -w -O0 -c -o "$out/harness.o" "$out/harness.c" > "$out/harness.log" 2>&1; then
	echo "run-ppc64: FAIL (build harness)"
	exit 1
fi

# Deterministic integer-only C99 generator exercised over static/global calls and control flow.
cat > "$out/gen.py" << 'EOF'
import sys

seed = int(sys.argv[1]) & 0xffffffffffffffff
if seed == 0:
    seed = 0x9e3779b97f4a7c15

def next_u64():
    global seed
    seed ^= (seed >> 12) & 0xffffffffffffffff
    seed ^= (seed << 25) & 0xffffffffffffffff
    seed ^= (seed >> 27) & 0xffffffffffffffff
    return (seed * 0x2545f4914f6cdd1d) & 0xffffffffffffffff

def pick(seq):
    return seq[next_u64() % len(seq)]

def rand_const():
    k = next_u64() % 6
    if k == 0:
        return "0ULL"
    if k == 1:
        return "1ULL"
    if k == 2:
        return f"{next_u64() % 257}ULL"
    if k == 3:
        return f"0x{(next_u64() & 0xffff):x}ULL"
    if k == 4:
        return f"0x{(next_u64() & 0xffffffff):x}ULL"
    return f"0x{next_u64():016x}ULL"

print("extern void out(unsigned long long v);")
nglob = 3 + (next_u64() % 3)
for g in range(nglob):
    print(f"static unsigned long long g{g} = {rand_const()};")
print(f"static unsigned long long garr[8] = {{ {', '.join(rand_const() for _ in range(8))} }};")

def gen_expr(vars_list, depth):
    if depth <= 0 or (next_u64() % 3 == 0):
        c = next_u64() % 4
        if c == 0:
            return f"((unsigned long long)({pick(vars_list)}))"
        if c == 1:
            return f"g{next_u64() % nglob}"
        if c == 2:
            return f"garr[{next_u64() % 8}]"
        return rand_const()
    op = pick(["+", "-", "*", "^", "|", "&", "<<", ">>", "/"])
    l = gen_expr(vars_list, depth - 1)
    r = gen_expr(vars_list, depth - 1)
    if op == "<<":
        return f"(({l}) << (({r}) & 63ULL))"
    if op == ">>":
        return f"(({l}) >> (({r}) & 63ULL))"
    if op == "/":
        div = (next_u64() % 31) + 1
        return f"(({l}) / {div}ULL)"
    return f"(({l}) {op} ({r}))"

nfuncs = 2 + (next_u64() % 4)
param_counts = []
for fn in range(nfuncs):
    nparams = 1 + (next_u64() % 3)
    param_counts.append(nparams)
    params = [f"p{i}" for i in range(nparams)]
    pdecl = ", ".join(f"unsigned long long {p}" for p in params)
    print(f"static unsigned long long f{fn}({pdecl}) {{")
    print(f"\tunsigned long long acc = {rand_const()};")
    print("\tint i;")
    vars_list = params + ["acc"]
    nstmts = 4 + (next_u64() % 5)
    for _ in range(nstmts):
        kind = next_u64() % 5
        if kind == 0:
            g = next_u64() % nglob
            print(f"\tg{g} = {gen_expr(vars_list, 2)};")
        elif kind == 1:
            print(f"\tacc ^= {gen_expr(vars_list, 2)};")
        elif kind == 2:
            cond = gen_expr(vars_list, 1)
            print(f"\tif (({cond}) & 1ULL) {{")
            print(f"\t\tacc += {gen_expr(vars_list, 1)};")
            print("\t} else {")
            print(f"\t\tacc -= {gen_expr(vars_list, 1)};")
            print("\t}")
        elif kind == 3:
            cnt = 2 + (next_u64() % 4)
            print(f"\tfor (i = 0; i < {cnt}; i++) {{")
            print("\t\tacc = (acc * 1315423911ULL) ^ (garr[i] + (unsigned long long)i);")
            print("\t}")
        else:
            print(f"\tswitch (({gen_expr(vars_list, 1)}) & 3ULL) {{")
            print("\tcase 0: acc += g0; break;")
            print("\tcase 1: acc ^= g1; break;")
            print("\tcase 2: acc -= garr[3]; break;")
            print(f"\tdefault: acc += {rand_const()}; break;")
            print("\t}")
        if fn > 0 and (next_u64() % 3 == 0):
            callee = next_u64() % fn
            cargs = ", ".join(gen_expr(vars_list, 1) for _ in range(param_counts[callee]))
            print(f"\tacc ^= f{callee}({cargs});")
    print(f"\treturn acc ^ g{next_u64() % nglob};")
    print("}")

print("void prog(void) {")
print(f"\tunsigned long long v = {rand_const()};")
for fn in range(nfuncs):
    cargs = ", ".join(rand_const() for _ in range(param_counts[fn]))
    print(f"\tv ^= f{fn}({cargs});")
    print("\tout(v);")
print("\tout(g0 ^ garr[5]);")
print("}")
EOF

run_binary() {
	binary=$1
	result=$2
	shift 2
	timeout "$limit" "$@" "$binary" > "$result" 2>&1
	printf '\nstatus %d\n' $? >> "$result"
}

keep_failure() {
	mkdir -p "$out/fail-$1"
	cp "$work/prog.c" "$out/fail-$1/prog.c"
	for kept in "$work"/*.out "$work"/*.log; do
		if [ -f "$kept" ]; then
			cp "$kept" "$out/fail-$1/"
		fi
	done
	echo "$1:$2" >> "$work/failed"
}

check_seed() {
	seed=$1
	if ! /usr/bin/python3 "$out/gen.py" "$seed" > "$work/prog.c" 2> "$work/gen.log"; then
		keep_failure "$seed" generator
		return
	fi
	if ! timeout "$limit" clang -std=c99 -w -O0 -o "$work/ref.bin" "$work/prog.c" "$out/harness.o" > "$work/ref.log" 2>&1; then
		keep_failure "$seed" generator-build
		return
	fi
	run_binary "$work/ref.bin" "$work/ref.out"
	if ! grep -q '^status 0$' "$work/ref.out"; then
		keep_failure "$seed" generator-status
		return
	fi

	for level in $(echo "$levels" | tr ',' ' '); do
		if ! timeout "$limit" "$zcc" -nostdinc -std=c99 -$level --target=powerpc64 -c -o "$work/zcc-$level.o" "$work/prog.c" > "$work/zcc-$level.log" 2>&1; then
			keep_failure "$seed" "zcc-$level-compile"
			return
		fi
		if ! timeout "$limit" "$zcc_dir/ld" --target=powerpc64 -static -o "$work/zcc-$level.bin" "$out/start.o" "$work/zcc-$level.o" >> "$work/zcc-$level.log" 2>&1; then
			keep_failure "$seed" "zcc-$level-link"
			return
		fi
		run_binary "$work/zcc-$level.bin" "$work/zcc-$level.out" qemu-ppc64
		if ! cmp -s "$work/ref.out" "$work/zcc-$level.out"; then
			keep_failure "$seed" "zcc-$level-output"
			return
		fi
	done
}

worker=0
while [ "$worker" -lt "$jobs" ]; do
	work="$out/w$worker"
	mkdir -p "$work"
	: > "$work/failed"
	(
		seed=$((first + worker))
		while [ "$seed" -le "$last" ]; do
			check_seed "$seed"
			seed=$((seed + jobs))
		done
	) &
	worker=$((worker + 1))
done
wait

failures=$(cat "$out"/w*/failed | tr '\n' ' ')
if [ -n "$failures" ]; then
	echo "run-ppc64: FAIL $failures"
	exit 1
fi

echo "run-ppc64: PASS $seeds"
exit 0
