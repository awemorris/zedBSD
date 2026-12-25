#!/bin/sh
# Checks Hangul Jamo line breaking (UAX #14 LB26/LB27/LB31) on the Linux host
# using --dump=layout: Jamo/syllable pairs forbidden by LB26 stay on one line,
# other Jamo/syllable and Jamo/CJK pairs break across lines, punctuation and
# glue still forbid breaks, and existing syllable/CJK/kana breaking is unchanged.
# Last line: browser-linebreak-hangul-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-linebreak-hangul-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-linebreak-hangul}
name=browser-linebreak-hangul-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

check_lines() {
	case_name=$1
	content=$2
	want_lines=$3
	cat > "$work/$case_name.html" <<HTML
<!DOCTYPE html><meta charset="utf-8">
<style>body{margin:0}div{width:1px;font:16px/20px sans-serif}</style>
<div>${content}</div>
HTML
	timeout 60 "$browser" --dump=layout --width=200 --height=200 "$work/$case_name.html" > "$work/$case_name.out" 2>&1
	got=$(grep -c '^      line ' "$work/$case_name.out" || true)
	if [ "$got" = "$want_lines" ]; then
		echo "PASS $case_name (lines=$got)"
	else
		echo "FAIL $case_name: got lines=$got, want lines=$want_lines"
		failed=1
	fi
}

# LB26: do not break within a Korean syllable.
check_lines "lb26-jl-jl"       "&#x1100;&#x1100;"         1
check_lines "lb26-extjl-jl"    "&#xa960;&#x1100;"         1
check_lines "lb26-jl-jv"       "&#x1100;&#x1161;"         1
check_lines "lb26-jl-extjv"    "&#x1100;&#xd7b0;"         1
check_lines "lb26-jl-h2"       "&#x1100;&#xac00;"         1
check_lines "lb26-jl-h3"       "&#x1100;&#xac01;"         1
check_lines "lb26-jv-jv"       "&#x1161;&#x1161;"         1
check_lines "lb26-jv-jt"       "&#x1161;&#x11a8;"         1
check_lines "lb26-jv-extjt"    "&#x1161;&#xd7cb;"         1
check_lines "lb26-h2-jv"       "&#xac00;&#x1161;"         1
check_lines "lb26-h2-jt"       "&#xac00;&#x11a8;"         1
check_lines "lb26-jt-jt"       "&#x11a8;&#x11a8;"         1
check_lines "lb26-h3-jt"       "&#xac01;&#x11a8;"         1
check_lines "lb26-jl-jv-jt"    "&#x1100;&#x1161;&#x11a8;" 1

# Pairs not protected by LB26 break (LB31 / CJK rule).
check_lines "break-jt-jl"      "&#x11a8;&#x1100;"         2
check_lines "break-jv-jl"      "&#x1161;&#x1100;"         2
check_lines "break-jl-jt"      "&#x1100;&#x11a8;"         2
check_lines "break-h3-jv"      "&#xac01;&#x1161;"         2
check_lines "break-extjt-extjl" "&#xd7cb;&#xa960;"        2
check_lines "break-two-syl"    "&#x1100;&#x1161;&#x11a8;&#x1100;&#x1161;&#x11a8;" 2
check_lines "break-jl-cjk"     "&#x1100;&#x6f22;"         2
check_lines "break-cjk-jt"     "&#x6f22;&#x11a8;"         2

# Punctuation and glue still forbid breaks.
check_lines "punct-open-jl"    "(&#x1100;"                1
check_lines "punct-jt-close"   "&#x11a8;)"                1
check_lines "glue-jt-nbsp-jl"  "&#x11a8;&#x00a0;&#x1100;" 1

# Unchanged existing syllable, CJK and kana breaking.
check_lines "reg-h2-h2"        "&#xac00;&#xac00;"         2
check_lines "reg-h3-h2"        "&#xac01;&#xac00;"         2
check_lines "reg-cjk-cjk"      "&#x6f22;&#x5b57;"         2
check_lines "reg-kana-kana"    "&#x3042;&#x3044;"         2
check_lines "reg-kana-small"   "&#x3042;&#x3063;"         1

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
