#!/bin/sh
# Checks the widths of an automatic table that percentages make: columns whose
# percentages leave nothing to another column with content want all the room
# there is; the percentages after a hundred count for nothing; a maximum of the
# table does not go below its columns; and the percentage of a cell's padding
# counts for nothing in the widths of the columns, and is of the table's width.
# Last line: browser-table-percent-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-percent-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-table-percent-width-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
: > "$work/actual"

# Each case is a table in a block, in a float and in a box as narrow as it goes, 400 wide at the most; the table and its first two cells are measured.
cat > "$work/table.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>table</title>
<style>body{margin:0;font-size:0;line-height:20px}i{display:inline-block;width:30px;height:10px}td{padding:0}table{border-spacing:0}.T{width:400px;height:200px}.f{float:left}.n{width:min-content}</style>
<body><script>
const three = '<i></i> <i></i> <i></i>', one = '<i></i>';
const cases = [
	['', '<td style="width:100%">' + one + '<td>' + one],
	['', '<td style="width:100%"><td>' + one],
	['', '<td style="width:60%">' + one + '<td style="width:60%">' + one],
	['', '<td style="width:60%">' + one + '<td style="width:60%">' + one + '<td>' + one],
	['', '<td style="width:50%">' + one + '<td style="width:50%">' + one + '<td>'],
	['', '<td style="width:25%">' + one + '<td>' + one],
	['border-spacing:10px', '<td style="width:100%">' + one + '<td>' + one],
	['max-width:50px', '<td>' + three + '<td>' + one],
	['max-width:100px', '<td style="width:100%">' + one + '<td>' + one],
	['', '<td style="padding:0 10%">' + three + '<td>' + one],
	['width:200px', '<td style="padding:0 10%">' + three + '<td>' + one],
	['width:200px;border-spacing:10px', '<td style="padding:10% 0">' + three + '<td>' + one],
	['width:200px;table-layout:fixed', '<td style="padding:0 5%;width:50px">' + one + '<td>' + one],
	['width:200px;table-layout:fixed', '<td style="padding:0 10%;width:50%">' + one + '<td>' + one],
	['width:200px;table-layout:fixed', '<td style="padding:0 20%;width:60px;box-sizing:border-box">' + one + '<td>' + one]
];
cases.forEach((item, index) => {
	let s = '';
	for (const around of ['', 'f', 'n']) {
		const e = document.createElement('div');
		e.className = 'T';
		e.innerHTML = '<div class="' + around + '"><table style="' + item[0] + '"><tr>' + item[1] + '</table></div>';
		document.body.appendChild(e);
		s += ' |';
		for (const box of [e.querySelector('table'), e.querySelectorAll('td')[0], e.querySelectorAll('td')[1]]) {
			const r = box.getBoundingClientRect();
			s += ' ' + r.width.toFixed(1) + ',' + r.height.toFixed(1);
		}
	}
	console.log('TABLE ' + index + s);
});
</script>
PAGE

# The page, plain and with the kept layouts checked against new ones.
for verify in 0 1; do
	BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=1024 --height=768 "$work/table.html" 2>&1 |
	    grep -o 'TABLE .*' | sed "s/^/$verify /" >> "$work/actual"
done

# The sizes, the same both ways.
for verify in 0 1; do
	sed "s/^/$verify /" <<'CASES'
TABLE 0 | 400.0,20.0 370.0,20.0 30.0,20.0 | 400.0,20.0 370.0,20.0 30.0,20.0 | 60.0,20.0 30.0,20.0 30.0,20.0
TABLE 1 | 400.0,20.0 370.0,20.0 30.0,20.0 | 400.0,20.0 370.0,20.0 30.0,20.0 | 30.0,20.0 0.0,20.0 30.0,20.0
TABLE 2 | 75.0,20.0 45.0,20.0 30.0,20.0 | 75.0,20.0 45.0,20.0 30.0,20.0 | 60.0,20.0 30.0,20.0 30.0,20.0
TABLE 3 | 400.0,20.0 221.5,20.0 148.5,20.0 | 400.0,20.0 221.5,20.0 148.5,20.0 | 90.0,20.0 30.0,20.0 30.0,20.0
TABLE 4 | 60.0,20.0 30.0,20.0 30.0,20.0 | 60.0,20.0 30.0,20.0 30.0,20.0 | 60.0,20.0 30.0,20.0 30.0,20.0
TABLE 5 | 120.0,20.0 30.0,20.0 90.0,20.0 | 120.0,20.0 30.0,20.0 90.0,20.0 | 60.0,20.0 30.0,20.0 30.0,20.0
TABLE 6 | 400.0,40.0 340.0,20.0 30.0,20.0 | 400.0,40.0 340.0,20.0 30.0,20.0 | 90.0,40.0 30.0,20.0 30.0,20.0
TABLE 7 | 60.0,60.0 30.0,60.0 30.0,60.0 | 60.0,60.0 30.0,60.0 30.0,60.0 | 60.0,60.0 30.0,60.0 30.0,60.0
TABLE 8 | 100.0,20.0 70.0,20.0 30.0,20.0 | 100.0,20.0 70.0,20.0 30.0,20.0 | 60.0,20.0 30.0,20.0 30.0,20.0
TABLE 9 | 120.0,40.0 90.0,40.0 30.0,40.0 | 120.0,40.0 90.0,40.0 30.0,40.0 | 60.0,60.0 30.0,60.0 30.0,60.0
TABLE 10 | 200.0,20.0 150.0,20.0 50.0,20.0 | 200.0,20.0 150.0,20.0 50.0,20.0 | 200.0,20.0 150.0,20.0 50.0,20.0
TABLE 11 | 200.0,80.0 127.5,60.0 42.5,60.0 | 200.0,80.0 127.5,60.0 42.5,60.0 | 200.0,80.0 127.5,60.0 42.5,60.0
TABLE 12 | 200.0,20.0 50.0,20.0 150.0,20.0 | 200.0,20.0 50.0,20.0 150.0,20.0 | 200.0,20.0 50.0,20.0 150.0,20.0
TABLE 13 | 200.0,20.0 100.0,20.0 100.0,20.0 | 200.0,20.0 100.0,20.0 100.0,20.0 | 200.0,20.0 100.0,20.0 100.0,20.0
TABLE 14 | 200.0,20.0 60.0,20.0 140.0,20.0 | 200.0,20.0 60.0,20.0 140.0,20.0 | 200.0,20.0 60.0,20.0 140.0,20.0
CASES
done > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
