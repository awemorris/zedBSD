#!/bin/sh
# Checks the translation of WebAssembly's functions into code units of raw
# numbers (libbrowser/wasm/compile.c): the functions are read, validated,
# translated and run by the virtual machine of the Linux host libbrowser
# objects; the translator and the module reader are compiled here with the
# test's allocator under ASan and UBSan, so that each allocation can be made
# to fail.  When WASM_SPEC names the directory of the specification's tests in
# JavaScript (core/js), every function of every module of theirs that the
# validator accepts is translated and checked too.
# Last line: browser-wasm-compile-host-test: PASS or FAIL.
#   sh tests/browser-wasm-compile-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
out=${1:-${TMPDIR:-$root/build/tmp}/browser-wasm-compile}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
name=browser-wasm-compile-host-test
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
[ -f "$library" ] || { echo "$name: FAIL (no $library)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

link=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" -n \
    -W "$build/obj/userland/desktop/libbrowser/vm/object.o" "$library" 2>/dev/null |
    grep -- '-soname,libbrowser.so ')
[ -n "$link" ] || { echo "$name: FAIL (no link command for $library)"; exit 1; }
objects=
libraries=
for word in $link; do
	case $word in
	*/wasm/module.o|*/wasm/reader.o|*/wasm/instruction.o|*/wasm/validate.o|*/wasm/compile.o|*/wasm/table.o) ;;
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

cc=${CC:-cc}
directory=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$build/include -I$directory"
sanitize="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
cflags="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $sanitize $heap_flags"

# The translator and what it reads with are compiled with the test's allocator, so that each allocation can be made to fail.
cat >"$out/alloc-wrap.h" <<'WRAP'
#include <stddef.h>
#include <stdlib.h>
void *wasm_test_malloc(size_t size);
void *wasm_test_calloc(size_t count, size_t size);
void *wasm_test_realloc(void *pointer, size_t size);
#define malloc(sz) wasm_test_malloc(sz)
#define calloc(n, sz) wasm_test_calloc((n), (sz))
#define realloc(p, sz) wasm_test_realloc((p), (sz))
WRAP
cat >"$out/retarget.h" <<'RETARGET'
extern int wasm_test_retarget;
#define COMPILE_RETARGET wasm_test_retarget
RETARGET
wasm_objects=
for source in module reader instruction validate compile table; do
	extra=
	# The test turns the writing of results into locals off and on.
	[ "$source" = compile ] && extra="-include $out/retarget.h"
	# shellcheck disable=SC2086
	"$cc" $cflags $includes -include "$out/alloc-wrap.h" $extra -c "$directory/wasm/$source.c" -o "$out/$source.o" || {
		echo "$name: FAIL (build $source.c)"
		exit 1
	}
	wasm_objects="$wasm_objects $out/$source.o"
done

# shellcheck disable=SC2086
"$cc" $cflags $includes tests/browser-wasm-compile-host-test.c $wasm_objects $objects $libraries -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

cases=
if [ -n "${WASM_SPEC:-}" ] && [ -d "$WASM_SPEC" ]; then
	cases=$out/spec-cases.txt
	/usr/bin/python3 -I - "$WASM_SPEC" "$cases" <<'PY' || { echo "$name: FAIL (spec extraction)"; exit 1; }
import os, re, sys

directory, output = sys.argv[1], sys.argv[2]
# A module() call with a literal of \xNN escapes only.
call = re.compile(r'(?<![A-Za-z0-9_])module\("((?:\\x[0-9a-fA-F]{2})*)"')
files = [os.path.join(directory, n) for n in sorted(os.listdir(directory))]
bulk = os.path.join(directory, "bulk-memory")
if os.path.isdir(bulk):
    files += [os.path.join(bulk, n) for n in sorted(os.listdir(bulk))]
count = 0
with open(output, "w") as out:
    for path in files:
        if not path.endswith(".wast.js"):
            continue
        base = os.path.relpath(path, directory)
        with open(path, encoding="utf-8") as source:
            for number, line in enumerate(source, 1):
                for found in call.finditer(line):
                    out.write("%s:%d %s\n" % (base, number, found.group(1).replace("\\x", "")))
                    count += 1
print("spec modules: %d" % count)
PY
else
	echo "SKIP spec (set WASM_SPEC to the directory of the specification's JavaScript tests)"
fi

WASM_SPEC_CASES=$cases ASAN_OPTIONS=detect_leaks=1 timeout 900 "$out/test"
status=$?
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL (status $status)"
	exit 1
fi
echo "$name: PASS"
