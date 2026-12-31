#!/bin/sh
# Checks the WebAssembly validator (libbrowser/wasm/validate.c and
# instruction.c, over module.c and reader.c) linked alone, under ASan and
# UBSan.  When WASM_SPEC names the directory of the specification's tests in
# JavaScript (core/js), the modules of its module(), assert_invalid() and
# assert_malformed() lines (in it and in its bulk-memory directory) are checked
# too and compared with what each line expects.
# Last line: browser-wasm-validate-host-test: PASS or FAIL.
#   sh tests/browser-wasm-validate-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-wasm-validate-host-test}
name=browser-wasm-validate-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# The engine's files are compiled with the test's allocator, so that each allocation can be made to fail.
cat >"$work/alloc-wrap.h" <<'WRAP'
#include <stddef.h>
#include <stdlib.h>
void *wasm_test_malloc(size_t size);
void *wasm_test_calloc(size_t count, size_t size);
void *wasm_test_realloc(void *pointer, size_t size);
#define malloc(sz) wasm_test_malloc(sz)
#define calloc(n, sz) wasm_test_calloc((n), (sz))
#define realloc(p, sz) wasm_test_realloc((p), (sz))
WRAP
objects=
for source in module reader instruction validate; do
	"$cc" $cflags $includes -include "$work/alloc-wrap.h" -c "$directory/wasm/$source.c" -o "$work/$source.o" || {
		echo "$name: FAIL (build $source.c)"
		exit 1
	}
	objects="$objects $work/$source.o"
done
"$cc" $cflags $includes -c tests/browser-wasm-validate-host-test.c -o "$work/test.o" &&
"$cc" $cflags "$work/test.o" $objects -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

cases=
if [ -n "${WASM_SPEC:-}" ] && [ -d "$WASM_SPEC" ]; then
	cases=$work/spec-cases.txt
	/usr/bin/python3 -I - "$WASM_SPEC" "$cases" <<'PY' || { echo "$name: FAIL (spec extraction)"; exit 1; }
import os, re, sys

directory, output = sys.argv[1], sys.argv[2]
# A call with a literal of \xNN escapes only; the expectation is the function's name.
# A module() that the harness itself makes to compare results is marked "wrapper".
call = re.compile(r'(?<![A-Za-z0-9_])(module|assert_invalid|assert_malformed)\("((?:\\x[0-9a-fA-F]{2})*)"(, "wrapper")?')
expectation = {"module": "valid", "assert_invalid": "invalid", "assert_malformed": "malformed"}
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
                    data = found.group(2).replace("\\x", "")
                    mark = "+wrapper" if found.group(3) else ""
                    out.write("%s %s:%d%s %s\n" % (expectation[found.group(1)], base, number, mark, data))
                    count += 1
print("spec cases: %d" % count)
PY
else
	echo "SKIP spec (set WASM_SPEC to the directory of the specification's JavaScript tests)"
fi

if [ -n "$cases" ]; then
	WASM_SPEC_CASES=$cases ASAN_OPTIONS=detect_leaks=1 timeout 900 "$work/test"
else
	ASAN_OPTIONS=detect_leaks=1 timeout 900 "$work/test"
fi
exit $?
