#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the readelf command with the host compiler and the sanitizers,
# assembles and links the fixtures with the zcc tools, runs the checks of
# readelf-test.sh, and prints one result line.
#
# usage: sh run-host.sh
#
# ZCC_BIN names the directory of the zcc tools (as and ld; default: build/zcc/bin
# of the checkout, built by the common tests' way when it is missing).  TMPDIR
# names the directory of the build products (default: build/tmp of the
# checkout).
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$script_dir/../../../.." && pwd)

work=${TMPDIR:-$root/build/tmp}/readelf-tests
rm -rf "$work"
mkdir -p "$work/fixtures"

# Finds the zcc assembler and linker, building the zcc host tools if needed.
zcc_bin=${ZCC_BIN:-$root/build/zcc/bin}
if [ -z "${ZCC_BIN:-}" ] && { [ ! -x "$zcc_bin/as" ] || [ ! -x "$zcc_bin/ld" ]; }; then
	if ! sh "$root/userland/base/cc/tests/build-host-tools.sh" "$zcc_bin" > "$work/tools.log" 2>&1; then
		echo "readelf-tests: FAIL (building the zcc host tools, see $work/tools.log)"
		exit 1
	fi
fi

# Builds the command with the sanitizers on.
if ! gcc -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I "$root" -o "$work/readelf" \
    "$root/userland/base/readelf/main.c" \
    "$root/userland/base/readelf/names.c" \
    "$root/userland/base/common/elf_file.c" > "$work/build.log" 2>&1; then
	cat "$work/build.log"
	echo "readelf-tests: FAIL (building readelf)"
	exit 1
fi

fixtures=$work/fixtures
source_dir=$script_dir/fixtures

# Assembles every fixture, and makes the C library the linked ones need.
for source in "$source_dir"/*.s; do
	name=$(basename "$source" .s)
	if ! "$zcc_bin/as" -o "$fixtures/$name.o" "$source"; then
		echo "readelf-tests: FAIL (assembling $source)"
		exit 1
	fi
done

# The objects of the relocation tests, one for each target the tool names.
for source in "$source_dir"/reloc/*.s; do
	name=$(basename "$source" .s)
	if ! "$zcc_bin/as" --target="$name" -o "$fixtures/reloc-$name.o" "$source"; then
		echo "readelf-tests: FAIL (assembling $source)"
		exit 1
	fi
done

if ! "$zcc_bin/ld" -shared -soname libc.so -o "$fixtures/libc.so" "$fixtures/stub-libc.o"; then
	echo "readelf-tests: FAIL (linking the stub C library)"
	exit 1
fi

# The position-independent program, the shared library and the static program.
if ! "$zcc_bin/ld" -pie --dynamic-linker=/lib/ld.so -o "$fixtures/program" "$fixtures/program.o" -L "$fixtures" -l:libc.so; then
	echo "readelf-tests: FAIL (linking the program)"
	exit 1
fi

if ! "$zcc_bin/ld" -shared -soname libfix.so -o "$fixtures/libfix.so" "$fixtures/library.o" -L "$fixtures" -l:libc.so; then
	echo "readelf-tests: FAIL (linking the library)"
	exit 1
fi

if ! "$zcc_bin/ld" -static -o "$fixtures/static" "$fixtures/static.o"; then
	echo "readelf-tests: FAIL (linking the static program)"
	exit 1
fi

# Runs the checks; the last line they print is "checks N" after a pass.
if ! sh "$script_dir/readelf-test.sh" "$work/readelf" "$fixtures" "$work" > "$work/readelf-test.log" 2>&1; then
	cat "$work/readelf-test.log"
	echo "readelf-tests: FAIL (readelf-test.sh)"
	exit 1
fi

count=$(tail -n 1 "$work/readelf-test.log" | sed -n 's/^checks \([0-9][0-9]*\)$/\1/p')
if [ -z "$count" ]; then
	cat "$work/readelf-test.log"
	echo "readelf-tests: FAIL (readelf-test.sh printed no check count)"
	exit 1
fi

echo "readelf-tests: PASS ($count checks)"
exit 0
