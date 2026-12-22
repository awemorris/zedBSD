#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the objdump command with the host compiler and the sanitizers,
# assembles and links the fixtures with the zcc tools, runs the checks of
# objdump-test.sh and the checks of the x86_64, arm64 and riscv64 decoders (the
# table of pairs, the round trip through the assembler and the code of the
# compiler), and prints one result line.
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

work=${TMPDIR:-$root/build/tmp}/objdump-tests
rm -rf "$work"
mkdir -p "$work/fixtures"

# Finds the zcc assembler and linker, building the zcc host tools if needed.
zcc_bin=${ZCC_BIN:-$root/build/zcc/bin}
if [ -z "${ZCC_BIN:-}" ] && { [ ! -x "$zcc_bin/as" ] || [ ! -x "$zcc_bin/ld" ]; }; then
	if ! sh "$root/userland/base/cc/tests/build-host-tools.sh" "$zcc_bin" > "$work/tools.log" 2>&1; then
		echo "objdump-tests: FAIL (building the zcc host tools, see $work/tools.log)"
		exit 1
	fi
fi

# Builds the command with the sanitizers on.
if ! gcc -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I "$root" -o "$work/objdump" \
    "$root/userland/base/objdump/main.c" \
    "$root/userland/base/objdump/dis.c" \
    "$root/userland/base/objdump/dis-none.c" \
    "$root/userland/base/objdump/dis-x86_64.c" \
    "$root/userland/base/objdump/dis-x86_64-tables.c" \
    "$root/userland/base/objdump/dis-arm64.c" \
    "$root/userland/base/objdump/dis-arm64-tables.c" \
    "$root/userland/base/objdump/dis-riscv64.c" \
    "$root/userland/base/objdump/dis-riscv64-tables.c" \
    "$root/userland/base/readelf/names.c" \
    "$root/userland/base/common/elf_file.c" > "$work/build.log" 2>&1; then
	cat "$work/build.log"
	echo "objdump-tests: FAIL (building objdump)"
	exit 1
fi

fixtures=$work/fixtures
source_dir=$script_dir/fixtures

# Assembles every fixture.
for source in "$source_dir"/*.s; do
	name=$(basename "$source" .s)
	if ! "$zcc_bin/as" -o "$fixtures/$name.o" "$source"; then
		echo "objdump-tests: FAIL (assembling $source)"
		exit 1
	fi
done

# The stub C library and the position-independent program that uses it.
if ! "$zcc_bin/ld" -shared -soname libc.so -o "$fixtures/libc.so" "$fixtures/stub-libc.o"; then
	echo "objdump-tests: FAIL (linking the stub C library)"
	exit 1
fi

if ! "$zcc_bin/ld" -pie --dynamic-linker=/lib/ld.so -o "$fixtures/program" "$fixtures/program.o" -L "$fixtures" -l:libc.so; then
	echo "objdump-tests: FAIL (linking the program)"
	exit 1
fi

# The static program whose code names the addresses of its symbols.
if ! "$zcc_bin/ld" -static -o "$fixtures/branch" "$fixtures/branch.o"; then
	echo "objdump-tests: FAIL (linking the branch program)"
	exit 1
fi

# Runs the checks; the last line they print is "checks N" after a pass.
if ! sh "$script_dir/objdump-test.sh" "$work/objdump" "$fixtures" "$work" > "$work/objdump-test.log" 2>&1; then
	cat "$work/objdump-test.log"
	echo "objdump-tests: FAIL (objdump-test.sh)"
	exit 1
fi

count=$(tail -n 1 "$work/objdump-test.log" | sed -n 's/^checks \([0-9][0-9]*\)$/\1/p')
if [ -z "$count" ]; then
	cat "$work/objdump-test.log"
	echo "objdump-tests: FAIL (objdump-test.sh printed no check count)"
	exit 1
fi

# Builds and runs the table test of the x86_64 decoder, with the sanitizers on.
if ! gcc -std=c11 -Wall -Wextra -Werror -g \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I "$root" -o "$work/dis-x86_64-test" \
    "$script_dir/dis-x86_64-test.c" \
    "$root/userland/base/objdump/dis-x86_64.c" \
    "$root/userland/base/objdump/dis-x86_64-tables.c" > "$work/dis-build.log" 2>&1; then
	cat "$work/dis-build.log"
	echo "objdump-tests: FAIL (building dis-x86_64-test)"
	exit 1
fi

if ! ASAN_OPTIONS=detect_leaks=0 "$work/dis-x86_64-test" "$script_dir/x86_64-pairs.txt" > "$work/dis-x86_64-test.log" 2>&1; then
	cat "$work/dis-x86_64-test.log"
	echo "objdump-tests: FAIL (dis-x86_64-test)"
	exit 1
fi

pair_count=$(tail -n 1 "$work/dis-x86_64-test.log" | sed -n 's/^checks \([0-9][0-9]*\)$/\1/p')
if [ -z "$pair_count" ]; then
	cat "$work/dis-x86_64-test.log"
	echo "objdump-tests: FAIL (dis-x86_64-test printed no check count)"
	exit 1
fi

# Round trip of the texts through the assembler.
if ! sh "$script_dir/x86_64-roundtrip.sh" "$zcc_bin/as" "$work/objdump" "$script_dir/x86_64-pairs.txt" \
    "$root/userland/base/cc/tests/unit/test_x64_enc.c" "$work" > "$work/roundtrip.log" 2>&1; then
	cat "$work/roundtrip.log"
	echo "objdump-tests: FAIL (x86_64-roundtrip.sh)"
	exit 1
fi

round_count=$(tail -n 1 "$work/roundtrip.log" | sed -n 's/^roundtrip \([0-9][0-9]*\)$/\1/p')
if [ -z "$round_count" ]; then
	cat "$work/roundtrip.log"
	echo "objdump-tests: FAIL (x86_64-roundtrip.sh printed no count)"
	exit 1
fi

# The code the zcc compiler makes, and a section that ends in an instruction.
if ! sh "$script_dir/x86_64-real.sh" "$zcc_bin/cc" "$work/objdump" "$zcc_bin/as" "$root" "$work" > "$work/real.log" 2>&1; then
	cat "$work/real.log"
	echo "objdump-tests: FAIL (x86_64-real.sh)"
	exit 1
fi

real_count=$(tail -n 1 "$work/real.log" | sed -n 's/^real \([0-9][0-9]*\)$/\1/p')
if [ -z "$real_count" ]; then
	cat "$work/real.log"
	echo "objdump-tests: FAIL (x86_64-real.sh printed no count)"
	exit 1
fi

# Builds and runs the table test of the arm64 decoder, with the sanitizers on.
if ! gcc -std=c11 -Wall -Wextra -Werror -g \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I "$root" -o "$work/dis-arm64-test" \
    "$script_dir/dis-arm64-test.c" \
    "$root/userland/base/objdump/dis-arm64.c" \
    "$root/userland/base/objdump/dis-arm64-tables.c" > "$work/dis-arm64-build.log" 2>&1; then
	cat "$work/dis-arm64-build.log"
	echo "objdump-tests: FAIL (building dis-arm64-test)"
	exit 1
fi

if ! ASAN_OPTIONS=detect_leaks=0 "$work/dis-arm64-test" "$script_dir/arm64-pairs.txt" > "$work/dis-arm64-test.log" 2>&1; then
	cat "$work/dis-arm64-test.log"
	echo "objdump-tests: FAIL (dis-arm64-test)"
	exit 1
fi

arm_pair_count=$(tail -n 1 "$work/dis-arm64-test.log" | sed -n 's/^checks \([0-9][0-9]*\)$/\1/p')
if [ -z "$arm_pair_count" ]; then
	cat "$work/dis-arm64-test.log"
	echo "objdump-tests: FAIL (dis-arm64-test printed no check count)"
	exit 1
fi

# Round trip of the texts of the arm64 decoder through the assembler.
if ! sh "$script_dir/arm64-roundtrip.sh" "$zcc_bin/as" "$work/objdump" "$script_dir/arm64-pairs.txt" \
    "$root/userland/base/cc/tests/unit/test_a64_enc.c" "$work" > "$work/arm64-roundtrip.log" 2>&1; then
	cat "$work/arm64-roundtrip.log"
	echo "objdump-tests: FAIL (arm64-roundtrip.sh)"
	exit 1
fi

arm_round_count=$(tail -n 1 "$work/arm64-roundtrip.log" | sed -n 's/^roundtrip \([0-9][0-9]*\)$/\1/p')
if [ -z "$arm_round_count" ]; then
	cat "$work/arm64-roundtrip.log"
	echo "objdump-tests: FAIL (arm64-roundtrip.sh printed no count)"
	exit 1
fi

# The code the zcc compiler makes for arm64, and sections that end in the middle of an instruction.
if ! sh "$script_dir/arm64-real.sh" "$zcc_bin/cc" "$work/objdump" "$zcc_bin/as" "$root" "$work" > "$work/arm64-real.log" 2>&1; then
	cat "$work/arm64-real.log"
	echo "objdump-tests: FAIL (arm64-real.sh)"
	exit 1
fi

arm_real_count=$(tail -n 1 "$work/arm64-real.log" | sed -n 's/^real \([0-9][0-9]*\)$/\1/p')
if [ -z "$arm_real_count" ]; then
	cat "$work/arm64-real.log"
	echo "objdump-tests: FAIL (arm64-real.sh printed no count)"
	exit 1
fi

# Builds and runs the table test of the riscv64 decoder, with the sanitizers on.
if ! gcc -std=c11 -Wall -Wextra -Werror -g \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I "$root" -o "$work/dis-riscv64-test" \
    "$script_dir/dis-riscv64-test.c" \
    "$root/userland/base/objdump/dis-riscv64.c" \
    "$root/userland/base/objdump/dis-riscv64-tables.c" > "$work/dis-riscv64-build.log" 2>&1; then
	cat "$work/dis-riscv64-build.log"
	echo "objdump-tests: FAIL (building dis-riscv64-test)"
	exit 1
fi

if ! ASAN_OPTIONS=detect_leaks=0 "$work/dis-riscv64-test" "$script_dir/riscv64-pairs.txt" > "$work/dis-riscv64-test.log" 2>&1; then
	cat "$work/dis-riscv64-test.log"
	echo "objdump-tests: FAIL (dis-riscv64-test)"
	exit 1
fi

rv_pair_count=$(tail -n 1 "$work/dis-riscv64-test.log" | sed -n 's/^checks \([0-9][0-9]*\)$/\1/p')
if [ -z "$rv_pair_count" ]; then
	cat "$work/dis-riscv64-test.log"
	echo "objdump-tests: FAIL (dis-riscv64-test printed no check count)"
	exit 1
fi

# Round trip of the texts of the riscv64 decoder through the assembler.
if ! sh "$script_dir/riscv64-roundtrip.sh" "$zcc_bin/as" "$work/objdump" "$script_dir/riscv64-pairs.txt" \
    "$root/userland/base/cc/tests/unit/test_rv_enc.c" "$work" > "$work/riscv64-roundtrip.log" 2>&1; then
	cat "$work/riscv64-roundtrip.log"
	echo "objdump-tests: FAIL (riscv64-roundtrip.sh)"
	exit 1
fi

rv_round_count=$(tail -n 1 "$work/riscv64-roundtrip.log" | sed -n 's/^roundtrip \([0-9][0-9]*\)$/\1/p')
if [ -z "$rv_round_count" ]; then
	cat "$work/riscv64-roundtrip.log"
	echo "objdump-tests: FAIL (riscv64-roundtrip.sh printed no count)"
	exit 1
fi

# The code the zcc compiler makes for riscv64, and sections that end in the middle of an instruction.
if ! sh "$script_dir/riscv64-real.sh" "$zcc_bin/cc" "$work/objdump" "$zcc_bin/as" "$root" "$work" > "$work/riscv64-real.log" 2>&1; then
	cat "$work/riscv64-real.log"
	echo "objdump-tests: FAIL (riscv64-real.sh)"
	exit 1
fi

rv_real_count=$(tail -n 1 "$work/riscv64-real.log" | sed -n 's/^real \([0-9][0-9]*\)$/\1/p')
if [ -z "$rv_real_count" ]; then
	cat "$work/riscv64-real.log"
	echo "objdump-tests: FAIL (riscv64-real.sh printed no count)"
	exit 1
fi

# Shows the numbers the round trip and the real code recorded.
grep -v -e '^roundtrip ' -e '^real ' "$work/roundtrip.log" "$work/real.log" "$work/arm64-roundtrip.log" "$work/arm64-real.log" "$work/riscv64-roundtrip.log" "$work/riscv64-real.log" | sed 's/^[^:]*://'

total=$((count + pair_count + round_count + real_count + arm_pair_count + arm_round_count + arm_real_count + rv_pair_count + rv_round_count + rv_real_count))
echo "objdump-tests: PASS ($total checks)"
exit 0
