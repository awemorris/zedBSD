#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs the host unit tests of the C compiler tools.
#
# usage: sh userland/base/cc/tests/run-host.sh [-c CC] [-o OUTDIR] NAME... | all
#
# Every program source of the tools (not the tests) is compiled with the
# host compiler under AddressSanitizer and UndefinedBehaviorSanitizer into
# OUTDIR/libcctools.a, without the nine files that hold a main; the programs
# cc, c89, c99, c11, c17, c23, cpp, as and ld and the test tools are linked
# into OUTDIR/bin.
# Each NAME (with or without the "test_" prefix) is tests/unit/test_NAME.c,
# linked with libcctools.a and the helpers it includes, run with ZCC_HOST_BIN
# set to OUTDIR/bin, and judged by its last output line.  The last line of
# this script is "run-host: PASS (N tests, T todo)" or
# "run-host: FAIL (F failed)".  "all" runs every test except the deferred
# ones (none at present).  The test tools (elfdump, irrun, ccrun, gen-expr)
# are built for named tests as for "all", so that a test that reads an
# object through them does not skip.  rvcscan (the scanner for compressed
# instructions of riscv64) is built beside them, on its own.
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
cc_dir=$(cd "$script_dir/.." && pwd)
tree=$(cd "$cc_dir/../../.." && pwd)

compiler=${HOSTCC:-cc}
outdir=$tree/build/ws425-host

flags="-std=c89 -pedantic -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all -I $cc_dir"

# Compiles one source of the tools into OUTDIR/obj (the script calls itself
# so through xargs: --compile-one CC OUTDIR SOURCE).
if [ "${1:-}" = "--compile-one" ]; then
	$2 $flags -c "$cc_dir/$4" -o "$3/obj/$(echo "$4" | tr / _ | sed 's/\.c$/.o/')"
	exit $?
fi

while getopts c:o: option; do
	case $option in
	c) compiler=$OPTARG ;;
	o) outdir=$OPTARG ;;
	*) echo "usage: run-host.sh [-c CC] [-o OUTDIR] NAME... | all" >&2; exit 2 ;;
	esac
done
shift $((OPTIND - 1))
if [ $# -eq 0 ]; then
	echo "usage: run-host.sh [-c CC] [-o OUTDIR] NAME... | all" >&2
	exit 2
fi
case $outdir in
/*) ;;
*) outdir=$(pwd)/$outdir ;;
esac

# Tests "all" leaves out (none now: an unwritten test only counts as TODO).
deferred=""

mains="driver/ccd_main.c driver/ccd_c89.c driver/ccd_c99.c driver/ccd_c11.c driver/ccd_c17.c driver/ccd_c23.c cpp/pp_main.c as/as_main.c ld/ld_main.c"

mkdir -p "$outdir/obj" "$outdir/bin" "$outdir/unit" "$outdir/log"

# Lists the program sources of the tools: the manifest's .c files outside tests/.
program_sources() {
	grep '\.c$' "$script_dir/manifest.txt" | grep -v '^tests/'
}


# Compiles the program sources, four at a time.
program_sources | xargs -P 4 -n 1 sh "$0" --compile-one "$compiler" "$outdir"
if [ $? -ne 0 ]; then
	echo "run-host: FAIL (build of the tools)"
	exit 1
fi

# Builds libcctools.a afresh from every object but the nine mains.
library_objects=
for source in $(program_sources); do
	skip=0
	for main_file in $mains; do
		if [ "$source" = "$main_file" ]; then
			skip=1
		fi
	done
	if [ $skip -eq 0 ]; then
		library_objects="$library_objects $outdir/obj/$(echo "$source" | tr / _ | sed 's/\.c$/.o/')"
	fi
done
ar rcs "$outdir/libcctools.a.tmp" $library_objects && mv -f "$outdir/libcctools.a.tmp" "$outdir/libcctools.a"
if [ $? -ne 0 ]; then
	echo "run-host: FAIL (libcctools.a)"
	exit 1
fi

# Links the host programs of the tools.
link_program() {
	$compiler $flags -o "$outdir/bin/$1" "$outdir/obj/$2" "$outdir/libcctools.a"
}
link_program cc driver_ccd_main.o &&
link_program c89 driver_ccd_c89.o &&
link_program c99 driver_ccd_c99.o &&
link_program c11 driver_ccd_c11.o &&
link_program c17 driver_ccd_c17.o &&
link_program c23 driver_ccd_c23.o &&
link_program cpp cpp_pp_main.o &&
link_program as as_as_main.o &&
link_program ld ld_ld_main.o
if [ $? -ne 0 ]; then
	echo "run-host: FAIL (link of the programs)"
	exit 1
fi

# Builds the test tools (irrun, ccrun, gen-expr against libcctools.a; elfdump on its own).
build_tools() {
	for tool in irrun ccrun gen-expr; do
		$compiler $flags -o "$outdir/bin/$tool" "$script_dir/$tool.c" "$outdir/libcctools.a" || return 1
	done
	$compiler $flags -o "$outdir/bin/elfdump" "$script_dir/elfdump.c" || return 1
	$compiler $flags -o "$outdir/bin/rvcscan" "$script_dir/rvcscan.c" || return 1
	for decoder in x64dec a64dec rvdec x64run i386dec ppcdec m68kdec; do
		$compiler $flags -c "$script_dir/$decoder.c" -o "$outdir/obj/tests_$decoder.o" || return 1
	done
	return 0
}

# Lists the extra sources a test links: its helpers and the tools it
# includes (two tests outside fe_ translate C with the front end's helpers).
test_extras() {
	extras=
	case $1 in
	cg_*) extras="$extras $script_dir/unit/cg_fake.c" ;;
	as_*) extras="$extras $script_dir/unit/as_toy.c" ;;
	fe_*) extras="$extras $script_dir/unit/fe_testlib.c" ;;
	ccd_c11 | pp_embed | x64_asm | rv_asm | a64_asm | i386_asm) extras="$extras $script_dir/unit/fe_testlib.c" ;;
	ld_*) extras="$extras $script_dir/unit/lk_fake32.c" ;;
	esac
	for decoder in x64dec a64dec rvdec x64run i386dec ppcdec m68kdec; do
		if grep -q "\"tests/$decoder.h\"" "$script_dir/unit/test_$1.c"; then
			extras="$extras $script_dir/$decoder.c"
		fi
	done
	echo "$extras"
}

# Builds and runs one test; prints NAME PASS, FAIL or TODO.
run_test() {
	name=$1
	source=$script_dir/unit/test_$name.c
	if [ ! -f "$source" ]; then
		echo "$name FAIL (no tests/unit/test_$name.c)"
		return 1
	fi
	extra_objects=
	if [ "$name" = "as_main" ]; then
		$compiler $flags -Dmain=zcc_as_program_main -c "$cc_dir/as/as_main.c" -o "$outdir/unit/as_main_entry.o" || { echo "$name FAIL (build)"; return 1; }
		extra_objects="$outdir/unit/as_main_entry.o"
	fi
	if ! $compiler $flags -o "$outdir/unit/test_$name" "$source" $(test_extras "$name") $extra_objects "$outdir/libcctools.a" > "$outdir/log/test_$name.build" 2>&1; then
		echo "$name FAIL (build, see $outdir/log/test_$name.build)"
		return 1
	fi
	ZCC_HOST_BIN=$outdir/bin timeout 600 "$outdir/unit/test_$name" > "$outdir/log/test_$name.out" 2>&1
	status=$?
	last=$(tail -n 1 "$outdir/log/test_$name.out")
	case $last in
	"test_$name: PASS "*)
		if [ $status -eq 0 ]; then
			echo "$name PASS"
			return 0
		fi
		;;
	"test_$name: TODO "*)
		if [ $status -eq 0 ]; then
			echo "$name TODO"
			return 2
		fi
		;;
	esac
	echo "$name FAIL (status $status: $last)"
	return 1
}

# Builds the test tools, which some tests run through ZCC_HOST_BIN.
if ! build_tools; then
	echo "run-host: FAIL (build of the test tools)"
	exit 1
fi

# Chooses the tests to run.
names=
if [ "$1" = "all" ]; then
	for file in "$script_dir"/unit/test_*.c; do
		name=$(basename "$file" .c)
		name=${name#test_}
		case " $deferred " in
		*" $name "*) continue ;;
		esac
		names="$names $name"
	done
else
	for argument in "$@"; do
		names="$names ${argument#test_}"
	done
fi

# Runs the tests one at a time (each holds the sanitizers' memory).
total=0
failed=0
todo=0
for name in $names; do
	total=$((total + 1))
	run_test "$name"
	case $? in
	1) failed=$((failed + 1)) ;;
	2) todo=$((todo + 1)) ;;
	esac
done

# Reports the summary line.
if [ $failed -ne 0 ]; then
	echo "run-host: FAIL ($failed failed)"
	exit 1
fi
echo "run-host: PASS ($total tests, $todo todo)"
exit 0
