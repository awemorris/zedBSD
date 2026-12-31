#!/bin/sh
# Runs the specification's tests of WebAssembly (WPT's wasm/core/js) on
# libbrowser's modules and instances, without JavaScript: wasm-spec-commands.py
# turns each file into commands and wasm-spec-run.c runs them.  WASM_SPEC
# names the directory (core/js); without it the test says SKIP.  Passes when no
# check fails and the modules refused are exactly the ones listed below, which
# are of WebAssembly 3.0's forms that this engine does not have.
# Last line: browser-wasm-spec-host-test: PASS, FAIL or SKIP.
#   WASM_SPEC=DIR sh tests/browser-wasm-spec-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-wasm-spec}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
directory=userland/desktop/libbrowser
name=browser-wasm-spec-host-test
if [ -z "${WASM_SPEC:-}" ] || [ ! -d "${WASM_SPEC:-}" ]; then
	echo "$name: SKIP (set WASM_SPEC to the directory of the specification's JavaScript tests)"
	exit 0
fi
mkdir -p "$out"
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
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

cc=${CC:-cc}
flags="-std=gnu17 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror $heap_flags"
includes="-I. -Iapps/keiland/include -I$build/include -I$directory"
/usr/bin/python3 -I tests/wasm-spec-commands.py "$WASM_SPEC" "$out/commands.txt" ||
	{ echo "$name: FAIL (commands)"; exit 1; }
# shellcheck disable=SC2086
"$cc" $flags $includes tests/wasm-spec-run.c userland/tests/browser-threads/threads-posix.c \
    $objects $libraries -lpthread -lm -o "$out/run" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 900 "$out/run" "$out/commands.txt" >"$out/results.txt" || { echo "$name: FAIL (run, see $out/results.txt)"; exit 1; }

# The modules this engine refuses, by file and line: those of the forms of
# WebAssembly 3.0 (typed references, the types of garbage collection, tail
# calls, more than one memory, tags, an initializer of a table), and one table
# of 4294967295 entries, past the 10000000 the reader takes.
cat >"$out/refused-expected.txt" <<'REFUSED'
br_on_non_null.wast.js:28
br_on_non_null.wast.js:34
br_on_non_null.wast.js:4
br_on_null.wast.js:22
br_on_null.wast.js:28
br_on_null.wast.js:4
br_table.wast.js:4
bulk-memory/table-sub.wast.js:4
bulk-memory/table_init.wast.js:2494
call_ref.wast.js:100
call_ref.wast.js:4
call_ref.wast.js:82
call_ref.wast.js:91
elem.wast.js:16
elem.wast.js:298
elem.wast.js:304
elem.wast.js:310
elem.wast.js:316
elem.wast.js:322
elem.wast.js:328
elem.wast.js:334
elem.wast.js:340
elem.wast.js:352
elem.wast.js:358
elem.wast.js:364
elem.wast.js:370
elem.wast.js:376
elem.wast.js:382
imports.wast.js:274
imports.wast.js:280
imports.wast.js:286
imports.wast.js:292
imports.wast.js:298
imports.wast.js:4
imports.wast.js:49
instance.wast.js:22
instance.wast.js:4
instance.wast.js:40
instance.wast.js:58
instance.wast.js:69
linking.wast.js:132
linking.wast.js:143
linking.wast.js:157
linking.wast.js:163
linking.wast.js:169
linking.wast.js:175
linking.wast.js:181
linking.wast.js:187
linking.wast.js:193
linking.wast.js:199
linking.wast.js:205
linking.wast.js:211
linking.wast.js:241
linking.wast.js:247
linking.wast.js:253
linking.wast.js:259
linking.wast.js:265
linking.wast.js:271
linking.wast.js:277
linking.wast.js:283
linking.wast.js:289
linking.wast.js:295
linking.wast.js:301
linking.wast.js:307
linking.wast.js:542
linking.wast.js:553
linking.wast.js:571
linking.wast.js:577
local_init.wast.js:31
local_init.wast.js:4
ref.wast.js:4
ref_as_non_null.wast.js:25
ref_as_non_null.wast.js:4
ref_is_null.wast.js:4
ref_is_null.wast.js:64
ref_null.wast.js:16
ref_null.wast.js:25
ref_null.wast.js:4
ref_null.wast.js:67
ref_null.wast.js:70
ref_null.wast.js:73
ref_null.wast.js:76
ref_null.wast.js:79
ref_null.wast.js:82
return_call.wast.js:127
return_call.wast.js:133
return_call.wast.js:4
return_call_indirect.wast.js:211
return_call_indirect.wast.js:217
return_call_indirect.wast.js:4
return_call_ref.wast.js:106
return_call_ref.wast.js:130
return_call_ref.wast.js:139
return_call_ref.wast.js:148
return_call_ref.wast.js:4
table.wast.js:145
table.wast.js:154
table.wast.js:40
table.wast.js:61
type-canon.wast.js:10
type-canon.wast.js:4
type-equivalence.wast.js:10
type-equivalence.wast.js:103
type-equivalence.wast.js:112
type-equivalence.wast.js:118
type-equivalence.wast.js:127
type-equivalence.wast.js:133
type-equivalence.wast.js:142
type-equivalence.wast.js:148
type-equivalence.wast.js:157
type-equivalence.wast.js:16
type-equivalence.wast.js:22
type-equivalence.wast.js:28
type-equivalence.wast.js:4
type-equivalence.wast.js:46
type-equivalence.wast.js:55
type-equivalence.wast.js:64
type-equivalence.wast.js:73
type-equivalence.wast.js:82
type-equivalence.wast.js:88
type-equivalence.wast.js:97
type-rec.wast.js:105
type-rec.wast.js:114
type-rec.wast.js:16
type-rec.wast.js:22
type-rec.wast.js:34
type-rec.wast.js:4
type-rec.wast.js:40
type-rec.wast.js:58
type-rec.wast.js:69
type-rec.wast.js:75
type-rec.wast.js:87
type-rec.wast.js:96
unreached-valid.wast.js:4
unreached-valid.wast.js:46
REFUSED
awk '$1 == "refused" { print $2 ":" $3 }' "$out/results.txt" | LC_ALL=C sort >"$out/refused.txt"
grep -c '^pass ' "$out/results.txt" | sed 's/^/passed: /'
grep '^fail ' "$out/results.txt" | head -40
awk '$1 == "unread"' "$out/results.txt" | awk '{ n[$2]++ } END { for (f in n) print "unread:", f, n[f] }' | sort
tail -1 "$out/results.txt"
grep -q '^fail ' "$out/results.txt" && { echo "$name: FAIL"; exit 1; }
diff "$out/refused-expected.txt" "$out/refused.txt" || { echo "$name: FAIL (refused modules)"; exit 1; }
echo "$name: PASS"
