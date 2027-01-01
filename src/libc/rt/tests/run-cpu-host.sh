#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the test of the compiler runtime's x86 CPU detection with the host's clang, for x86_64 and, when the host has a
# 32-bit C library, for i386, and runs it against the CPU flags the host's kernel lists.  With SYSROOT set to a zedBSD
# sysroot it also links a program for zedBSD, as an executable and as a shared object, and checks that the record the
# compiler reads stays local to each.  The last line is `rt-cpu-test: PASS` on success.
#
# Usage: [SYSROOT=directory] sh run-cpu-host.sh

set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../.." && pwd)
work=${TMPDIR:-$root/build/tmp}/rt-cpu-test
# The host's gcc does not know every feature name, so the default is clang.
cc=${CC:-$root/build/llvm/bin/clang}
cflags="-O1 -Wall -Wextra -Werror -mgeneral-regs-only"

fail() {
	echo "rt-cpu-test: FAIL: $*"
	exit 1
}

# Builds and runs the test for one of the two x86 modes.
run_variant() {
	mode=$1
	$cc $mode $cflags -o "$work/rt-cpu-test$mode" "$here/rt-cpu-test.c" || fail "build ($mode)"
	echo "$mode:"
	"$work/rt-cpu-test$mode" $flags || fail "run ($mode)"
}

mkdir -p "$work"

# The flags of the first processor, one per line, in the compiler's spelling.  The kernel does not list OSXSAVE, so its
# xsave flag stands for it.  The compiler's pku is the OS's enabling of protection keys, which the kernel calls ospke.
flags=$(sed -n '/^flags[[:space:]]*:/{s/^[^:]*:[[:space:]]*//;p;q;}' /proc/cpuinfo | tr ' ' '\n' | sed \
	-e '/^pku$/d' \
	-e 's/^ospke$/pku/' \
	-e 's/^pni$/sse3/' \
	-e 's/^sse4_1$/sse4.1/' \
	-e 's/^sse4_2$/sse4.2/' \
	-e 's/^pclmulqdq$/pclmul/' \
	-e 's/^bmi1$/bmi/' \
	-e 's/^abm$/lzcnt/' \
	-e 's/^lahf_lm$/sahf/' \
	-e 's/^lm$/64bit/' \
	-e 's/^sha_ni$/sha/' \
	-e 's/^3dnowprefetch$/prfchw/' \
	-e 's/^rdrand$/rdrnd/' \
	-e 's/^avx512_/avx512/' \
	-e 's/^avx_/avx/')
[ -n "$flags" ] || fail "/proc/cpuinfo lists no flags"

run_variant -m64

# A host without a 32-bit C library cannot build the i386 variant.
if echo 'int main(void){return 0;}' | $cc -m32 -x c -o "$work/probe32" - > "$work/probe32.log" 2>&1; then
	run_variant -m32
else
	echo "-m32: skipped"
fi

# The zedBSD links: the names the compiler refers to must resolve and must stay local.
if [ -n "${SYSROOT:-}" ]; then
	cat > "$work/supports.c" <<'PROGRAM'
#include <stdio.h>

int
main(void)
{
	__builtin_cpu_init();
	printf("%d\n", __builtin_cpu_supports("sse2") != 0);
	return 0;
}
PROGRAM
	target="--target=x86_64-unknown-zedbsd --sysroot=$SYSROOT"
	"$root/build/llvm/bin/clang" $target "$work/supports.c" -o "$work/supports.elf" || fail "link for zedBSD"
	"$root/build/llvm/bin/clang" $target -fPIC -shared "$work/supports.c" -o "$work/supports.so" || fail "shared link for zedBSD"
	for output in "$work/supports.elf" "$work/supports.so"; do
		"$root/build/llvm/bin/llvm-nm" "$output" > "$work/names.txt"
		grep -q ' [bd] __cpu_model$' "$work/names.txt" || fail "__cpu_model is not local in $output"
		echo "zedBSD link: $output: __cpu_model is local"
	done
fi

echo "rt-cpu-test: PASS"
