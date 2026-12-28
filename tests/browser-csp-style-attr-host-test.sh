#!/bin/sh
# Verifies that Content-Security-Policy style-src and style-src-attr govern
# style attributes: each way an attribute comes to be (parsers, setAttribute
# and Attr writes, inert and XML documents, frames), the declarations kept
# from before a refusal, the violations told, the pictures drawn, and the
# documents the browser makes itself.
# The expected results of the paths page are what Chromium 156 printed for it,
# with these differences: a copy of a refused element reads its attribute even
# when the source's style was read before the copy (and the source stays
# refused after it); there is no attributeStyleMap; an element of another
# namespace, which this engine styles, is asked of the policy too.
# Last line: browser-csp-style-attr-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-csp-style-attr-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
data="$root/tests/browser-csp-style-attr"
name=browser-csp-style-attr-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-csp-style-attr.XXXXXX") || exit 1
fi

port_file="$work/port"
: > "$port_file"
/usr/bin/python3 -I "$data/serve.py" "$port_file" &
server=$!
trap 'kill "$server" 2>/dev/null || true; wait "$server" 2>/dev/null || true' EXIT INT TERM

i=0
while [ ! -s "$port_file" ] && [ "$i" -lt 100 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -s "$port_file" ] || { echo "$name: FAIL (server)"; exit 1; }
url="http://127.0.0.1:$(cat "$port_file")"
failures=0

fail() {
	echo "$name: $1"
	failures=$((failures + 1))
}

# run PAGE: runs the page's scripts and keeps the console in $work/PAGE.out, the page's lines in $work/PAGE.txt.
run() {
	timeout 90 "$browser" --run --async --settle-ms=3000 "$url/$1" > "$work/$1.out" 2>&1 || fail "$1 did not run"
	sed -n 's/^OUT //p' "$work/$1.out" > "$work/$1.txt"
}

# expect PAGE TEXT: the page's lines are exactly TEXT.
expect() {
	printf '%s\n' "$2" > "$work/$1.expected"
	cmp -s "$work/$1.expected" "$work/$1.txt" || {
		fail "$1 differs"
		diff "$work/$1.expected" "$work/$1.txt"
	}
}

# Every way the attribute comes to be, enforced and report-only.  The order violations arrive in between frames is not compared.
for page in none ro; do
	run "$page"
	{
		sed '/^--viol$/,$d' "$work/$page.txt" | LC_ALL=C sort
		echo --viol
		sed '1,/^--viol$/d' "$work/$page.txt" | LC_ALL=C sort
	} > "$work/$page.sorted"
	{
		sed '/^--viol$/,$d' "$data/expect-$page.txt" | LC_ALL=C sort
		echo --viol
		sed '1,/^--viol$/d' "$data/expect-$page.txt" | LC_ALL=C sort
	} > "$work/$page.wanted"
	cmp -s "$work/$page.wanted" "$work/$page.sorted" || {
		fail "$page differs"
		diff "$work/$page.wanted" "$work/$page.sorted" | head -40
	}
done

# Under 'unsafe-inline' nothing is refused and nothing is told.
run inline
[ "$(sed '1,/^--viol$/d' "$work/inline.txt" | grep -c .)" -eq 0 ] || fail "inline told a violation"
grep -q '^1 parser html: len=1 ' "$work/inline.txt" || fail "inline lost a parsed style"

# The policies of the ticket, each given by a meta element.
refused='parser=0 setAttribute=0 style.color=1 cssText=1 setProperty=1 innerHTML=0 clone=1 attr=color:rgb(255, 0, 0) viol=style-src-attr/inline,style-src-attr/inline,style-src-attr/inline'
admitted='parser=1 setAttribute=1 style.color=1 cssText=1 setProperty=1 innerHTML=1 clone=1 attr=color:rgb(255, 0, 0) viol='
for page in p1 p2 p4 p5 p6 p9; do
	run "$page"
	expect "$page" "$refused"
done
for page in p3 p7 p8; do
	run "$page"
	expect "$page" "$admitted"
done

# The console says what was refused and by which directive.
grep -q "^Applying inline style violates the following Content Security Policy directive 'style-src-attr 'none''" "$work/p4.out" || fail "p4 console line"

run late
expect late 'rgb(1, 0, 1)
clone rgb(1, 0, 1)
refused after accepted color: rgb(1, 0, 1); rgb(1, 0, 1)
color: rgb(1, 0, 1);
viol 2'

run hash
expect hash 'hashed color: red;
then refused color: red; attr color:blue
empty color: red; viol soon
hashed again color: red;
viol color:blue; n=2'

run xhtml
expect xhtml '0 rgb(0, 0, 0) color:rgb(1, 0, 1) fragment 0 viol color:rgb(1, 0, 1);color:rgb(3, 0, 1)'

run xmlmeta
expect xmlmeta 'meta title=1 p=0 viol color:rgb(2, 0, 1)'

run framed-text
expect framed-text 'text pre: declared=true ws=pre-wrap
script on text pre: color: red;'

# violations PAGE: how many styles the console of a run page says were refused.
violations() {
	grep -c 'Applying inline style violates' "$work/$1.out"
}

# A picture in a frame keeps the style of the browser's markup, and only the script's three styles are refused.
run framed-png
expect framed-png 'picture body: declared=true margin=0px img=1
script on picture: body kept=true new=0 inserted=0'
[ "$(violations framed-png)" -eq 3 ] || fail "framed-png told $(violations framed-png) violations, not 3"

# The CSSOM writing a refused attribute's own text changes the style.
run same
expect same 'color again rgb(0, 0, 0) -> rgb(255, 0, 0)
display again true -> false
parsed display again true -> false
cssText again rgb(0, 0, 0) -> rgb(255, 0, 0)
emptied again rgb(255, 0, 0) -> rgb(0, 0, 0)'

# Template contents and shadow trees of a parsed document are asked, however deep.
run templates
expect templates 'template rgb(0, 0, 0) len=0
nested template len=0
deep shadow levels=600 len=0'
[ "$(violations templates)" -eq 3 ] || fail "templates told $(violations templates) violations, not 3"

# pixel PPM X Y: the pixel as "R G B".
pixel() {
	/usr/bin/python3 -I -c '
import sys
data = open(sys.argv[1], "rb").read()
magic, size, depth, body = data.split(b"\n", 3)
width = int(size.split()[0])
at = (int(sys.argv[3]) * width + int(sys.argv[2])) * 3
print("%d %d %d" % tuple(body[at:at + 3]))' "$1" "$2" "$3"
}

# render PAGE: draws the page into $work/PAGE.ppm.
render() {
	timeout 90 "$browser" --render --width=300 --height=200 --output="$work/$1.ppm" "$url/$1" > "$work/$1.out" 2>&1 || fail "$1 did not render"
}

# The SVG starts at the body's margin (8, 8): gradient, fill, filtered white, and the nested viewport's overflow.
render svg-inline
render svg-none
for spot in "svg-inline 18 18 0_255_0" "svg-inline 48 18 0_0_255" "svg-inline 78 18 128_128_128" "svg-inline 113 23 0_0_0" \
	"svg-none 18 18 255_0_0" "svg-none 48 18 255_0_0" "svg-none 78 18 188_188_188" "svg-none 113 23 255_255_255"; do
	set -- $spot
	got=$(pixel "$work/$1.ppm" "$2" "$3" | tr ' ' '_')
	[ "$got" = "$4" ] || fail "$1 pixel $2,$3 is $got, not $4"
done

# A refused fill the CSSOM writes again, after the picture was drawn, is drawn.
timeout 90 "$browser" --render --async --settle-ms=3000 --width=300 --height=200 --output="$work/svg-same.ppm" "$url/svg-same" > "$work/svg-same.out" 2>&1 || fail "svg-same did not render"
[ "$(pixel "$work/svg-same.ppm" 50 50)" = "255 0 0" ] || fail "svg-same pixel is $(pixel "$work/svg-same.ppm" 50 50)"

# An XML document without a script asks its styles too.
render xmlplain-none
render xmlplain-inline
[ "$(pixel "$work/xmlplain-inline.ppm" 280 150)" = "255 0 0" ] || fail "xmlplain-inline lost the background"
[ "$(pixel "$work/xmlplain-none.ppm" 280 150)" != "255 0 0" ] || fail "xmlplain-none kept the background"

# The documents the browser makes: a text's pre wraps, a picture's markup stands, and an SVG document's own style is refused.
timeout 90 "$browser" --dump=layout "$url/txt" > "$work/txt.out" 2>&1 || fail "txt did not dump"
[ "$(grep -c '^ *line ' "$work/txt.out")" -gt 1 ] || fail "txt pre did not wrap"
timeout 90 "$browser" --dump=paint "$url/png" > "$work/png.out" 2>&1 || fail "png did not dump"
grep -q '^canvas .* #ff0e0e0e$' "$work/png.out" || fail "png lost the browser's own styles"
grep -q 'violates' "$work/png.out" && fail "png told a violation"
render img
grep -q '^console: Applying inline style violates' "$work/img.out" || fail "img told no violation"
[ "$(pixel "$work/img.ppm" 20 20)" = "0 0 0" ] || fail "img kept the refused fill"

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($failures)"
exit 1
