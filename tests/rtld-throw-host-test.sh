#!/bin/sh
# Host test of C++ exceptions while other threads open and close libraries.
#
#   sh tests/rtld-throw-host-test.sh [WORKDIR]
#
# The unwinder finds the tables of a library with dl_iterate_phdr(), so each
# exception goes through the loader.  Runs the loader of $TREE (default: this
# tree) in tests/rtld-startup-host-test.c on x86_64 libraries that throw and
# catch, with LLVM's own libunwind and libc++abi built for it: two threads throw
# through two libraries that stay open, a third throws in a library it opens and
# closes each time, its constructor and destructor included, and a fourth opens
# and closes another.  Checks that every exception is caught, that nothing
# crashes, and that no thread waits for ever, in $THROWS exceptions a thread
# (default 5000) and at most 60 seconds a run.
#
# Needs an x86_64 Linux host, the sources of LLVM in $LLVM_SOURCE (default:
# build/llvm-source), a clang that can compile them (CC, default: that of
# build/llvm) and ld.lld (LD chooses another); nothing is removed.  Without a
# WORKDIR a new directory is made under build/tmp, and its path is printed.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ulimit -c 0
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
LLVM_SOURCE=${LLVM_SOURCE:-$ROOT/build/llvm-source}
CC=${CC:-$ROOT/build/llvm/bin/clang}
LD=${LD:-ld.lld}
THROWS=${THROWS:-5000}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/rtld-throw.XXXXXX")}
mkdir -p "$WORK/objects" "$WORK/include"
WORK=$(cd "$WORK" && pwd)
D=$WORK/objects
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR

FAILED=0
COUNT=0

# Without the runtime's sources nothing is tested.
if [ "$(uname -sm)" != "Linux x86_64" ] || [ ! -d "$LLVM_SOURCE/libunwind" ] || [ ! -d "$LLVM_SOURCE/libcxxabi" ]; then
	echo "SKIP: needs an x86_64 Linux host and the sources of LLVM in $LLVM_SOURCE"
	exit 0
fi

# What the build of libc++ would write into its headers: a hosted C library with
# POSIX threads, and no more than libc++abi reads.
cat >"$WORK/include/__config_site" <<'EOF'
#ifndef _LIBCPP___CONFIG_SITE
#define _LIBCPP___CONFIG_SITE
#define _LIBCPP_ABI_VERSION 1
#define _LIBCPP_ABI_NAMESPACE __1
#define _LIBCPP_ABI_FORCE_ITANIUM 0
#define _LIBCPP_ABI_FORCE_MICROSOFT 0
#define _LIBCPP_HAS_THREADS 1
#define _LIBCPP_HAS_MONOTONIC_CLOCK 1
#define _LIBCPP_HAS_MUSL_LIBC 0
#define _LIBCPP_HAS_THREAD_API_PTHREAD 1
#define _LIBCPP_HAS_THREAD_API_EXTERNAL 0
#define _LIBCPP_HAS_THREAD_API_WIN32 0
#define _LIBCPP_HAS_THREAD_API_C11 0
#define _LIBCPP_HAS_VENDOR_AVAILABILITY_ANNOTATIONS 0
#define _LIBCPP_HAS_FILESYSTEM 0
#define _LIBCPP_HAS_RANDOM_DEVICE 0
#define _LIBCPP_HAS_LOCALIZATION 0
#define _LIBCPP_HAS_UNICODE 0
#define _LIBCPP_HAS_WIDE_CHARACTERS 0
#define _LIBCPP_HAS_TIME_ZONE_DATABASE 0
#define _LIBCPP_INSTRUMENTED_WITH_ASAN 0
#define _LIBCPP_PSTL_BACKEND_SERIAL
#define _LIBCPP_HARDENING_MODE_DEFAULT 2
#define _LIBCPP_ASSERTION_SEMANTIC_DEFAULT 2
#define _LIBCPP_LIBC_PICOLIBC 0
#define _LIBCPP_LIBC_NEWLIB 0
#define _LIBCPP_LIBC_LLVM_LIBC 0
#endif
EOF
cp "$LLVM_SOURCE/libcxx/vendor/llvm/default_assertion_handler.in" "$WORK/include/__assertion_handler" || exit 1

# build: the program that holds the loader, the C++ runtime, and the libraries.
build() {
	# The loader, as tests/rtld-unload-host-test.sh builds it.
	flags="-std=gnu11 -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -DKERN_UAPI_NATIVE
	    -nostdinc -I$TREE -I$TREE/include/libc -I$TREE/include -I$TREE/src
	    -ffreestanding -fno-builtin -fno-stack-protector -mgeneral-regs-only
	    -O1 -g -Wall -Wextra -Werror"
	clang $flags -c "$ROOT/tests/rtld-startup-host-test.c" -o "$WORK/startup.o" || return 1
	clang $flags -c "$TREE/src/rtld/string.c" -o "$WORK/string.o" || return 1
	clang "$WORK/startup.o" "$WORK/string.o" -o "$WORK/startup" || return 1

	# What the runtime takes from a C library.
	$CC --target=x86_64-linux-gnu -std=gnu11 -O1 -g -fPIC -ffreestanding -fno-builtin -fno-stack-protector \
	    -Wall -Wextra -Werror -c "$ROOT/tests/rtld-throw-host-runtime.c" -o "$WORK/runtime.o" || return 1
	parts=$WORK/runtime.o

	# The unwinder, with the options of its own build.
	flags="--target=x86_64-linux-gnu -O2 -g -fPIC -funwind-tables -DNDEBUG -D_LIBUNWIND_IS_NATIVE_ONLY
	    -I$LLVM_SOURCE/libunwind/include -I$LLVM_SOURCE/libunwind/src"
	$CC --driver-mode=g++ -std=c++17 $flags -fno-exceptions -fno-rtti -nostdinc++ \
	    -c "$LLVM_SOURCE/libunwind/src/libunwind.cpp" -o "$WORK/libunwind.o" || return 1
	$CC -std=c17 $flags -fexceptions -c "$LLVM_SOURCE/libunwind/src/UnwindLevel1.c" -o "$WORK/level1.o" || return 1
	$CC $flags -c "$LLVM_SOURCE/libunwind/src/UnwindRegistersRestore.S" -o "$WORK/restore.o" || return 1
	$CC $flags -c "$LLVM_SOURCE/libunwind/src/UnwindRegistersSave.S" -o "$WORK/save.o" || return 1
	parts="$parts $WORK/libunwind.o $WORK/level1.o $WORK/restore.o $WORK/save.o"

	# The part of the C++ runtime that throws and catches.
	flags="--target=x86_64-linux-gnu --driver-mode=g++ -std=c++23 -O2 -g -fPIC -DNDEBUG -nostdinc++
	    -D_LIBCXXABI_BUILDING_LIBRARY -D_LIBCPP_BUILDING_LIBRARY -I$WORK/include
	    -I$LLVM_SOURCE/libcxx/include -I$LLVM_SOURCE/libcxx/src
	    -I$LLVM_SOURCE/libcxxabi/include -I$LLVM_SOURCE/libunwind/include"
	for name in cxa_exception cxa_exception_storage cxa_personality cxa_handlers cxa_default_handlers \
	    cxa_virtual cxa_aux_runtime private_typeinfo stdlib_typeinfo stdlib_exception fallback_malloc abort_message; do
		$CC $flags -c "$LLVM_SOURCE/libcxxabi/src/$name.cpp" -o "$WORK/$name.o" || return 1
		parts="$parts $WORK/$name.o"
	done
	$LD -shared --eh-frame-hdr --allow-shlib-undefined -soname libr.so -o "$D/libr.so" $parts || return 1

	# The libraries that throw, each from its part of one source.
	flags="--target=x86_64-linux-gnu --driver-mode=g++ -std=c++17 -O1 -g -fPIC -nostdinc++ -Wall -Wextra -Werror"
	$CC $flags -DTHROW_SOURCE -c "$ROOT/tests/rtld-throw-host-library.cc" -o "$WORK/libu.o" || return 1
	$CC $flags -DTHROW_THROUGH -c "$ROOT/tests/rtld-throw-host-library.cc" -o "$WORK/libt.o" || return 1
	$CC $flags -DTHROW_RELOADED -c "$ROOT/tests/rtld-throw-host-library.cc" -o "$WORK/libv.o" || return 1
	$LD -shared -z defs --eh-frame-hdr -soname libu.so -o "$D/libu.so" "$WORK/libu.o" "$D/libr.so" || return 1
	$LD -shared -z defs --eh-frame-hdr -soname libt.so -o "$D/libt.so" "$WORK/libt.o" "$D/libu.so" "$D/libr.so" || return 1
	$LD -shared -z defs --eh-frame-hdr -soname libv.so -o "$D/libv.so" "$WORK/libv.o" "$D/libr.so" || return 1

	# The library that only comes and goes, and the program, which is not run.
	$LD -shared -soname libs.so -o "$D/libs.so" "$WORK/entry.o" || return 1
	$LD -pie --dynamic-linker /lib/ld.so --export-dynamic -o "$WORK/empty" "$WORK/entry.o" || return 1
}

# The file that stands for the loader: its functions jump to the addresses the
# test program writes in the words at its ELF entry.
cat >"$WORK/interpreter.s" <<'EOF'
	.text
	.globl __tls_get_addr
	.type __tls_get_addr,@function
__tls_get_addr:
	jmp *slot(%rip)
	.data
	.globl slot
	.hidden slot
slot:	.quad 0, 0, 0
	.section .note.GNU-stack,"",@progbits
EOF
cat >"$WORK/entry.s" <<'EOF'
	.text
	.globl _start
_start:	ud2
	.section .note.GNU-stack,"",@progbits
EOF
{ clang -c "$WORK/interpreter.s" -o "$WORK/interpreter.o" && clang -c "$WORK/entry.s" -o "$WORK/entry.o" &&
    $LD -shared -Bsymbolic -e slot -soname ld.so -o "$WORK/interpreter.so" "$WORK/interpreter.o" &&
    build; } >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}

# result NAME WANTED GOT: one line of the report.
result() {
	COUNT=$((COUNT + 1))
	if [ "$2" = "$3" ]; then
		echo "PASS: $1"
	else
		echo "FAIL: $1: wanted '$2', got '$3'"
		FAILED=$((FAILED + 1))
	fi
}

# run THROWS: runs the threads; the status follows the answer when it is not 0,
# 124 when a thread waited for ever.
run() {
	got=$(TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" "T$1" list 2>&1)
	status=$?
	[ $status = 0 ] || got="$got (status $status)"
}

# A short run shows a loader that loses an exception at once.
run 8
result "exceptions in a library that is opened and closed" "caught tur" "$got"

run "$THROWS"
result "$THROWS exceptions a thread while libraries are opened and closed" "caught tur" "$got"

echo "$COUNT checks, $FAILED failed"
[ "$FAILED" -eq 0 ] || exit 1
exit 0
