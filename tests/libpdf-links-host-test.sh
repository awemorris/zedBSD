#!/bin/sh
# Builds tests/libpdf-links-host-test.c against libpdf.so on the Linux host and
# checks the links libpdf reads from documents made here: the kinds of link and
# of destination, the places on turned and cropped pages, the name tables, and
# broken and hostile annotations.
# Last line: libpdf-links-host-test: PASS or FAIL.
#   sh tests/libpdf-links-host-test.sh [WORK_DIR]
# LIBPDF_BUILD is a Linux browser build directory (default build/browser-linux),
# built beforehand.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=libpdf-links-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/libpdf-links"
fi
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"

${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	-I"$build_root/include" \
	tests/libpdf-links-host-test.c \
	-L"$build_root/lib" -lpdf -lm \
	-Wl,-rpath,"$build_root/lib" -Wl,-rpath-link,"$build_root/lib" \
	-o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 -I - "$out" <<'PY' || { echo "$name: FAIL (documents)"; exit 1; }
import sys


def write(path, objects):
    out = bytearray(b"%PDF-1.7\n")
    offsets = {}
    last = max(objects)
    for number in sorted(objects):
        offsets[number] = len(out)
        out += b"%d 0 obj\n" % number + objects[number] + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (last + 1)
    for number in range(1, last + 1):
        if number in offsets:
            out += b"%010d 00000 n \n" % offsets[number]
        else:
            out += b"0000000000 00000 f \n"
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (last + 1, xref)
    with open(path, "wb") as file:
        file.write(out)


def link(rect, rest):
    return b"<< /Type /Annot /Subtype /Link /Rect [%s] %s >>" % (rect, rest)


def uri(text):
    return b"/A << /S /URI /URI (%s) >>" % text


def page(extra, annots):
    return b"<< /Type /Page /Parent 2 0 R /Resources << >> %s /Annots [ %s ] >>" % (extra, b" ".join(annots))


plain = b"/MediaBox [0 0 612 792]"

# Pages are objects 3 (first), 4, 5 (turned), 6 (cropped).
annots = [
    link(b"100 700 200 720", uri(b"https://example.com/a")),
    link(b"100 650 200 670", b"/A << /S /GoTo /D [4 0 R /XYZ 72 700 0] >>"),
    link(b"100 600 200 620", b"/Dest [4 0 R /XYZ 0 null 0]"),
    link(b"100 580 200 590", b"/Dest [4 0 R /FitH 600]"),
    link(b"100 560 200 570", b"/Dest [4 0 R /FitBH 700]"),
    link(b"100 540 200 550", b"/Dest [4 0 R /FitR 0 0 10 500]"),
    link(b"100 520 200 530", b"/Dest [4 0 R /Fit]"),
    link(b"100 500 200 510", b"/Dest /table"),
    link(b"100 480 200 490", b"/Dest (leaf)"),
    link(b"100 460 200 470", b"/A << /S /GoTo /D (leaf) >>"),
    link(b"100 440 200 450", b"/Dest (held)"),
    link(b"100 420 200 430", b"/Dest (missing)"),
    link(b"100 400 200 410", b"/Dest (hidden)"),
    link(b"100 380 200 390", b"/Dest /ring1"),
    link(b"100 360 200 370", b"/Dest [2 /Fit]"),
    link(b"100 340 200 350", b"/Dest [9 /Fit]"),
    link(b"100 320 200 330", b"/Dest [5 0 R /XYZ 0 100 0]"),
    link(b"100 300 200 310", b"/Dest [6 0 R /XYZ 0 700 0]"),
    link(b"100 280 200 290", b"/A << /S /Launch /F (x) >>"),
    link(b"100 260 200 270", b"/A << /S /JavaScript /JS (app.alert(1)) >>"),
    link(b"100 240 200 250", b"/A << /S /GoToR /F (b.pdf) /D [0 /Fit] >>"),
    link(b"100 220 200 230", b"/A << /S /Named /N /NextPage >>"),
    link(b"100 200 200 210", b"/A << /S /SubmitForm >> /Dest [4 0 R /Fit]"),
    link(b"100 180 200 190", uri(b"http://x/hidden") + b" /F 2"),
    link(b"100 160 200 170", uri(b"http://x/noview") + b" /F 32"),
    link(b"100 140 200 150", uri(b"http://x/printed") + b" /F 4"),
    link(b"200 120 100 130", uri(b"http://x/reversed")),
    link(b"-50 780 50 850", uri(b"http://x/clipped")),
    link(b"0 0 100000000000000000000000000000000000000000000000000000000000 10", uri(b"http://x/huge")),
    link(b"(10) 0 10 10", uri(b"http://x/string")),
    link(b"0 0 10", uri(b"http://x/three")),
    link(b"700 800 800 900", uri(b"http://x/offpage")),
    link(b"0 100 10 110", uri(b"  http://x/ a\xe3b \n ")),
    link(b"0 90 10 95", uri(b"http://x/con\\ntrol")),
    link(b"0 80 10 85", uri(b"   ")),
    link(b"0 60 300 80", uri(b"http://x/quads") +
         b" /QuadPoints [0 80 100 80 0 70 100 70  100 70 300 70 100 60 300 60]"),
    link(b"0 40 300 50", uri(b"http://x/outside") +
         b" /QuadPoints [0 600 10 600 0 590 10 590]"),
    b"3 0 R",
    b"42",
]

objects = {
    1: b"<< /Type /Catalog /Pages 2 0 R /Dests 20 0 R /Names << /Dests 21 0 R >> >>",
    2: b"<< /Type /Pages /Count 4 /Kids [ 3 0 R 4 0 R 5 0 R 6 0 R ] >>",
    3: page(plain, annots),
    4: page(plain, []),
    5: page(plain + b" /Rotate 90", [link(b"100 200 150 300", uri(b"http://x/turned"))]),
    6: page(plain + b" /CropBox [10 10 602 782]",
            [link(b"110 672 210 772", uri(b"http://x/cropped")),
             link(b"110 572 210 672", b"/Dest [6 0 R /XYZ 0 700 0]")]),
    20: b"<< /table [4 0 R /XYZ 0 792 0] /ring1 /ring2 /ring2 /ring3 /ring3 /ring1 >>",
    # A two-level tree; the first leaf also has a name its limits leave out.
    21: b"<< /Kids [ 22 0 R 23 0 R 24 0 R ] >>",
    22: b"<< /Limits [ (aaa) (fff) ] /Names [ (hidden) [4 0 R /Fit] ] >>",
    23: b"<< /Limits [ (g) (z) ] /Names [ (held) << /D [4 0 R /XYZ 0 700 0] >> (leaf) [4 0 R /XYZ 0 392 0] ] >>",
    # A loop of nodes, which a search for a missing name goes round until it is too deep.
    24: b"<< /Kids [ 25 0 R ] >>",
    25: b"<< /Kids [ 26 0 R ] >>",
    26: b"<< /Kids [ 24 0 R ] >>",
}
write(sys.argv[1] + "/links.pdf", objects)

# Many links on one page, and one page with none.
many = [link(b"0 0 10 10", uri(b"http://x/%d" % index)) for index in range(3000)]
write(sys.argv[1] + "/many.pdf", {
    1: b"<< /Type /Catalog /Pages 2 0 R >>",
    2: b"<< /Type /Pages /Count 2 /Kids [ 3 0 R 4 0 R ] >>",
    3: page(plain, many),
    4: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] >>",
})
PY

cat > "$out/links.expect" <<'EXPECT'
page 0 links 22
uri 100.0 72.0 200.0 92.0 https://example.com/a
to 100.0 122.0 200.0 142.0 page 1 top 92.0
to 100.0 172.0 200.0 192.0 page 1 top -1.0
to 100.0 202.0 200.0 212.0 page 1 top 192.0
to 100.0 222.0 200.0 232.0 page 1 top 92.0
to 100.0 242.0 200.0 252.0 page 1 top 292.0
to 100.0 262.0 200.0 272.0 page 1 top -1.0
to 100.0 282.0 200.0 292.0 page 1 top 0.0
to 100.0 302.0 200.0 312.0 page 1 top 400.0
to 100.0 322.0 200.0 332.0 page 1 top 400.0
to 100.0 342.0 200.0 352.0 page 1 top 92.0
to 100.0 422.0 200.0 432.0 page 2 top -1.0
to 100.0 462.0 200.0 472.0 page 2 top -1.0
to 100.0 482.0 200.0 492.0 page 3 top 82.0
uri 100.0 642.0 200.0 652.0 http://x/printed
uri 100.0 662.0 200.0 672.0 http://x/reversed
uri 0.0 0.0 50.0 12.0 http://x/clipped
uri 0.0 782.0 612.0 792.0 http://x/huge
uri 0.0 682.0 10.0 692.0 http://x/%20a%E3b
uri 0.0 712.0 100.0 722.0 http://x/quads
uri 100.0 722.0 300.0 732.0 http://x/quads
uri 0.0 742.0 300.0 752.0 http://x/outside
page 1 links 0
page 2 links 1
uri 200.0 100.0 300.0 150.0 http://x/turned
page 3 links 2
uri 100.0 10.0 200.0 110.0 http://x/cropped
to 100.0 110.0 200.0 210.0 page 3 top 82.0
past EINVAL null
EXPECT

cat > "$out/many.expect" <<'EXPECT'
page 0 links 2048
page 1 links 0
past EINVAL null
EXPECT

status=0
for case in links many; do
	arguments=""
	if [ "$case" = many ]; then
		arguments="count"
	fi
	if timeout 60 "$out/test" "$out/$case.pdf" $arguments > "$out/$case.got" 2>&1 && diff -u "$out/$case.expect" "$out/$case.got"; then
		:
	else
		echo "$name: $case differs"
		status=1
	fi
done
if [ "$status" = 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
