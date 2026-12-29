#!/bin/sh
# Checks that a min-content width kept for a box is the one measured under the
# same sizes: boxes whose minimum or maximum width is a keyword, which are
# measured again with those sizes set aside while they are measured, holding a
# picture with margins in percentages.  Also with the kept layouts checked
# against new ones.  And that a box with a ratio inside a column being measured
# keeps the width of its content as its least.
# Last line: browser-min-content-kept-key-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-min-content-kept-key-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-min-content-kept-key-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-min-content-kept-key.XXXXXX") || exit 1
fi
: > "$work/actual"

# Writes one case: a flex container of one kind, holding a flex container that
# holds a box with the sizes given, which holds the picture.
row() {
	outer=$1
	style=$2
	tag=$3
	printf '<div style="display:%s"><div style="display:flex"><%s class=b style="%s">%s</%s></div></div><br>\n' "$outer" "$tag" "$style" "$picture" "$tag"
}
picture="<img src=\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='80' height='40'%3E%3C/svg%3E\" style=\"margin:0 5%\">"
{
	echo '<!DOCTYPE html><meta charset=utf-8><title>kept-key</title><style>body{margin:0;font:10px/10px monospace}button,.b{padding:0;border:0;margin:0}</style>'
	row inline-flex 'min-width:fit-content' button
	row inline-flex 'min-width:fit-content' div
	row flex 'min-width:fit-content' div
	row inline-flex 'min-width:fit-content;height:50%' div
	row inline-flex 'min-width:min-content' button
	row inline-flex 'min-width:min-content' div
	row inline-flex 'max-width:fit-content' button
	row inline-flex 'max-width:fit-content' div
	row flex 'max-width:fit-content;min-width:min-content' div
	echo "<script>const o=[];document.querySelectorAll('.b,img').forEach(e=>{const r=e.getBoundingClientRect();o.push(e.tagName+' '+r.x.toFixed(2)+' '+r.width.toFixed(2))});console.log('KEY '+o.join(' | '))</script>"
} > "$work/key.html"

# The page, plain and with the kept layouts checked against new ones.
for verify in 0 1; do
	BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=1024 --height=768 "$work/key.html" 2>&1 |
	    grep -o 'KEY .*' | sed "s/^/$verify /" >> "$work/actual"
done

# Every box is as wide as its picture, which stands four to the right.
line='KEY'
for tag in BUTTON DIV DIV DIV BUTTON DIV BUTTON DIV DIV; do
	line="$line $tag 0.00 80.00 | IMG 4.00 80.00 |"
done
line=${line% |}
printf '0 %s\n1 %s\n' "$line" "$line" > "$work/expected"

# A box with a ratio, 80 wide by it, holds 20 characters of 6 and is as wide as
# them.  Its width is read from what the box holds while the column around it is
# measured, so the column has to lay it out then, not only ask its size.  Only
# the plain run is read: with the kept layouts checked, the box holds other
# content when it is measured.
cat > "$work/floor.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>measured-ratio</title><body style="margin:0;font:10px/10px monospace"><div style="display:inline-flex;flex-direction:column"><div class=o style="min-height:30px;display:flex;flex-direction:column"><div style="aspect-ratio:2/1;height:40px"><div style="display:grid"><div style="width:max-content">twenty characters ok</div></div></div></div></div><script>const o=[];for (const e of [document.body.firstChild,document.querySelector('.o')]) { const r=e.getBoundingClientRect(); o.push(r.width.toFixed(0)+','+r.height.toFixed(0)); } console.log('FLOOR '+o.join(' '))</script>
PAGE
BROWSER_LAYOUT_MEMO_VERIFY=0 timeout 60 "$browser" --run --settle-ms=300 --width=1024 --height=768 "$work/floor.html" 2>&1 |
    grep -o 'FLOOR .*' >> "$work/actual"
echo 'FLOOR 120,40 120,40' >> "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-min-content-kept-key-host-test: PASS"
	exit 0
fi
echo "browser-min-content-kept-key-host-test: FAIL"
exit 1
