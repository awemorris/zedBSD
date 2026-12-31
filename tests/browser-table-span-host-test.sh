#!/bin/sh
# Checks table span attribute parsing (colspan, rowspan, col/colgroup span) on
# the Linux host using --dump=layout: leading ASCII whitespace and optional '+'
# are accepted per HTML rules for parsing non-negative integers, while invalid,
# negative and large values and a zero colspan keep their fallback/clamping, and a
# zero rowspan reaches the end of its row group.
# Last line: browser-table-span-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-span-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-span}
name=browser-table-span-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

check_td_size() {
	case_name=$1
	html=$2
	want_w=$3
	want_h=$4
	printf '%s\n' "$html" > "$work/$case_name.html"
	timeout 60 "$browser" --dump=layout --width=400 --height=300 "$work/$case_name.html" > "$work/$case_name.out" 2>&1
	got=$(awk '/block <td>/ { print $5, $6; exit }' "$work/$case_name.out")
	if [ "$got" = "$want_w $want_h" ]; then
		echo "PASS $case_name ($got)"
	else
		echo "FAIL $case_name: got '$got', want '$want_w $want_h'"
		failed=1
	fi
}

check_col_widths() {
	case_name=$1
	html=$2
	want=$3
	printf '%s\n' "$html" > "$work/$case_name.html"
	timeout 60 "$browser" --dump=layout --width=400 --height=300 "$work/$case_name.html" > "$work/$case_name.out" 2>&1
	got=$(awk '/block <td>/ { printf "%s%s", sep, $5; sep=" " } END { print "" }' "$work/$case_name.out")
	if [ "$got" = "$want" ]; then
		echo "PASS $case_name ($got)"
	else
		echo "FAIL $case_name: got '$got', want '$want'"
		failed=1
	fi
}

base='<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}table{border-collapse:collapse;table-layout:fixed;width:150px}td{padding:0;height:20px}</style>'

# Cases that require HTML non-negative integer parsing (leading whitespace / '+').
check_td_size "colspan-space" \
	"${base}<table><tr><td colspan=\" 2\"></td><td></td></tr><tr><td></td><td></td><td></td></tr></table>" \
	"100.00" "20.00"

check_td_size "colspan-ws-all" \
	"${base}<table><tr><td colspan=\"	
 2\"></td><td></td></tr><tr><td></td><td></td><td></td></tr></table>" \
	"100.00" "20.00"

check_td_size "colspan-plus" \
	"${base}<table><tr><td colspan=\" +2\"></td><td></td></tr><tr><td></td><td></td><td></td></tr></table>" \
	"100.00" "20.00"

check_td_size "rowspan-space" \
	"${base}<table><tr><td rowspan=\" 2\"></td><td></td></tr><tr><td></td></tr></table>" \
	"75.00" "40.00"

check_td_size "rowspan-plus" \
	"${base}<table><tr><td rowspan=\" +2\"></td><td></td></tr><tr><td></td></tr></table>" \
	"75.00" "40.00"

# <col span> and <colgroup span> with leading whitespace and '+'.
colbase='<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}table{border-collapse:collapse;table-layout:fixed;width:160px}td{padding:0;height:20px}</style>'

check_col_widths "col-span-space" \
	"${colbase}<table><colgroup><col span=\" 2\" style=\"width:40px\"><col></colgroup><tr><td></td><td></td><td></td></tr></table>" \
	"40.00 40.00 80.00"

check_col_widths "colgroup-span-plus" \
	"${colbase}<table><colgroup span=\" +2\" style=\"width:40px\"></colgroup><colgroup></colgroup><tr><td></td><td></td><td></td></tr></table>" \
	"40.00 40.00 80.00"

# Regression cases that must remain unchanged.
check_td_size "colspan-plain-2" \
	"${base}<table><tr><td colspan=\"2\"></td><td></td></tr><tr><td></td><td></td><td></td></tr></table>" \
	"100.00" "20.00"

check_col_widths "col-span-plain-2" \
	"${colbase}<table><colgroup><col span=\"2\" style=\"width:40px\"><col></colgroup><tr><td></td><td></td><td></td></tr></table>" \
	"40.00 40.00 80.00"

check_td_size "colspan-abc" \
	"${base}<table><tr><td colspan=\"abc\"></td><td></td><td></td></tr></table>" \
	"50.00" "20.00"

check_td_size "colspan-empty" \
	"${base}<table><tr><td colspan=\"\"></td><td></td><td></td></tr></table>" \
	"50.00" "20.00"

check_td_size "colspan-neg" \
	"${base}<table><tr><td colspan=\"-1\"></td><td></td><td></td></tr></table>" \
	"50.00" "20.00"

check_td_size "colspan-neg-zero" \
	"${base}<table><tr><td colspan=\"-0\"></td><td></td><td></td></tr></table>" \
	"50.00" "20.00"

check_td_size "rowspan-zero" \
	"${base}<table><tr><td rowspan=\"0\"></td><td></td></tr><tr><td></td></tr></table>" \
	"75.00" "40.00"

check_td_size "colspan-double-plus" \
	"${base}<table><tr><td colspan=\"++2\"></td><td></td><td></td></tr></table>" \
	"50.00" "20.00"

check_td_size "colspan-vtab" \
	"${base}<table><tr><td colspan=\"&#11;2\"></td><td></td><td></td></tr></table>" \
	"50.00" "20.00"

check_td_size "colspan-large-plain" \
	"${base}<table><tr><td colspan=\"9999999\"></td></tr><tr><td></td><td></td><td></td></tr></table>" \
	"150.00" "20.00"

check_td_size "colspan-large-space" \
	"${base}<table><tr><td colspan=\" 9999999\"></td></tr><tr><td></td><td></td><td></td></tr></table>" \
	"150.00" "20.00"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
