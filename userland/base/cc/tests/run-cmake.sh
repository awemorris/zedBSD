#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks that CMake identifies zcc and builds with it: configures, builds and
# installs a small project of static, shared and assembler parts with a
# toolchain file, and looks at the answers and at the files.
#
# usage: sh run-cmake.sh TOOLCHAIN_FILE OUTDIR [CMAKE [GENERATOR...]]
#
# TOOLCHAIN_FILE is the zedbsd-zcc.cmake of a cross environment ("make
# cross-env"), or a file of the same kind.  OUTDIR must not exist; it
# receives the sources, the build trees and the logs.  CMAKE is the program
# to run (cmake).  The generators are Ninja and Unix Makefiles.
#
# READELF names the readelf that reads the outputs (build/zcc/bin/readelf of
# this tree).  Nothing that was built is run.
#
# The last line is "run-cmake: PASS (<checks>)" or "run-cmake: FAIL (<failed>
# of <checks>)"; the exit status is 0 for PASS, 1 for FAIL and 2 when the
# call is wrong.
#

set -u

if [ $# -lt 2 ]; then
	echo "usage: sh run-cmake.sh TOOLCHAIN_FILE OUTDIR [CMAKE [GENERATOR...]]" >&2
	exit 2
fi
toolchain=$1
outdir=$2
cmake=${3:-cmake}
if [ $# -ge 3 ]; then
	shift 3
else
	shift 2
fi
[ $# -gt 0 ] || set -- Ninja "Unix Makefiles"
script_dir=$(cd "$(dirname "$0")" && pwd)
tree=$(cd "$script_dir/../../../.." && pwd)
readelf=${READELF:-$tree/build/zcc/bin/readelf}

if [ ! -f "$toolchain" ]; then
	echo "run-cmake.sh: $toolchain: no such file" >&2
	exit 2
fi
if [ -e "$outdir" ]; then
	echo "run-cmake.sh: $outdir exists: name a new directory" >&2
	exit 2
fi
mkdir -p "$outdir/src/inc" "$outdir/src/sys" || exit 2
toolchain=$(cd "$(dirname "$toolchain")" && pwd)/$(basename "$toolchain")
outdir=$(cd "$outdir" && pwd)
src=$outdir/src

checks=0
failed=0

# Counts one check: check NAME STATUS, where STATUS 0 is a pass.
check()
{
	checks=$((checks + 1))
	if [ "$2" -ne 0 ]; then
		failed=$((failed + 1))
		echo "FAIL $1"
	fi
}

# The project.  Each expect() is one answer CMake must give.
cat > "$src/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.25)
project(probe C ASM)

include(CheckCCompilerFlag)
include(CheckCSourceCompiles)
include(CheckFunctionExists)
include(CheckIncludeFile)
include(CheckIPOSupported)
include(CheckLinkerFlag)
include(CheckPIESupported)

# Prints one line for an answer: ANSWER ok NAME or ANSWER wrong NAME.
function(expect name want)
  if("x${ARGN}" STREQUAL "x${want}")
    message(STATUS "ANSWER ok ${name}")
  else()
    message(STATUS "ANSWER wrong ${name}: [${ARGN}] and not [${want}]")
  endif()
endfunction()

# Asks a check that answers true or false: expect_flag(yes|no COMMAND FLAG).
function(expect_flag want flag)
  string(MAKE_C_IDENTIFIER "FLAG${flag}" variable)
  if(flag MATCHES "^-Wl,|^-static-pie$")
    check_linker_flag(C "${flag}" ${variable})
  else()
    check_c_compiler_flag("${flag}" ${variable})
  endif()
  if(${variable})
    expect("flag ${flag}" ${want} yes)
  else()
    expect("flag ${flag}" ${want} no)
  endif()
endfunction()

expect(id ZCC ${CMAKE_C_COMPILER_ID})
expect(asm-id ZCC ${CMAKE_ASM_COMPILER_ID})
if(CMAKE_C_COMPILER_VERSION MATCHES "^[0-9]+\\.[0-9]+$")
  expect(version yes yes)
else()
  expect(version yes "${CMAKE_C_COMPILER_VERSION}")
endif()
expect(frontend GNU ${CMAKE_C_COMPILER_FRONTEND_VARIANT})
expect(standard 17 ${CMAKE_C_STANDARD_COMPUTED_DEFAULT})
expect(latest 23 ${CMAKE_C_STANDARD_LATEST})
expect(extensions ON ${CMAKE_C_EXTENSIONS_DEFAULT})
expect(format ELF ${CMAKE_EXECUTABLE_FORMAT})
expect(pointer 8 ${CMAKE_SIZEOF_VOID_P})
if(CMAKE_SYSROOT)
  # When the tree is reached through a symbolic link, CMake may name the same
  # directory in either way, so the two sides are compared as real paths.
  file(REAL_PATH "${CMAKE_SYSROOT}/usr/include" wanted_includes)
  set(found_includes "")
  foreach(directory IN LISTS CMAKE_C_IMPLICIT_INCLUDE_DIRECTORIES)
    file(REAL_PATH "${directory}" real_directory)
    list(APPEND found_includes "${real_directory}")
  endforeach()
  expect(includes "${wanted_includes}" "${found_includes}")
endif()

expect_flag(yes -Wall)
expect_flag(yes -Werror)
expect_flag(yes -std=c23)
expect_flag(no -std=c2y)
expect_flag(no -fsanitize=address)
expect_flag(no -fsanitize=undefined)
expect_flag(no -fsanitize=thread)
expect_flag(no --coverage)
expect_flag(no -flto)
expect_flag(no -flto=auto)
expect_flag(yes -fno-lto)
expect_flag(no -mavx2)
expect_flag(no --no-such-option)
expect_flag(yes -Wl,--as-needed)
expect_flag(yes -Wl,--no-undefined)
expect_flag(yes -Wl,--gc-sections)
expect_flag(yes -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/two.map)
expect_flag(no -Wl,--no-such-word)

check_function_exists(printf HAVE_PRINTF)
expect(printf 1 ${HAVE_PRINTF})
check_function_exists(no_such_function_zz HAVE_NO_FUNCTION)
expect(no-function "" ${HAVE_NO_FUNCTION})
check_include_file(pthread.h HAVE_PTHREAD_H)
expect(pthread.h 1 ${HAVE_PTHREAD_H})
check_include_file(no_such_header.h HAVE_NO_HEADER)
expect(no-header "" ${HAVE_NO_HEADER})
check_c_source_compiles("int main(void) { return no_such_function_at_all(1); }" IMPLICIT_CALL)
expect(implicit-call "" ${IMPLICIT_CALL})
check_c_source_compiles("int main(void) { syntax error }" SYNTAX)
expect(syntax "" ${SYNTAX})
check_ipo_supported(RESULT IPO OUTPUT ipo_text)
expect(ipo NO ${IPO})
check_pie_supported(OUTPUT_VARIABLE pie_text)
expect(pie 1 ${CMAKE_C_LINK_PIE_SUPPORTED})

add_library(one STATIC one.c)
add_library(two SHARED two.c)
set_target_properties(two PROPERTIES VERSION 1.2.3 SOVERSION 1 C_VISIBILITY_PRESET hidden)
target_include_directories(two PUBLIC inc SYSTEM PRIVATE sys)
add_library(asmobj OBJECT f.S g.s)
target_compile_definitions(asmobj PRIVATE VALUE=7)
add_executable(app app.c)
target_link_libraries(app PRIVATE one two asmobj)
add_executable(std99 std.c)
set_target_properties(std99 PROPERTIES C_STANDARD 99)
add_executable(std23 std.c)
set_target_properties(std23 PROPERTIES C_STANDARD 23 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
add_executable(werr EXCLUDE_FROM_ALL werr.c)
set_target_properties(werr PROPERTIES COMPILE_WARNING_AS_ERROR ON)
target_compile_options(werr PRIVATE -Wall)
install(TARGETS app two one RUNTIME DESTINATION bin LIBRARY DESTINATION lib ARCHIVE DESTINATION lib)
CMAKE

cat > "$src/one.c" <<'C'
int one(void) { return 1; }
C
cat > "$src/two.c" <<'C'
#include "two.h"
#include <system_two.h>
int hidden_two(void) { return SYSTEM_TWO; }
EXPORT int two(void) { return TWO + hidden_two(); }
C
cat > "$src/inc/two.h" <<'C'
#define TWO 2
#define EXPORT __attribute__((visibility("default")))
int two(void);
C
cat > "$src/sys/system_two.h" <<'C'
#define SYSTEM_TWO 5
C
cat > "$src/two.map" <<'MAP'
{ global: main; two; local: *; };
MAP
cat > "$src/app.c" <<'C'
#include <stdio.h>
#include "two.h"
int one(void);
int from_asm(void);
extern int asm_data;
int main(void) { printf("%d %d %d %d\n", one(), two(), from_asm(), asm_data); return 0; }
C
cat > "$src/std.c" <<'C'
#include <stdio.h>
int main(void)
{
	FILE *f = 0;
#if !defined(__STRICT_ANSI__)
	f = popen("true", "r");
#endif
	return f != 0 && __STDC_VERSION__ > 0;
}
C
cat > "$src/werr.c" <<'C'
static int unused_function(void) { return 1; }
int main(void) { return 0; }
C
cat > "$src/value.h" <<'C'
#define EXTRA 1
C
cat > "$src/f.S" <<'ASM'
#include "value.h"
	.globl from_asm
from_asm:
#if defined(__x86_64__)
	movl $VALUE+EXTRA, %eax
	ret
#elif defined(__aarch64__)
	mov w0, #(VALUE+EXTRA)
	ret
#else
	li a0, VALUE+EXTRA
	ret
#endif
ASM
cat > "$src/g.s" <<'ASM'
	.globl asm_data
	.data
asm_data:
	.long 9
ASM

# One round for each generator.
number=0
for generator in "$@"; do
	number=$((number + 1))
	build=$outdir/build$number
	log=$outdir/log$number
	timeout 300 "$cmake" -S "$src" -B "$build" -G "$generator" -DCMAKE_BUILD_TYPE=Release \
	    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DCMAKE_TOOLCHAIN_FILE="$toolchain" > "$log.configure" 2>&1
	check "$generator: configure" $?
	grep 'ANSWER wrong' "$log.configure"
	right=$(grep -c 'ANSWER ok' "$log.configure")
	wrong=$(grep -c 'ANSWER wrong' "$log.configure")
	checks=$((checks + right + wrong))
	failed=$((failed + wrong))
	[ "$right" -gt 0 ]
	check "$generator: answers" $?

	timeout 300 "$cmake" --build "$build" -j 4 > "$log.build" 2>&1
	check "$generator: build" $?
	! grep -qi 'warning' "$log.build"
	check "$generator: no warning" $?

	# The shared library: its name, its links and what it exports.
	[ -h "$build/libtwo.so" ] && [ -h "$build/libtwo.so.1" ] && [ -f "$build/libtwo.so.1.2.3" ]
	check "$generator: library links" $?
	"$readelf" -d "$build/libtwo.so" 2>/dev/null | grep -Eq 'SONAME.*libtwo\.so\.1([^.0-9]|$)'
	check "$generator: soname" $?
	"$readelf" --dyn-syms "$build/libtwo.so" > "$log.syms" 2>&1
	grep -qw two "$log.syms" && ! grep -qw hidden_two "$log.syms"
	check "$generator: visibility" $?

	# The standards: extensions by default, none when they are turned off.
	grep -q -e '-std=gnu99' "$build/compile_commands.json"
	check "$generator: C_STANDARD 99" $?
	grep -q -e '-std=c23' "$build/compile_commands.json"
	check "$generator: C_STANDARD 23" $?

	# A second build does nothing; a changed header rebuilds what includes it.
	timeout 300 "$cmake" --build "$build" > "$log.again" 2>&1
	! grep -q 'Building' "$log.again"
	check "$generator: nothing to do" $?
	sleep 1
	touch "$src/inc/two.h" "$src/value.h"
	timeout 300 "$cmake" --build "$build" > "$log.touch" 2>&1
	grep -q 'Building C.*two\.c' "$log.touch" && grep -q 'Building C.*app\.c' "$log.touch" &&
	    grep -q 'Building ASM.*f\.S' "$log.touch" && ! grep -q 'Building C.*one\.c' "$log.touch"
	check "$generator: changed header" $?

	timeout 300 "$cmake" --build "$build" --target werr > "$log.werr" 2>&1
	[ $? -ne 0 ] && grep -q 'unused' "$log.werr"
	check "$generator: COMPILE_WARNING_AS_ERROR" $?

	timeout 300 "$cmake" --install "$build" --strip --prefix "$outdir/install$number" > "$log.install" 2>&1
	check "$generator: install" $?
	[ -f "$outdir/install$number/bin/app" ] && [ -f "$outdir/install$number/lib/libtwo.so.1.2.3" ] &&
	    [ -f "$outdir/install$number/lib/libone.a" ]
	check "$generator: installed files" $?
done

if [ "$failed" -ne 0 ]; then
	echo "run-cmake: FAIL ($failed of $checks)"
	exit 1
fi
echo "run-cmake: PASS ($checks)"
exit 0
