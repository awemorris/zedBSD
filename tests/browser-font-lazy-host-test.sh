#!/bin/sh
# Checks the web fonts of the browser (page/fonts.c, text/font.c) on the Linux
# host: a composite face made of faces that differ in their unicode-range, a
# face fetched only when a character in its range is drawn, the number of web
# faces the text system opens, and the next source of a face when one cannot
# be fetched, read or opened.  Each check renders a page with the browser and
# compares the picture, byte for byte, with the page of the font the same
# characters would be drawn from.
# Last line: browser-font-lazy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-lazy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-lazy}
python=/usr/bin/python3
[ -x "$browser" ] || { echo "browser-font-lazy-host-test: FAIL (build)"; exit 1; }
rm -rf "$work"
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
fonts=$root/userland/desktop/fonts
failures=0
server=

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# The fonts: subsets of the bundled ones, so that a character's font shows in the picture.
"$python" -I - "$fonts" "$work" <<'PY' || { echo "browser-font-lazy-host-test: FAIL (fonts)"; exit 1; }
import os, shutil, sys
from fontTools import subset
from fontTools.ttLib import TTFont

fonts, work = sys.argv[1], sys.argv[2]
vl = os.path.join(fonts, "vl-gothic", "VL-Gothic-Regular.ttf")
jb = os.path.join(fonts, "jetbrains-mono", "JetBrainsMono-Regular.ttf")

def make(source, name, codes):
	options = subset.Options()
	options.layout_features = []
	options.notdef_outline = True
	options.name_IDs = ["*"]
	font = TTFont(source)
	subsetter = subset.Subsetter(options)
	subsetter.populate(unicodes=list(codes))
	subsetter.subset(font)
	font.save(os.path.join(work, name))

shutil.copy(vl, os.path.join(work, "vl.ttf"))
make(vl, "lat.ttf", range(0x20, 0x7F))
make(vl, "kana.ttf", range(0x3040, 0x3100))
make(jb, "jb.ttf", range(0x20, 0x7F))
cmap = TTFont(vl).getBestCmap()
han = sorted(c for c in cmap if 0x4E00 <= c <= 0x9FFF)[:300]
make(vl, "s.ttf", han)
with open(os.path.join(work, "han.txt"), "w") as out:
	out.write(",".join(str(c) for c in han))
with open(os.path.join(work, "cff.otf"), "wb") as out:
	out.write(b"OTTO" + bytes(16))
with open(os.path.join(work, "bad.ttf"), "wb") as out:
	out.write(bytes([0, 1, 0, 0]) + bytes(range(60)))
PY

# Writes a page: the @font-face rules, the font-family and the text.
page() {
	name=$1
	rules=$2
	family=$3
	text=$4
	printf '%s' "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>$rules</style></head><body style=\"margin:0;background:#fff\"><span style=\"font-family:$family;font-size:40px\">$text</span></body></html>" > "$work/$name.html"
}

# Renders a page into its picture (a file of the page's directory, or an address when the page is served).
render() {
	name=$1
	shift
	(cd "$work" && timeout 60 "$browser" --render --output="$name.ppm" --width=480 --height=64 "$@" "$name.html" >/dev/null 2>&1)
}

# Tells whether two pictures are the same, byte for byte.
same() {
	label=$1
	left=$2
	right=$3
	if [ -s "$work/$left.ppm" ] && cmp -s "$work/$left.ppm" "$work/$right.ppm"; then
		echo "ok: $label"
	else
		echo "FAIL: $label"
		failures=$((failures + 1))
	fi
}

# Tells whether two pictures differ (the check that a reference is not the page's own fallback).
differs() {
	label=$1
	left=$2
	right=$3
	if [ -s "$work/$left.ppm" ] && [ -s "$work/$right.ppm" ] && ! cmp -s "$work/$left.ppm" "$work/$right.ppm"; then
		echo "ok: $label"
	else
		echo "FAIL: $label"
		failures=$((failures + 1))
	fi
}

face() {
	printf '@font-face{font-family:T;src:url(%s) format("truetype");%s}' "$1" "${2:-}"
}

# The references: the whole font, one font by itself, and the page's own fonts.
page ref-vl "$(face vl.ttf)" T 'Keiland あいう'
page ref-vl-kei "$(face vl.ttf)" T 'Kei あいう'
page ref-lat "$(face lat.ttf)" T 'Keiland'
page ref-lat-kei "$(face lat.ttf)" T 'Kei あいう'
page ref-jb "$(face jb.ttf)" T 'Keiland'
page ref-none '' T 'Keiland'
for name in ref-vl ref-vl-kei ref-lat ref-lat-kei ref-jb ref-none; do
	render $name
done
differs "the reference of the whole font is not the page's fonts" ref-vl ref-none
differs "the reference of one font is not the page's fonts" ref-lat ref-none

# r1: a composite of two faces draws each character from its own.
page r1 "$(face lat.ttf 'unicode-range:U+0-7F')$(face kana.ttf 'unicode-range:U+3040-30FF')" T 'Keiland あいう'
render r1
same "r1: faces that differ in their range are one font" r1 ref-vl

# r2: a character outside the range is not drawn from the face even when its cmap has it.
page r2 "$(face vl.ttf 'unicode-range:U+0-7F')" T 'Kei あいう'
render r2
same "r2: the range cuts the face's cmap" r2 ref-lat-kei

# r3: the face declared last is looked at first.
page r3 "$(face lat.ttf 'unicode-range:U+0-7F')$(face jb.ttf 'unicode-range:U+0-7F')" T 'Keiland'
render r3
same "r3: the later rule wins" r3 ref-jb

# r4 and r5 and r6: the next source of a face.
page r4 "@font-face{font-family:T;src:url(missing.ttf),url(lat.ttf)}" T 'Keiland'
render r4
same "r4: a missing file goes on to the next source" r4 ref-lat
page r5 "@font-face{font-family:T;src:url(cff.otf) format(\"opentype\"),url(lat.ttf) format(\"truetype\")}" T 'Keiland'
render r5
same "r5: a format that is not read goes on to the next source" r5 ref-lat
page r6 "@font-face{font-family:T;src:url(bad.ttf),url(lat.ttf)}" T 'Keiland'
render r6
same "r6: a file that does not open goes on to the next source" r6 ref-lat

# r7: a range that does not read leaves the whole rule's range as it was.
page r7 "$(face vl.ttf 'unicode-range:U+7F-0')" T 'Kei あいう'
render r7
same "r7: an invalid range is ignored" r7 ref-vl-kei

# r8: a family whose faces all failed is skipped, and the next family of the list is used.
page r8 "@font-face{font-family:M;src:url(missing.ttf)}$(face lat.ttf)" 'M,T' 'Keiland'
render r8
same "r8: a failed family is skipped" r8 ref-lat

# r1t and r2t: the drawing thread draws what the page resolved.
(cd "$work" && timeout 60 "$browser" --render --threads --output=r1t.ppm --width=480 --height=64 r1.html >/dev/null 2>&1)
(cd "$work" && timeout 60 "$browser" --render --threads --output=r2t.ppm --width=480 --height=64 r2.html >/dev/null 2>&1)
same "r1t: the drawing thread draws the composite" r1t r1
same "r2t: the drawing thread draws the range" r2t r2

# A face is fetched only when a character in its range is drawn (over http, without blocking).
port=$((18000 + $$ % 1000))
{
	i=0
	css=
	while [ $i -lt 500 ]; do
		css="$css@font-face{font-family:T;src:url(u$(printf %03d $i).ttf);unicode-range:U+$(printf %X $((0xE000 + i)));}"
		i=$((i + 1))
	done
	css="$css$(face lat.ttf 'unicode-range:U+0-7F')$(face kana.ttf 'unicode-range:U+3040-30FF')"
	page lazy "$css" T 'Keiland あ'
}
page ref-lazy "$(face vl.ttf)" T 'Keiland あ'
render ref-lazy
"$python" -I -m http.server "$port" --bind 127.0.0.1 --directory "$work" > "$work/http.log" 2>&1 &
server=$!
tries=0
until "$python" -I -c "import socket,sys; socket.create_connection(('127.0.0.1', $port), 1).close()" 2>/dev/null; do
	tries=$((tries + 1))
	[ $tries -ge 50 ] && break
	sleep 0.1
done
(cd "$work" && timeout 60 "$browser" --render --async --output=lazy.ppm --width=480 --height=64 "http://127.0.0.1:$port/lazy.html" >/dev/null 2>&1)
sleep 0.5
lat=$(grep -c 'GET /lat.ttf' "$work/http.log")
kana=$(grep -c 'GET /kana.ttf' "$work/http.log")
other=$(grep -c 'GET /u[0-9]' "$work/http.log")
if [ "$lat" = 1 ] && [ "$kana" = 1 ] && [ "$other" = 0 ]; then
	echo "ok: the faces whose range is not used are not fetched (lat $lat, kana $kana, others $other)"
else
	echo "FAIL: the faces whose range is not used are not fetched (lat $lat, kana $kana, others $other)"
	failures=$((failures + 1))
fi
same "lazy: the page is drawn from the faces fetched" lazy ref-lazy
kill "$server" 2>/dev/null
wait "$server" 2>/dev/null
server=

# The slots: the faces the text system opens are at most 256, and the others' characters are drawn from the fallback.
"$python" -I - "$work" <<'PY' || { echo "browser-font-lazy-host-test: FAIL (slots page)"; exit 1; }
import os, sys
work = sys.argv[1]
han = [int(c) for c in open(os.path.join(work, "han.txt")).read().split(",")]
# Each face is a different file, so that each one takes a slot of its own.
rules = ""
for i, c in enumerate(han):
	name = "k%03d.ttf" % i
	try:
		os.link(os.path.join(work, "s.ttf"), os.path.join(work, name))
	except FileExistsError:
		pass
	rules += "@font-face{font-family:T;src:url(%s);unicode-range:U+%X}" % (name, c)
text = "".join(chr(c) for c in han)
with open(os.path.join(work, "slots.html"), "w", encoding="utf-8") as out:
	out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>%s</style></head><body style="margin:0;background:#fff"><span style="font-family:T;font-size:40px">%s</span></body></html>' % (rules, text))
PY
(cd "$work" && timeout 120 "$browser" --render --output=slots.ppm --width=800 --height=800 slots.html >/dev/null 2>&1)
render_status=$?
(cd "$work" && timeout 120 "$browser" --dump=paint --width=800 --height=800 slots.html > slots.dump 2>/dev/null)
dump_status=$?
"$python" -I - "$work" "$root" <<'PY'
import os, re, sys
work, root = sys.argv[1], sys.argv[2]
han = [int(c) for c in open(os.path.join(work, "han.txt")).read().split(",")]
# The web faces are numbered after the default faces and the scripts' fonts (TEXT_FACE_WEB).
def defined(path, name):
	with open(os.path.join(root, path), encoding="utf-8") as source:
		return int(re.search(r"^#define\s+%s\s+(\d+)\s*$" % name, source.read(), re.M).group(1))
first = (defined("userland/desktop/libbrowser/text/text.h", "TEXT_FACE_SCRIPT")
	+ defined("include/libc/truetype/truetype.h", "TRUETYPE_SCRIPTS"))
faces = set()
biggest = 0
shown = ""
for line in open(os.path.join(work, "slots.dump"), encoding="utf-8", errors="replace"):
	if "text" not in line:
		continue
	q = re.search(r'"(.*)"\s*$', line)
	if q:
		shown += q.group(1)
	m = re.search(r"face[= ](\d+)", line)
	if m:
		n = int(m.group(1))
		biggest = max(biggest, n)
		if n >= first:
			faces.add(n)
# The text the dump shows, run after run, is all of the 300 characters.
every = "".join(chr(c) for c in han)
print("slots: %d web faces, largest %d, %d of %d characters shown" % (len(faces), biggest, len(shown), len(every)))
sys.exit(0 if len(faces) == 256 and biggest <= first + 255 and shown == every else 1)
PY
slot_status=$?
if [ $render_status -eq 0 ] && [ $dump_status -eq 0 ] && [ $slot_status -eq 0 ]; then
	echo "ok: the faces open are at most 256"
else
	echo "FAIL: the faces open are at most 256 (render $render_status, dump $dump_status, count $slot_status)"
	failures=$((failures + 1))
fi

if [ $failures -ne 0 ]; then
	echo "browser-font-lazy-host-test: FAIL ($failures)"
	exit 1
fi
echo "browser-font-lazy-host-test: PASS"
