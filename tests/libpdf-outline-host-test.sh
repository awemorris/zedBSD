#!/bin/sh
# Builds tests/libpdf-outline-host-test.c against libpdf.so on the Linux host
# and checks the outline libpdf reads from documents made here: the order and
# depth of the rows, the titles in each encoding, the destinations, closed
# rows, and loops, deep and long trees.
# Last line: libpdf-outline-host-test: PASS or FAIL.
#   sh tests/libpdf-outline-host-test.sh [WORK_DIR]
# LIBPDF_BUILD is a Linux browser build directory (default build/browser-linux),
# built beforehand.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=libpdf-outline-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/libpdf-outline"
fi
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"

${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	-I"$build_root/include" \
	tests/libpdf-outline-host-test.c \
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


def document(catalog, items):
    """Three letter pages (the last turned) and the outline's objects from number 10."""
    objects = {
        1: b"<< /Type /Catalog /Pages 2 0 R %s >>" % catalog,
        2: b"<< /Type /Pages /Count 3 /Kids [ 3 0 R 4 0 R 5 0 R ] >>",
        3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] >>",
        4: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] >>",
        5: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Rotate 90 >>",
    }
    objects.update(items)
    return objects


def item(title, rest):
    head = b"" if title is None else b"/Title %s " % title
    return b"<< %s%s >>" % (head, rest)


out = sys.argv[1]
named = b"/Dests << /named [4 0 R /XYZ 0 100 0] >>"

# Three chapters of two sections, the outline asked to be shown.
write(out + "/tree.pdf", document(b"/Outlines 10 0 R /PageMode /UseOutlines " + named, {
    10: b"<< /Type /Outlines /First 11 0 R /Last 13 0 R /Count 9 >>",
    11: item(b"(Chapter 1)", b"/Dest [3 0 R /XYZ 0 792 0] /A << /S /URI /URI (http://x/) >> /First 14 0 R /Next 12 0 R"),
    12: item(b"<FEFF7B2C00327AE0>", b"/Dest /named /Count -2 /First 16 0 R /Next 13 0 R"),
    13: item(b"()", b"/Dest [5 0 R /XYZ 0 400 0] /Count 2 /First 18 0 R"),
    14: item(b"(Section 1.1)", b"/Dest [3 0 R /FitH 600] /Next 15 0 R"),
    15: item(b"(Section 1.2)", b"/A << /S /GoTo /D [4 0 R /XYZ 0 400 null] >>"),
    16: item(b"(\\215A\\216 \\205 \\240)", b"/A << /S /URI /URI (http://x/) >> /Next 17 0 R"),
    17: item(b"(  line\\r\\nbreak\\t )", b"/Dest [99 0 R /Fit]"),
    18: item(None, b"/Next 19 0 R"),
    19: item(b"<EFBBBF636166C3A9>", b"/Dest [4 0 R /Fit]"),
}))

# Titles that are partly unreadable.
write(out + "/titles.pdf", document(b"/Outlines 10 0 R", {
    10: b"<< /Type /Outlines /First 11 0 R >>",
    11: item(b"<FEFF001B6A61001B0041D8000042D83DDE00>", b"/Next 12 0 R"),
    12: item(b"(x\\177y\\255z\\200)", b"/Next 13 0 R"),
    13: item(b"<EFBBBFFF41>", b"/Next 14 0 R"),
    14: item(b"(" + b"a" * 1023 + b"\\200)", b""),
}))

write(out + "/none.pdf", document(b"", {}))
write(out + "/nofirst.pdf", document(b"/Outlines 10 0 R", {10: b"<< /Type /Outlines /First null >>"}))

# A child that is the root, a row that is its own child, and two siblings in a ring.
write(out + "/loops.pdf", document(b"/Outlines 10 0 R", {
    10: b"<< /Type /Outlines /First 11 0 R >>",
    11: item(b"(A)", b"/First 10 0 R /Next 12 0 R"),
    12: item(b"(B)", b"/First 12 0 R /Next 13 0 R"),
    13: item(b"(C)", b"/Next 14 0 R"),
    14: item(b"(D)", b"/Next 13 0 R /First 11 0 R"),
}))

# A page mode behind a reference, the thumbnails, another name and not a name.
write(out + "/mode-reference.pdf", document(b"/PageMode 20 0 R", {20: b"/UseOutlines"}))
write(out + "/mode-thumbs.pdf", document(b"/PageMode /UseThumbs", {}))
write(out + "/mode-other.pdf", document(b"/PageMode /FullScreen", {}))
write(out + "/mode-broken.pdf", document(b"/PageMode (UseOutlines)", {}))

# A hundred rows each the child of the one before, and twenty thousand siblings.
deep = {10: b"<< /Type /Outlines /First 11 0 R >>"}
for index in range(100):
    deep[11 + index] = item(b"(d)", b"/First %d 0 R" % (12 + index) if index < 99 else b"")
write(out + "/deep.pdf", document(b"/Outlines 10 0 R", deep))
many = {10: b"<< /Type /Outlines /First 11 0 R >>"}
for index in range(20000):
    many[11 + index] = item(b"(m)", b"/Dest [3 0 R /Fit] " + (b"/Next %d 0 R" % (12 + index) if index < 19999 else b""))
write(out + "/many.pdf", document(b"/Outlines 10 0 R", many))
PY

cat > "$out/tree.expect" <<'EXPECT'
rows 9
0 0 0 0.0 [Chapter 1]
1 0 0 192.0 [Section 1.1]
1 0 1 392.0 [Section 1.2]
0 1 1 692.0 [第2章]
1 0 - -1.0 [“A” – €]
1 0 - -1.0 [line break]
0 0 2 -1.0 []
1 0 - -1.0 []
1 0 1 -1.0 [café]
mode 1
null EINVAL
EXPECT

# 1023 letters fit, and the bullet after them (3 bytes) does not.
long=$(printf 'a%.0s' $(seq 1023))
cat > "$out/titles.expect" <<EXPECT
rows 4
0 0 - -1.0 [A�B😀]
0 0 - -1.0 [x�y�z•]
0 0 - -1.0 [�A]
0 0 - -1.0 [$long]
mode 0
null EINVAL
EXPECT

printf 'rows 0\nmode 0\nnull EINVAL\n' > "$out/none.expect"
printf 'rows 0\nmode 0\nnull EINVAL\n' > "$out/nofirst.expect"
printf 'rows 4\n0 0 - -1.0 [A]\n0 0 - -1.0 [B]\n0 0 - -1.0 [C]\n0 0 - -1.0 [D]\nmode 0\nnull EINVAL\n' > "$out/loops.expect"
printf 'rows 32\ndeepest 31\nmode 0\nnull EINVAL\n' > "$out/deep.expect"
printf 'rows 10000\ndeepest 0\nmode 0\nnull EINVAL\n' > "$out/many.expect"
printf 'rows 0\nmode 1\nnull EINVAL\n' > "$out/mode-reference.expect"
printf 'rows 0\nmode 2\nnull EINVAL\n' > "$out/mode-thumbs.expect"
printf 'rows 0\nmode 0\nnull EINVAL\n' > "$out/mode-other.expect"
printf 'rows 0\nmode 0\nnull EINVAL\n' > "$out/mode-broken.expect"

status=0
for case in tree titles none nofirst loops deep many mode-reference mode-thumbs mode-other mode-broken; do
	arguments=""
	if [ "$case" = deep ] || [ "$case" = many ]; then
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
