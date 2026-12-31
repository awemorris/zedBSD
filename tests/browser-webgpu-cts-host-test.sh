#!/bin/sh
# Checks tests/browser-webgpu-cts.py on the suite's own unit tests, which need no GPU: prepare turns the
# suite (a second time nothing), run passes every unittests:* case, and a run that is resumed after a part
# of it shows no broken case against the first.  WEBGPU_CTS names the suite's directory (the one that holds
# src/); without it the test is skipped.  The files in WORK_DIR are written over, and none is removed.
# Last line: browser-webgpu-cts-host-test: PASS, FAIL or SKIP.
#   WEBGPU_CTS=DIR [BROWSER=path/to/browser] sh tests/browser-webgpu-cts-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=/usr/bin/python3
name=browser-webgpu-cts-host-test
tool=$root/tests/browser-webgpu-cts.py
suite=${WEBGPU_CTS:-}
if [ -z "$suite" ] || [ ! -d "$suite/src" ]; then
	echo "$name: SKIP (WEBGPU_CTS names no suite)"
	exit 0
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-webgpu-cts}
mkdir -p "$work" || exit 1

fail() {
	echo "FAIL: $1"
	echo "$name: FAIL"
	exit 1
}

timeout 600 "$python" -I "$tool" prepare --suite "$suite" --out "$work/built" || fail prepare
again=$(timeout 60 "$python" -I "$tool" prepare --suite "$suite" --out "$work/built") || fail "prepare again"
case $again in
*"turned 0,"*"copied 0,"*) ;;
*) fail "prepare turned or copied again: $again" ;;
esac

# Every unit test passes and every file is finished.
timeout 600 "$python" -I "$tool" run --built "$work/built" --browser "$browser" --out "$work/all" \
	--only 'unittests:*' >"$work/all.log" 2>&1 || fail "run (see $work/all.log)"
files=$(grep -vc '^#' "$work/all/files.tsv")
unfinished=$(awk -F'\t' '!/^#/ && $3 != "done"' "$work/all/files.tsv")
[ "$files" -ge 20 ] && [ -z "$unfinished" ] || fail "files not finished ($files listed): $unfinished"
cases=$(grep -vc '^#' "$work/all/results.tsv")
bad=$(awk -F'\t' '!/^#/ && $3 != "pass" && $3 != "skip"' "$work/all/results.tsv" | head -20)
[ "$cases" -ge 1000 ] && [ -z "$bad" ] || fail "cases not passed ($cases run): $bad"

# A part, then the rest with --resume: the part is left out, and nothing broke against the first run.
timeout 120 "$python" -I "$tool" run --built "$work/built" --browser "$browser" --out "$work/part" \
	--only 'unittests:basic,*' >"$work/part.log" 2>&1 || fail "part run (see $work/part.log)"
timeout 600 "$python" -I "$tool" run --built "$work/built" --browser "$browser" --out "$work/part" \
	--only 'unittests:*' --resume --baseline "$work/all/results.tsv" >"$work/resume.log" 2>&1 ||
	fail "resumed run (see $work/resume.log)"
grep -q ' unittests:basic:\*:' "$work/resume.log" && fail "a finished file ran again"
grep -q '^broken: 0$' "$work/resume.log" && grep -q '^gone: 0$' "$work/resume.log" ||
	fail "resumed run differs (see $work/resume.log)"
[ "$(grep -vc '^#' "$work/part/results.tsv")" -eq "$cases" ] || fail "resumed run has other cases"

echo "$name: PASS"
