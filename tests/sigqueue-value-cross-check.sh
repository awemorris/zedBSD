#!/bin/sh
#
# Checks that a sigqueue value survives on the user ABIs we cannot run here.
#
# The path is compiled for each ABI with clang and optimised; a path that
# loses the value leaves a call to sigqueue_value_mismatch, which the symbol
# table shows.  The ABIs are the two big endian machines with 32-bit pointers
# that the old conversion broke, a little endian one with 32-bit pointers, and
# a big endian one with 64-bit pointers.  It also checks that no libc source
# still converts a union sigval to a number before the system call.
#
# Run from the top of the tree:  sh tests/sigqueue-value-cross-check.sh [directory]
# The directory holds the objects; it defaults to build/tmp.

out=${1:-build/tmp}
fail=0

mkdir -p "$out"
resource=$(clang -print-resource-dir)

# check name target abi-defines...
check()
{
	name=$1
	target=$2
	shift 2

	clang --target="$target" -DKERN_UAPI_NATIVE -ffreestanding \
		-nostdinc -isystem "$resource/include" -isystem include/libc \
		-Iinclude -Isrc/libc -Itests -O2 -Wall -Wextra -Werror "$@" \
		-c tests/sigqueue-value-cross.c -o "$out/sigqueue-value-$name.o"
	if [ $? -ne 0 ]; then
		echo "FAIL $name: compile"
		fail=1
		return
	fi

	if llvm-nm -u "$out/sigqueue-value-$name.o" | grep -q sigqueue_value_mismatch; then
		echo "FAIL $name: the value is lost"
		fail=1
		return
	fi

	# powerpc64 objects always name the table of contents; it is not a call.
	if llvm-nm -u "$out/sigqueue-value-$name.o" | grep -v '\.TOC\.' | grep -q .; then
		echo "FAIL $name: the path left a call the check cannot fold:"
		llvm-nm -u "$out/sigqueue-value-$name.o"
		fail=1
		return
	fi

	echo "PASS $name"
}

check ppc32 powerpc-unknown-none -DKERN_USER_ABI_PPC32
check m68k m68k-unknown-none -DKERN_USER_ABI_ILP32
check i386 i386-unknown-none -DKERN_USER_ABI_ILP32
check ppc64 powerpc64-unknown-none -DKERN_USER_ABI_LP64 -DKERN_USER_ABI_PPC64

# No libc caller may turn the union into a number before the call.
if grep -n '(uintptr_t)raw' src/libc/*.c > /dev/null; then
	echo "FAIL grep: a libc source still passes (uintptr_t)raw"
	fail=1
else
	echo "PASS grep"
fi

exit $fail
