#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the host tests of userland/base/common with the host compiler
# and the sanitizers, runs them, and prints one result line.
#
# usage: sh run-host.sh
#
# ZCC_AS names the assembler of the fixtures (default: the zcc assembler
# built under build/zcc/bin of the checkout).  It is called as
# "$ZCC_AS -o OBJECT SOURCE".  TMPDIR names the directory of the build
# products (default: build/tmp of the checkout).
#
# A test is added by writing tests/NAME-test.c, which is built together with
# NAME.c of the directory above and runs with the directory of the assembled
# fixtures as its only argument; it prints "checks N" as its last line.
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
common_dir=$(cd "$script_dir/.." && pwd)
root=$(cd "$script_dir/../../../.." && pwd)

# The tests, one name per test source.
tests="elf_file"

work=${TMPDIR:-$root/build/tmp}/common-tests
rm -rf "$work"
mkdir -p "$work/fixtures"

# Finds the assembler of the fixtures, building the zcc host tools if needed.
as_command=${ZCC_AS:-$root/build/zcc/bin/as}
if [ -z "${ZCC_AS:-}" ] && [ ! -x "$as_command" ]; then
	if ! sh "$root/userland/base/cc/tests/build-host-tools.sh" "$root/build/zcc/bin" > "$work/tools.log" 2>&1; then
		echo "common-tests: FAIL (building the zcc host tools, see $work/tools.log)"
		exit 1
	fi
fi

# Assembles every fixture.
for source in "$script_dir"/fixtures/*.s; do
	object=$work/fixtures/$(basename "$source" .s).o
	if ! $as_command -o "$object" "$source"; then
		echo "common-tests: FAIL (assembling $source)"
		exit 1
	fi
done

# Builds and runs every test, adding up its checks.
total=0
for name in $tests; do
	if ! gcc -std=c11 -Wall -Wextra -Werror -g \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	    -I "$root" -o "$work/$name-test" \
	    "$script_dir/$name-test.c" "$common_dir/$name.c"; then
		echo "common-tests: FAIL (building $name-test)"
		exit 1
	fi
	if ! "$work/$name-test" "$work/fixtures" > "$work/$name-test.log" 2>&1; then
		cat "$work/$name-test.log"
		echo "common-tests: FAIL ($name-test)"
		exit 1
	fi
	count=$(tail -n 1 "$work/$name-test.log" | sed -n 's/^checks \([0-9][0-9]*\)$/\1/p')
	if [ -z "$count" ]; then
		cat "$work/$name-test.log"
		echo "common-tests: FAIL ($name-test printed no check count)"
		exit 1
	fi
	total=$((total + count))
done

echo "common-tests: PASS ($total checks)"
exit 0
