#!/bin/sh
# Builds and runs tests/libtruetype-cff-host-test.c against libtruetype's CFF outlines ("OTTO" fonts) and the web
# font files that carry them.  The fonts are made here; fontTools is the oracle of the outlines only, and every
# other expected value is derived by hand from the specifications (Adobe Technical Notes #5176 and #5177, OpenType).
#
#   sh tests/libtruetype-cff-host-test.sh [WORKDIR]
#
# 1. The builds: -std=c11 -O2 -Wall -Wextra -Werror, and AddressSanitizer with UndefinedBehaviorSanitizer.
# 2. Correct fonts: every operator, subroutines at the three biases and ten deep, hints, arithmetic, matrices,
#    CID-keyed fonts (FDSelect 0 and 3): the outlines are within a thousandth of the em of fontTools' curves.
# 3. The counts and ENOSPC of truetype_glyph_outline(), and bold glyphs.
# 4. Damaged fonts: cut, broken INDEXes and DICTs, subroutines that call themselves, too much work or too many
#    points, a bad stack, a bad FDSelect: each refused with EINVAL or ENOTSUP, in time, with no sanitizer report.
# 5. Bytes changed at random (SEEDS, 3000 by default): no sanitizer report.
# 6. WOFF 1.0, WOFF 2.0 and raw "OTTO" files, and CFF2's, through the browser's text_font_file().
#
# WORKDIR defaults to build/tmp/cff-host and is reused.  The last line is `libtruetype-cff-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/cff-host}
PY=${PYTHON:-/usr/bin/python3}
CC=${CC:-cc}
SEEDS=${SEEDS:-3000}
export ZEDBSD_DIRECT_PYTHON=1
mkdir -p "$WORK/inc" "$WORK/data"
for name in truetype woff brotli zlib; do
	ln -sfn "$ROOT/include/libc/$name" "$WORK/inc/$name"
done
d=$ROOT/userland/desktop
SOURCES="$ROOT/tests/libtruetype-cff-host-test.c
	$d/libtruetype/face.c $d/libtruetype/cmap.c $d/libtruetype/outline.c $d/libtruetype/render.c
	$d/libtruetype/glyph.c $d/libtruetype/design.c $d/libtruetype/contour.c $d/libtruetype/color.c
	$d/libtruetype/companion.c $d/libtruetype/cff.c $d/libtruetype/variation.c
	$d/libbrowser/text/woff.c $d/libbrowser/base/buffer.c $d/libbrowser/base/utf.c
	$d/libwoff/woff2.c $d/libbrotli/brotli.c $d/libbrotli/dictionary.c $d/libbrotli/decode.c
	$ROOT/userland/base/libz/checksum.c $ROOT/userland/base/libz/inflate.c $ROOT/userland/base/libz/inflate-huffman.c $ROOT/userland/base/libz/deflate.c"
INCLUDES="-I $WORK/inc -I $ROOT -I $d/libbrowser -I $d/libtruetype -I $d/libbrotli"

# 1. The builds.
$CC -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror $INCLUDES $SOURCES -lm -o "$WORK/t" || exit 2
$CC -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all $INCLUDES $SOURCES -lm -o "$WORK/t-asan" || exit 2
echo "ok   1 builds (both warning free)"

fail=0
"$PY" -I - "$WORK" "$SEEDS" <<'PY' || fail=1
import errno, io, math, os, struct, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
from fontTools.fontBuilder import FontBuilder
from fontTools.misc.psCharStrings import T2CharString
from fontTools.pens.recordingPen import RecordingPen
from fontTools.ttLib import TTFont
from fontTools.ttLib.woff2 import WOFF2FlavorData

work, seeds = sys.argv[1], int(sys.argv[2])
data_dir = os.path.join(work, "data")
tool = os.path.join(work, "t")
tool_asan = os.path.join(work, "t-asan")
failed = []
env = dict(os.environ)
env["LD_LIBRARY_PATH"] = "/usr/lib/llvm-19/lib/clang/19/lib/linux:" + env.get("LD_LIBRARY_PATH", "")
env["ASAN_OPTIONS"] = "detect_leaks=1"

def report(name, ok, detail=""):
    print("%s %s%s" % ("ok  " if ok else "FAIL", name, (" " + detail) if detail else ""))
    if not ok:
        failed.append(name)

def run(args, binary=tool_asan, timeout=120):
    """Runs the driver; returns (returncode, stdout, stderr); a timeout is returncode -999."""
    try:
        r = subprocess.run([binary] + args, capture_output=True, text=True, env=env, timeout=timeout)
    except subprocess.TimeoutExpired:
        return -999, "", "timeout"
    return r.returncode, r.stdout, r.stderr

# ---- Charstrings, DICTs and INDEXes, written from the specifications.
OPS = {"hstem": 1, "vstem": 3, "vmoveto": 4, "rlineto": 5, "hlineto": 6, "vlineto": 7, "rrcurveto": 8, "callsubr": 10,
       "return": 11, "endchar": 14, "hstemhm": 18, "hintmask": 19, "cntrmask": 20, "rmoveto": 21, "hmoveto": 22,
       "vstemhm": 23, "rcurveline": 24, "rlinecurve": 25, "vvcurveto": 26, "hhcurveto": 27, "callgsubr": 29,
       "vhcurveto": 30, "hvcurveto": 31}
ESCAPES = {"and": 3, "or": 4, "not": 5, "abs": 9, "add": 10, "sub": 11, "div": 12, "neg": 14, "eq": 15, "drop": 18,
           "put": 20, "get": 21, "ifelse": 22, "random": 23, "mul": 24, "sqrt": 26, "dup": 27, "exch": 28,
           "index": 29, "roll": 30, "hflex": 34, "flex": 35, "hflex1": 36, "flex1": 37}

def number(v):
    """A charstring's number: the short forms, 28 for 16 bits, 255 for 16.16."""
    if isinstance(v, int):
        if -107 <= v <= 107:
            return bytes([v + 139])
        if 108 <= v <= 1131:
            v -= 108
            return bytes([247 + (v >> 8), v & 255])
        if -1131 <= v <= -108:
            v = -v - 108
            return bytes([251 + (v >> 8), v & 255])
        return b"\x1c" + struct.pack(">h", v)
    return b"\xff" + struct.pack(">i", int(round(v * 65536)))

def cs(*tokens):
    """A charstring of numbers, operator names and raw bytes."""
    out = b""
    for t in tokens:
        if isinstance(t, str):
            out += bytes([OPS[t]]) if t in OPS else bytes([12, ESCAPES[t]])
        elif isinstance(t, bytes):
            out += t
        else:
            out += number(t)
    return out

def index(items, off_size=None, offsets=None, count=None):
    """An INDEX; the overrides make broken ones."""
    if not items and count is None:
        return b"\0\0"
    offs = [1]
    for it in items:
        offs.append(offs[-1] + len(it))
    if offsets is not None:
        offs = offsets
    size = 1
    while offs[-1] >= (1 << (8 * size)) and size < 4:
        size += 1
    if off_size is not None:
        size_byte, size = off_size, max(1, min(off_size, 4))
    else:
        size_byte = size
    out = struct.pack(">HB", len(items) if count is None else count, size_byte)
    for o in offs:
        out += (o & 0xffffffff).to_bytes(4, "big")[4 - size:]
    return out + b"".join(items)

def real(text):
    """A DICT's real number from its text ("-1.5E-3", "E" with "-" after it)."""
    nibbles = []
    i = 0
    while i < len(text):
        c = text[i]
        if c.isdigit():
            nibbles.append(int(c))
        elif c == ".":
            nibbles.append(10)
        elif c == "E":
            if text[i + 1:i + 2] == "-":
                nibbles.append(12)
                i += 1
            else:
                nibbles.append(11)
        elif c == "-":
            nibbles.append(14)
        i += 1
    nibbles.append(15)
    if len(nibbles) % 2:
        nibbles.append(15)
    return b"\x1e" + bytes((nibbles[i] << 4) | nibbles[i + 1] for i in range(0, len(nibbles), 2))

def fixed_int(v):
    """A DICT integer in its five-byte form, so a DICT's length does not depend on its values."""
    return b"\x1d" + struct.pack(">i", v)

def operand(v):
    if isinstance(v, str):
        return real(v)
    if isinstance(v, float):
        return real(repr(v).replace("e-", "E-").replace("e+", "E").replace("e", "E"))
    return fixed_int(v)

def dict_bytes(entries):
    """Entries of (operator, operands); an escaped operator is 1200 + its second byte."""
    out = b""
    for op, values in entries:
        for v in values:
            out += operand(v)
        out += bytes([12, op - 1200]) if op >= 1200 else bytes([op])
    return out

def build_cff(glyphs, subrs=(), gsubrs=(), matrix=None, cid=None, private=True, patch=None):
    """
    A CFF table of glyphs (charstrings' bytes, glyph 0 first).
    cid: {"fds": [(matrix or None, subrs)], "select_format": 0 or 3, "select": [fd of each glyph]}.
    patch: {"top": {op: operands} (replace or add), "private": [...] entries, "charstrings_index": bytes, ...}.
    """
    patch = patch or {}
    n = len(glyphs)
    header = bytes([1, 0, 4, 4])
    name_index = patch.get("name_index", index([b"T"]))
    strings = index([b"Adobe", b"Identity"]) if cid else index([])
    gsubr_index = patch.get("gsubr_index", index(list(gsubrs)))
    charset = b"\0" + b"".join(struct.pack(">H", i) for i in range(1, n))
    charstrings = patch.get("charstrings_index", index(list(glyphs)))
    fds = cid["fds"] if cid else [(None, subrs)]
    select = b""
    if cid:
        fmt = cid["select_format"]
        of = cid["select"]
        if fmt == 0:
            select = bytes([0]) + bytes(of)
        else:
            ranges = []
            for g, fd in enumerate(of):
                if not ranges or ranges[-1][1] != fd:
                    ranges.append((g, fd))
            select = bytes([3]) + struct.pack(">H", len(ranges)) + b"".join(struct.pack(">HB", g, fd) for g, fd in ranges) + struct.pack(">H", n)
    select = patch.get("select", select)

    def private_bytes(local):
        if not private:
            return b"", b""
        if local:
            size = len(dict_bytes([(19, [0])]))
            return dict_bytes([(19, [patch.get("subrs_offset", size)])]), index(list(local))
        return b"", b""

    privates = [private_bytes(local) for _, local in fds]

    def top_entries(at):
        entries = [(15, [at["charset"]]), (17, [patch.get("charstrings_offset", at["charstrings"])])]
        if cid:
            entries = [(1230, [391, 392, 0])] + entries + [(1236, [patch.get("fdarray_offset", at["fdarray"])]), (1237, [patch.get("fdselect_offset", at["fdselect"])])]
        elif private:
            entries.append((18, [patch.get("private_size", len(privates[0][0])), patch.get("private_offset", at["private0"])]))
        if matrix is not None:
            entries.append((1207, matrix))
        for op, values in patch.get("top", {}).items():
            entries = [e for e in entries if e[0] != op] + [(op, values)]
        return entries

    def fd_index(at):
        items = []
        for i, (fd_matrix, _) in enumerate(fds):
            entries = []
            if private:
                entries.append((18, [len(privates[i][0]), at["private%d" % i]]))
            if fd_matrix is not None:
                entries.append((1207, fd_matrix))
            items.append(dict_bytes(entries))
        return patch.get("fdarray_index", index(items))

    at = {"charset": 0, "charstrings": 0, "fdarray": 0, "fdselect": 0}
    for i in range(len(fds)):
        at["private%d" % i] = 0
    for _ in range(2):
        top = index([dict_bytes(top_entries(at)) + patch.get("top_raw", b"")])
        place = len(header) + len(name_index) + len(top) + len(strings) + len(gsubr_index)
        at["charset"] = place
        place += len(charset)
        at["fdselect"] = place
        place += len(select)
        at["charstrings"] = place
        place += len(charstrings)
        if cid:
            at["fdarray"] = place
            place += len(fd_index(at))
        for i, (dictionary, local) in enumerate(privates):
            at["private%d" % i] = place
            place += len(dictionary) + len(local)
    top = index([dict_bytes(top_entries(at)) + patch.get("top_raw", b"")])
    out = header + name_index + top + strings + gsubr_index + charset + select + charstrings
    if cid:
        out += fd_index(at)
    for dictionary, local in privates:
        out += dictionary + local
    return out

# ---- The sfnt around a CFF table.
BASES = {}

def base_tables(n, upem):
    if (n, upem) not in BASES:
        order = [".notdef"] + ["g%d" % i for i in range(1, n)]
        fb = FontBuilder(upem, isTTF=False)
        fb.setupGlyphOrder(order)
        fb.setupCharacterMap({0xE000 + i: name for i, name in enumerate(order) if i and i < 6000})
        fb.setupCFF("T", {}, {name: T2CharString(program=["endchar"]) for name in order}, {})
        fb.setupHorizontalMetrics({name: (upem // 2, 0) for name in order})
        fb.setupHorizontalHeader(ascent=upem * 4 // 5, descent=-upem // 5)
        fb.setupNameTable({"familyName": "T", "styleName": "R"})
        fb.setupOS2()
        fb.setupPost()
        buf = io.BytesIO()
        fb.font.save(buf)
        reader = TTFont(io.BytesIO(buf.getvalue())).reader
        BASES[(n, upem)] = {tag: reader[tag] for tag in reader.keys() if tag != "CFF "}
    return dict(BASES[(n, upem)])

def sfnt(tables, flavor=b"OTTO"):
    tags = sorted(tables)
    head = flavor + struct.pack(">HHHH", len(tags), 0, 0, 0)
    place = 12 + 16 * len(tags)
    records, body = b"", b""
    for tag in tags:
        data = tables[tag]
        records += tag.encode("latin1") + struct.pack(">III", 0, place, len(data))
        padded = data + b"\0" * (-len(data) % 4)
        body += padded
        place += len(padded)
    return head + records + body

def font(cff, n, upem=1000, tag="CFF "):
    tables = base_tables(n, upem)
    tables[tag] = cff
    return sfnt(tables)

def save(name, content):
    path = os.path.join(data_dir, name)
    with open(path, "wb") as f:
        f.write(content)
    return path

# ---- The oracle: fontTools' curves, and both sides flattened into polylines.
def parse_glyphs(out):
    glyphs = {}
    current = None
    contour = []
    opened = None
    for line in out.splitlines():
        w = line.split()
        if w[0] == "open":
            opened = int(w[1])
        elif w[0] == "glyph":
            current = {"error": int(w[2]), "points": int(w[3]), "contours": [], "box": [int(x) for x in w[5:9]]}
            glyphs[int(w[1])] = current
            contour = []
        elif w[0] == "p":
            contour.append((float(w[1]), float(w[2]), int(w[3])))
        elif w[0] == "end":
            current["contours"].append(contour)
            contour = []
    return opened, glyphs

def flatten_ours(contour, steps=64):
    """A TrueType contour (on and off points, an off always followed by an on or the first) as a closed polyline."""
    pts = contour
    line = [(pts[0][0], pts[0][1])]
    i = 1
    n = len(pts)
    while i <= n:
        x, y, on = pts[i % n]
        if on:
            line.append((x, y))
            i += 1
            continue
        ex, ey, eon = pts[(i + 1) % n]
        assert eon, "two control points in a row"
        px, py = line[-1]
        for s in range(1, steps + 1):
            t = s / steps
            u = 1 - t
            line.append((u * u * px + 2 * u * t * x + t * t * ex, u * u * py + 2 * u * t * y + t * t * ey))
        i += 2
    return line

def flatten_oracle(recording, matrix, steps=64):
    """fontTools' recorded pen calls as closed polylines, in design units; a contour without area is dropped."""
    a, b, c, d, e, f = matrix
    def tr(p):
        return (a * p[0] + c * p[1] + e, b * p[0] + d * p[1] + f)
    contours, line, drawn = [], [], 0
    def finish():
        if line:
            distinct = []
            for p in line:
                if not distinct or math.dist(p, distinct[-1]) > 1e-9:
                    distinct.append(p)
            if len(distinct) > 1 and math.dist(distinct[0], distinct[-1]) <= 1e-9:
                distinct.pop()
            if len(distinct) >= 3:
                line.append(line[0])
                contours.append(list(line))
    for op, args in recording:
        if op == "moveTo":
            finish()
            line = [tr(args[0])]
        elif op == "lineTo":
            line.append(tr(args[0]))
        elif op == "curveTo":
            p0 = line[-1]
            p1, p2, p3 = [tr(p) for p in args]
            for s in range(1, steps + 1):
                t = s / steps
                u = 1 - t
                line.append(tuple(u * u * u * p0[k] + 3 * u * u * t * p1[k] + 3 * u * t * t * p2[k] + t * t * t * p3[k] for k in (0, 1)))
        elif op in ("closePath", "endPath"):
            finish()
            line = []
    finish()
    return contours

def seg_distance(p, a, b):
    ax, ay = a
    dx, dy = b[0] - ax, b[1] - ay
    length = dx * dx + dy * dy
    t = 0.0 if length == 0 else max(0.0, min(1.0, ((p[0] - ax) * dx + (p[1] - ay) * dy) / length))
    return math.hypot(p[0] - ax - t * dx, p[1] - ay - t * dy)

def hausdorff(a, b):
    worst = 0.0
    for one, two in ((a, b), (b, a)):
        segments = list(zip(two, two[1:] + two[:1]))
        for p in one[::3] + one[-1:]:
            worst = max(worst, min(seg_distance(p, s, t) for s, t in segments))
    return worst

def oracle(otf, glyph, matrix):
    f = TTFont(io.BytesIO(otf))
    pen = RecordingPen()
    f.getGlyphSet()[f.getGlyphOrder()[glyph]].draw(pen)
    return flatten_oracle(pen.value, matrix)

def compare(ours_contours, expected, upem, label):
    if len(ours_contours) != len(expected):
        return "%s: %d contours, expected %d" % (label, len(ours_contours), len(expected))
    tolerance = upem / 1000.0
    for i, (ours, want) in enumerate(zip(ours_contours, expected)):
        d = hausdorff(flatten_ours(ours), want)
        if d > tolerance:
            return "%s: contour %d strays %.3f (allowed %.3f)" % (label, i, d, tolerance)
    return None

def scale(upem, m=(0.001, 0, 0, 0.001, 0, 0)):
    return tuple(v * upem for v in m)

def check_glyphs(name, otf, expectations, upem, binary=tool_asan):
    """expectations: {glyph: (contours flattened)}; the font must open and each glyph match."""
    path = save(name + ".otf", otf)
    code, out, err = run(["--glyphs", path], binary)
    if code != 0:
        report("2 " + name, False, "exit %d %s" % (code, err[-600:]))
        return None
    opened, glyphs = parse_glyphs(out)
    if opened != 0:
        report("2 " + name, False, "open %s" % opened)
        return None
    problems = []
    for g, expected in expectations.items():
        got = glyphs.get(g)
        if got is None or got["error"] != 0:
            problems.append("glyph %d error %s" % (g, got and got["error"]))
            continue
        p = compare(got["contours"], expected, upem, "glyph %d" % g)
        if p:
            problems.append(p)
    report("2 " + name, not problems, "; ".join(problems[:4]))
    return path, glyphs

def draws(glyphs, subrs=(), gsubrs=(), upem=1000, matrix=None, cid=None):
    cff = build_cff(glyphs, subrs, gsubrs, matrix, cid)
    return font(cff, len(glyphs), upem), cff

# ---- 2 Correct fonts.
SQUARE = cs(100, 100, "rmoveto", 400, 0, 0, 400, -400, 0, "rlineto", "endchar")
K = 110
CIRCLE = cs(500, 300, "rmoveto", 0, K, -90, 90, -K, 0, "rrcurveto", -K, 0, -90, -90, 0, -K, "rrcurveto",
            0, -K, 90, -90, K, 0, "rrcurveto", K, 0, 90, 90, 0, K, "rrcurveto", "endchar")
BACK = [-200, 0, 0, -200]

shapes = {
    "square": cs(50, 100, 100, "rmoveto", 400, 0, 0, 400, -400, 0, "rlineto", "endchar"),
    "circle": CIRCLE,
    "vv even": cs(100, 100, "rmoveto", 80, 40, 60, 90, "vvcurveto", 100, 0, 0, -100, "rlineto", "endchar"),
    "vv odd": cs(100, 100, "rmoveto", 30, 80, 40, 60, 90, 70, 30, 50, 80, "vvcurveto", 300, -100, "rlineto", "endchar"),
    "hh even": cs(100, 100, "rmoveto", 80, 40, 60, 90, "hhcurveto", 0, 300, -200, 0, "rlineto", "endchar"),
    "hh odd": cs(100, 100, "rmoveto", 30, 80, 40, 60, 90, 70, 30, 50, 80, "hhcurveto", -100, 300, -200, 0, "rlineto", "endchar"),
    "vh 4": cs(100, 100, "rmoveto", 120, 60, 60, 90, "vhcurveto", -200, -200, "rlineto", "endchar"),
    "vh 5": cs(100, 100, "rmoveto", 120, 60, 60, 90, 40, "vhcurveto", -200, -200, "rlineto", "endchar"),
    "vh 8": cs(100, 100, "rmoveto", 120, 60, 60, 90, 90, -60, -60, -120, "vhcurveto", -100, 0, "rlineto", "endchar"),
    "vh 9": cs(100, 100, "rmoveto", 120, 60, 60, 90, 90, -60, -60, -120, 30, "vhcurveto", "endchar"),
    "hv 4": cs(100, 100, "rmoveto", 120, 60, 60, 90, "hvcurveto", -200, 0, "rlineto", "endchar"),
    "hv 5": cs(100, 100, "rmoveto", 120, 60, 60, 90, 40, "hvcurveto", -200, 0, "rlineto", "endchar"),
    "hv 9": cs(100, 100, "rmoveto", 120, 60, 60, 90, 90, -60, -60, -120, 30, "hvcurveto", -100, 0, "rlineto", "endchar"),
    "rcurveline": cs(100, 100, "rmoveto", 40, 120, 100, 30, 90, -40, -10, 100, "rcurveline", "endchar"),
    "rlinecurve 2": cs(100, 100, "rmoveto", 200, 0, 50, 100, -100, 100, -100, -30, "rlinecurve", "endchar"),
    "rlinecurve 4": cs(100, 100, "rmoveto", 200, 0, 50, 100, -20, 30, -100, 50, -100, -30, -50, 10, "rlinecurve", "endchar"),
    "hlineto": cs(100, 100, "rmoveto", 200, 300, -100, -100, "hlineto", "endchar"),
    "vlineto": cs(100, 100, "rmoveto", 200, 300, 100, "vlineto", "endchar"),
    "hmoveto": cs(600, 50, "hmoveto", 100, 100, 200, 0, "rlineto", "endchar"),
    "vmoveto": cs(600, 50, "vmoveto", 100, 100, 200, 0, "rlineto", "endchar"),
    "hflex": cs(100, 100, "rmoveto", 100, 50, 60, 50, 50, 60, 50, "hflex", 0, 200, -300, 0, "rlineto", "endchar"),
    "flex": cs(100, 100, "rmoveto", 50, 40, 50, 30, 50, 20, 50, -20, 50, -30, 50, -40, 50, "flex", 0, 200, -300, 0, "rlineto", "endchar"),
    "hflex1": cs(100, 100, "rmoveto", 40, 30, 50, 40, 40, 40, 50, -30, 40, "hflex1", 0, 200, -200, 0, "rlineto", "endchar"),
    "flex1 across": cs(100, 100, "rmoveto", 50, 40, 50, 30, 50, 10, 50, -10, 50, -30, 50, "flex1", 0, 200, -200, 0, "rlineto", "endchar"),
    "flex1 up": cs(100, 100, "rmoveto", 40, 50, 30, 50, 10, 50, -10, 50, -30, 50, 50, "flex1", 200, 0, 0, -200, "rlineto", "endchar"),
    "two contours": cs(0, 0, "rmoveto", 300, 0, 0, 300, -300, 0, "rlineto", 50, 50, "rmoveto", 0, 200, 200, 0, 0, -200, "rlineto", "endchar"),
    "no endchar": cs(100, 100, "rmoveto", 400, 0, 0, 400, "rlineto"),
    "16.16": cs(100.5, 100.25, "rmoveto", 400.125, 0, 0, 400.75, -400.125, 0, "rlineto", "endchar"),
    "shortint": cs(100, 100, "rmoveto", 2000, 0, 0, 2000, -2000, 0, "rlineto", "endchar"),
}
names = list(shapes)
glyphs = [cs("endchar")] + [shapes[n] for n in names]
otf, cff = draws(glyphs)
expected = {i + 1: oracle(otf, i + 1, scale(1000)) for i in range(len(names))}
assert all(expected.values()), [names[i] for i, v in enumerate(expected.values()) if not v]
result = check_glyphs("operators (%d shapes)" % len(names), otf, expected, 1000)
all_fonts = [("operators", otf)]

# Subroutines at the three biases (the bias is 107 below 1240 subroutines, 1131 below 33900, else 32768), local and global.
def bias(count):
    return 107 if count < 1240 else (1131 if count < 33900 else 32768)

for count in (1239, 1240, 33900):
    first = cs(100, 100, "rmoveto", 400, 0, "rlineto", "return")
    last = cs(0, 400, "rlineto", -400, 0, "rlineto", "return")
    local = [first] + [cs("return")] * (count - 2) + [last]
    program = cs(0 - bias(count), "callsubr", count - 1 - bias(count), "callsubr", "endchar")
    gprogram = cs(0 - bias(count), "callgsubr", count - 1 - bias(count), "callgsubr", "endchar")
    otf, _ = draws([cs("endchar"), program, gprogram], subrs=local, gsubrs=local)
    want = flatten_oracle([("moveTo", [(100, 100)]), ("lineTo", [(500, 100)]), ("lineTo", [(500, 500)]), ("lineTo", [(100, 500)]), ("closePath", [])], scale(1000))
    check_glyphs("subroutines %d (local and global)" % count, otf, {1: want, 2: want}, 1000)

square_want = flatten_oracle([("moveTo", [(100, 100)]), ("lineTo", [(500, 100)]), ("lineTo", [(500, 500)]), ("lineTo", [(100, 500)]), ("closePath", [])], scale(1000))
# Ten deep: subroutine i calls i + 1, the tenth draws.
chain = [cs(i + 1 - 107, "callsubr", "return") for i in range(9)] + [cs(100, 100, "rmoveto", 400, 0, 0, 400, -400, 0, "rlineto", "return")]
otf, _ = draws([cs("endchar"), cs(-107, "callsubr", "endchar")], subrs=chain)
check_glyphs("subroutines 10 deep", otf, {1: square_want}, 1000)
all_fonts.append(("subroutines", otf))

# Hints: 5 hstem pairs and 4 vstem pairs implied by hintmask are 9 stems, a mask of 2 bytes; cntrmask likewise.
hints = cs(500, 10, 20, 30, 20, 50, 20, 70, 20, 90, 20, "hstemhm", 10, 20, 30, 20, 50, 20, 70, 20, "hintmask", b"\xff\x80",
           100, 100, "rmoveto", 400, 0, "rlineto", "cntrmask", b"\xaa\x00", 0, 400, -400, 0, "rlineto", "endchar")
vstems = cs(10, 20, 30, 20, "hstem", 40, 20, "vstem", "hintmask", b"\xe0", 100, 100, "rmoveto", 400, 0, 0, 400, -400, 0, "rlineto", "endchar")
otf, _ = draws([cs("endchar"), hints, vstems])
check_glyphs("hints", otf, {1: square_want, 2: square_want}, 1000)

# Arithmetic and the stack operators: each glyph must draw the plain square, by hand.
def square_of(*p):
    return cs(*p)

arithmetic = {
    "add sub div neg": square_of(100, 100, "rmoveto", 300, 100, "add", 0, "rlineto", 0, 800, 2, "div", "rlineto", 500, 100, "sub", "neg", 0, "rlineto", "endchar"),
    "abs mul sqrt": square_of(100, 100, "rmoveto", -400, "abs", 0, "rlineto", 0, 400, 400, "mul", "sqrt", "rlineto", -400, 0, "rlineto", "endchar"),
    "not and or eq": square_of(100, 100, "rmoveto", 399, 0, "not", "add", 0, 0, 7, "and", "add", "rlineto", 0, 399, 5, 5, "eq", "add", "rlineto",
                                -400, 0, 0, "or", "rlineto", "endchar"),
    "put get dup": square_of(100, 100, "rmoveto", 400, 3, "put", 3, "get", 0, "rlineto", 0, 200, "dup", "add", "rlineto", -400, 0, "rlineto", "endchar"),
    "ifelse": square_of(100, 100, "rmoveto", 400, 9, 1, 2, "ifelse", 0, "rlineto", 0, 9, 400, 2, 1, "ifelse", "rlineto", -400, 0, "rlineto", "endchar"),
    "exch drop": square_of(100, 100, "rmoveto", 0, 400, "exch", "rlineto", 0, 400, 7, "drop", "rlineto", -400, 0, "rlineto", "endchar"),
    # index 1 copies the number under the top; a negative index copies the top; random is dropped.
    "index random": square_of(100, 100, "rmoveto", 400, 0, 1, "index", "drop", "rlineto", 0, 400, -1, "index", "drop", "random", "drop", "rlineto",
                              -400, 0, "rlineto", "endchar"),
    # (0 400) roll 2 by 1 is (400 0); (5 400 0) roll 3 by -1 is (400 0 5), the 5 dropped.
    "roll": square_of(100, 100, "rmoveto", 0, 400, 2, 1, "roll", "rlineto", 5, 0, 400, 3, -1, "roll", "drop", "rlineto", -400, 0, 2, 0, "roll", "rlineto", "endchar"),
    "width first": square_of(600, 200, -100, "add", 100, "rmoveto", 400, 0, 0, 400, -400, 0, "rlineto", "endchar"),
}
names = list(arithmetic)
otf, _ = draws([cs("endchar")] + [arithmetic[n] for n in names])
check_glyphs("arithmetic (%s)" % ", ".join(names), otf, {i + 1: square_want for i in range(len(names))}, 1000)
all_fonts.append(("arithmetic", otf))

# Empty glyphs, a degenerate contour and a closing point on the first.
otf, _ = draws([cs("endchar"), cs(500, "endchar"), cs(100, 100, "rmoveto", 100, 0, "rlineto", "endchar"),
                cs(100, 100, "rmoveto", 400, 0, 0, 400, -400, 0, 0, -400, "rlineto", "endchar"), cs(100, 100, "rmoveto", "endchar")])
r = check_glyphs("empty, degenerate and closed contours", otf, {0: [], 1: [], 2: [], 3: square_want, 4: []}, 1000)
if r:
    got = r[1]
    ok = got[3]["points"] == 4 and got[3]["box"] == [100, 100, 500, 500] and got[1]["box"] == [0, 0, 0, 0]
    report("2 closing point dropped, box from the points", ok, "points %d box %s" % (got[3]["points"], got[3]["box"]))

# FontMatrix: the em's scale, and none at all (the charstrings are then in design units).
for upem, matrix, factor in ((1000, ["0.001", 0, 0, "0.001", 0, 0], 1.0), (512, ["1953125E-9", 0, 0, "1953125E-9", 0, 0], 1.0),
                             (2048, ["0.00048828125", 0, 0, "0.00048828125", 0, 0], 1.0), (2000, None, 1.0),
                             (1000, ["0.002", 0, 0, "0.002", 0, 0], 2.0)):
    otf, _ = draws([cs("endchar"), SQUARE, CIRCLE], upem=upem, matrix=matrix)
    want = {1: oracle(otf, 1, (factor, 0, 0, factor, 0, 0)), 2: oracle(otf, 2, (factor, 0, 0, factor, 0, 0))}
    check_glyphs("FontMatrix %s upem %d" % (matrix and matrix[0], upem), otf, want, upem)
    if upem == 512:
        all_fonts.append(("matrix", otf))

# CID-keyed fonts: two font DICTs with their own subroutines and matrices, FDSelect formats 0 and 3.
sub0 = [cs(100, 100, "rmoveto", 400, 0, 0, 400, -400, 0, "rlineto", "return")]
sub1 = [cs(100, 100, "rmoveto", 200, 100, -100, 200, -100, -100, "rlineto", "return")]
body = cs(-107, "callsubr", "endchar")
glyph_list = [cs("endchar"), body, body, body, body]
selection = [0, 1, 0, 1, 1]
identity_top = None
cid_cases = (
    ("separate matrices", identity_top, ["0.001", 0, 0, "0.001", 0, 0], ["0.002", 0, 0, "0.002", 0, 0], (1.0, 0, 0, 1.0, 0, 0), (2.0, 0, 0, 2.0, 0, 0)),
    ("skew after the font DICT's", ["0.001", 0, 0, "0.001", 0, 0], [1, 0, "0.2", 1, 10, 20], [1, 0, 0, 1, 0, 0],
     (1.0, 0, 0.2, 1.0, 10, 20), (1.0, 0, 0, 1.0, 0, 0)),
)
for label, top_matrix, m0, m1, t0, t1 in cid_cases:
    for fmt in (0, 3):
        cid = {"fds": [(m0, sub0), (m1, sub1)], "select_format": fmt, "select": selection}
        otf, _ = draws(glyph_list, matrix=top_matrix, cid=cid)
        want = {}
        for g in range(1, 5):
            want[g] = oracle(otf, g, t0 if selection[g] == 0 else t1)
        check_glyphs("CID %s, FDSelect %d" % (label, fmt), otf, want, 1000)
        all_fonts.append(("cid%d%s" % (fmt, label[:4]), otf))

# ---- 3 The contract and bold.
for name, otf in all_fonts[:4] + all_fonts[-2:]:
    path = save("c-%s.otf" % name, otf)
    code, out, err = run(["--contract", path])
    report("3-1 counts and ENOSPC: %s" % name, code == 0 and "PASS" in out, (out + err)[-500:] if code != 0 else out.strip().splitlines()[-1])
# Simple shapes, whose ink bold must grow: a square, the circle, and a square with a hole turning the other way.
HOLE = cs(100, 100, "rmoveto", 500, 0, 0, 500, -500, 0, "rlineto", 150, -350, "rmoveto", 0, 200, 200, 0, 0, -200, "rlineto", "endchar")
bold_font, _ = draws([cs("endchar"), SQUARE, CIRCLE, HOLE])
for name, otf in (("shapes", bold_font), ("cid", all_fonts[-1][1])):
    path = save("b-%s.otf" % name, otf)
    code, out, err = run(["--bold", path])
    report("3-2 bold: %s" % name, code == 0, out.strip().splitlines()[-1] if out else err[-500:])

# ---- 4 Damaged fonts: each is refused with EINVAL or ENOTSUP, at open or at the target glyph (1).
REFUSED = (errno.EINVAL, errno.ENOTSUP)
cases = []   # (name, otf, where: "open" or "glyph")

def broken(name, glyph=SQUARE, where="glyph", subrs=(), gsubrs=(), matrix=None, cid=None, patch=None, upem=1000, table="CFF "):
    glyphs = [cs("endchar"), glyph]
    cff = build_cff(glyphs, subrs, gsubrs, matrix, cid, patch=patch)
    cases.append((name, font(cff, len(glyphs), upem, table), where))

def opening(name, **kw):
    broken(name, where="open", **kw)

# Header and tables.
good = build_cff([cs("endchar"), SQUARE])
cases.append(("major version 2", font(b"\x02" + good[1:], 2), "open"))
cases.append(("header size 0", font(good[:2] + b"\0" + good[3:], 2), "open"))
cases.append(("header size 3", font(good[:2] + b"\x03" + good[3:], 2), "open"))
cases.append(("header size over the table", font(good[:2] + b"\xff" + good[3:40], 2), "open"))
cases.append(("table of 3 bytes", font(good[:3], 2), "open"))
cases.append(("CFF2 table only", font(good, 2, tag="CFF2"), "open"))
cases.append(("OTTO with no CFF table", sfnt(base_tables(2, 1000)), "open"))
cases.append(("ttcf flavor", sfnt({**base_tables(2, 1000), "CFF ": good}, b"ttcf"), "open"))
# INDEXes.
items = [b"T"]
for size in (0, 5, 255):
    opening("name INDEX offSize %d" % size, patch={"name_index": index(items, off_size=size)})
    opening("charstrings INDEX offSize %d" % size, patch={"charstrings_index": index([cs("endchar"), SQUARE], off_size=size)})
glyph_pair = [cs("endchar"), SQUARE]
total = 1 + len(glyph_pair[0]) + len(glyph_pair[1])
broken("charstrings offsets reversed", patch={"charstrings_index": index(glyph_pair, offsets=[1, total, 2])})
broken("charstrings offset 0", patch={"charstrings_index": index(glyph_pair, offsets=[1, 0, total])})
opening("charstrings last offset past the data", patch={"charstrings_index": index(glyph_pair, offsets=[1, 2, 60000])})
opening("charstrings last offset 0", patch={"charstrings_index": index(glyph_pair, offsets=[1, 2, 0])})
broken("charstrings middle offset past the data", patch={"charstrings_index": index(glyph_pair, offsets=[1, 60000, total])})
opening("name INDEX count 65535", patch={"name_index": index(items, count=65535)})
opening("charstrings count 65535", patch={"charstrings_index": index(glyph_pair, count=65535)})
opening("global subrs count 65535", patch={"gsubr_index": index([b"\x0b"], count=65535)})
opening("no glyphs", patch={"charstrings_index": b"\0\0"})
# DICTs; the raw bytes go at the end of the Top DICT.
opening("49 operands", patch={"top_raw": b"\x8b" * 49 + b"\x00"})
opening("real that never ends", patch={"top_raw": b"\x1e\x11"})
opening("real with two points", patch={"top_raw": b"\x1e\x1a\xa1\xff\x00"})
opening("real with the reserved nibble", patch={"top_raw": b"\x1e\x1d\xff\x00"})
opening("an escaped operator cut off", patch={"top_raw": b"\x0c"})
opening("a reserved byte", patch={"top_raw": b"\x16"})
opening("an integer cut off", patch={"top_raw": b"\x1d\x00\x00"})
opening("huge exponent in FontMatrix", matrix=["1E999", 0, 0, "1E999", 0, 0])
opening("FontMatrix of no determinant", matrix=["0.001", 0, "0.001", 0, 0, 0])
opening("FontMatrix of five numbers", patch={"top": {1207: ["0.001", 0, 0, "0.001", 0]}})
for name, key, value in (("charstrings offset negative", "charstrings_offset", -1), ("charstrings offset past the table", "charstrings_offset", 1 << 24),
                         ("private offset negative", "private_offset", -5), ("private offset past the table", "private_offset", 1 << 24),
                         ("private size negative", "private_size", -1), ("private size past the table", "private_size", 1 << 24)):
    opening(name, subrs=[cs("return")], patch={key: value})
opening("subrs offset past the table", subrs=[cs("return")], patch={"subrs_offset": 1 << 24})
opening("subrs offset negative", subrs=[cs("return")], patch={"subrs_offset": -4})
opening("CharstringType 1", patch={"top": {1206: [1]}})
cid_base = {"fds": [(None, sub0)], "select_format": 0, "select": [0, 0]}
opening("FDArray offset past the table", cid=cid_base, patch={"fdarray_offset": 1 << 24})
opening("FDSelect offset past the table", cid=cid_base, patch={"fdselect_offset": 1 << 24})
opening("FDArray of 257", cid=cid_base, patch={"fdarray_index": index([b""] * 257)})
opening("FDArray empty", cid=cid_base, patch={"fdarray_index": b"\0\0"})
opening("FDSelect names no font DICT (format 0)", cid=cid_base, patch={"select": b"\0\0\5"})
opening("FDSelect names no font DICT (format 3)", cid=cid_base, patch={"select": b"\3\0\1" + struct.pack(">HB", 0, 5) + struct.pack(">H", 2)})
opening("FDSelect ranges out of order", cid=cid_base, patch={"select": b"\3\0\2" + struct.pack(">HBHB", 0, 0, 0, 0) + struct.pack(">H", 2)})
opening("FDSelect starts after glyph 0", cid=cid_base, patch={"select": b"\3\0\1" + struct.pack(">HB", 1, 0) + struct.pack(">H", 2)})
opening("FDSelect sentinel short", cid=cid_base, patch={"select": b"\3\0\1" + struct.pack(">HB", 0, 0) + struct.pack(">H", 1)})
opening("FDSelect of no ranges", cid=cid_base, patch={"select": b"\3\0\0" + struct.pack(">H", 2)})
opening("FDSelect format 1", cid=cid_base, patch={"select": b"\1\0\0"})
# Subroutines.
call0 = cs(-107, "callsubr", "endchar")
broken("a subroutine that calls itself", call0, subrs=[cs(-107, "callsubr", "return")])
broken("two that call each other", call0, subrs=[cs(-106, "callsubr", "return"), cs(-107, "callsubr", "return")])
broken("global and local call each other", call0, subrs=[cs(-107, "callgsubr", "return")], gsubrs=[cs(-107, "callsubr", "return")])
broken("global that calls itself", cs(-107, "callgsubr", "endchar"), gsubrs=[cs(-107, "callgsubr", "return")])
eleven = [cs(i + 1 - 107, "callsubr", "return") for i in range(10)] + [cs("return")]
broken("11 deep", call0, subrs=eleven)
broken("subroutine number past the end", cs(5 - 107, "callsubr", "endchar"), subrs=[cs("return")])
broken("subroutine number before the start", cs(-5 - 107, "callsubr", "endchar"), subrs=[cs("return")])
broken("subroutine number huge", cs(32767, "callsubr", "endchar"), subrs=[cs("return")])
broken("subroutine number fraction", cs(-106.5, "callsubr", "endchar"), subrs=[cs("return"), cs("return")])
broken("callsubr with an empty stack", cs("callsubr", "endchar"), subrs=[cs("return")])
broken("callsubr with no subroutines", call0)
broken("return outside a subroutine", cs("return"))
# Work: glyph calls subroutine 0, which calls subroutine 1 many times: far past 65536 numbers and operators.
work = [cs(*([-106, "callsubr"] * 200), "return"), cs(*([1, "drop"] * 200), "return")]
broken("more work than a glyph may take", cs(*([-107, "callsubr"] * 200), "endchar"), subrs=work)
# The stack and the operators.
broken("49 numbers", cs(*([1] * 49), "endchar"))
broken("rlineto with no numbers", cs(0, 0, "rmoveto", "rlineto", "endchar"))
broken("rlineto with 3 numbers", cs(0, 0, "rmoveto", 1, 2, 3, "rlineto", "endchar"))
broken("rrcurveto with 5 numbers", cs(0, 0, "rmoveto", 1, 2, 3, 4, 5, "rrcurveto", "endchar"))
broken("rmoveto with 4 numbers", cs(1, 2, 3, 4, "rmoveto", "endchar"))
broken("flex with 12 numbers", cs(0, 0, "rmoveto", *([1] * 12), "flex", "endchar"))
broken("vvcurveto with 6 numbers", cs(0, 0, "rmoveto", *([1] * 6), "vvcurveto", "endchar"))
broken("endchar with 4 (an accent)", cs(0, 0, 65, 97, "endchar"))
broken("endchar with 2", cs(0, 0, "endchar"))
broken("add with one number", cs(1, "add", "endchar"))
broken("drop with none", cs("drop", "endchar"))
broken("put past the array", cs(1, 32, "put", "endchar"))
broken("put negative", cs(1, -1, "put", "endchar"))
broken("put fraction", cs(1, 1.5, "put", "endchar"))
broken("get huge", cs(32767, "get", "endchar"))
broken("index past the stack", cs(1, 2, 5, "index", "endchar"))
broken("index huge", cs(1, 32767, "index", "endchar"))
broken("index fraction", cs(1, 2, 0.5, "index", "endchar"))
broken("roll of more than there is", cs(1, 2, 5, 1, "roll", "endchar"))
broken("roll of a negative count", cs(1, 2, -1, 1, "roll", "endchar"))
broken("roll of a fraction", cs(1, 2, 1.5, 1, "roll", "endchar"))
broken("roll by a fraction", cs(1, 2, 2, 0.5, "roll", "endchar"))
broken("division by zero", cs(1, 0, "div", 1, "rmoveto", "endchar"))
broken("root of a negative", cs(-4, "sqrt", "endchar"))
broken("a huge product as a coordinate", cs(32767, 32767, "mul", "dup", "mul", "dup", "mul", "dup", "mul", "dup", "mul", "dup", "mul", "dup", "mul",
                                            0, "rmoveto", "endchar"))
broken("not a number as a coordinate", cs(32767, 32767, "mul", "dup", "mul", "dup", "mul", "dup", "mul", "dup", "mul", "dup", "mul", "dup", "mul",
                                          "dup", "sub", 0, "rmoveto", "endchar"))
broken("an operator Type 2 does not have", cs(b"\x02", "endchar"))
broken("an escaped operator Type 2 does not have", cs(b"\x0c\x02", "endchar"))
broken("an escaped operator cut off", cs(b"\x0c"))
broken("a number cut off", cs(b"\x1c\x00"))
broken("hintmask with no mask bytes", cs(1, 2, "hstem", "hintmask"))
broken("hintmask a byte short", cs(*([1] * 18), "hstem", "hintmask", b"\x80"))
broken("97 stems", cs(*([1] * 48), "hstemhm", *([1] * 48), "hstemhm", *([1] * 48), "hstemhm", *([1] * 48), "hstemhm",
                      *([1] * 2), "hstemhm", "endchar"))
broken("odd stems after the first", cs(1, 2, "hstem", 1, "hstem", "endchar"))
# More points than any outline is read with: a subroutine of curves called over and over.
curves = cs(*([3000, 3000, 3000, -3000, -3000, -3000] * 8), "rrcurveto", "return")
broken("more points than an outline is read with", cs(0, 0, "rmoveto", *([-107, "callgsubr"] * 400), "endchar"), gsubrs=[curves])
broken("points out of reach", cs(0, 0, "rmoveto", *([32767, 0] * 24), "rlineto", *([32767, 0] * 24), "rlineto", "endchar"),
       matrix=["1", 0, 0, "1", 0, 0])

def judge(item):
    i, (name, content, where) = item
    path = save("broken-%d.otf" % i, content)
    started = time.time()
    args = ["--expect", path] + (["1"] if where == "glyph" else [])
    code, out, err = run(args, timeout=20)
    spent = time.time() - started
    if code != 0:
        return name, False, "exit %d %s" % (code, err[-700:])
    words = out.split()
    if where == "open":
        ok = words[0] == "open" and int(words[1]) in REFUSED
    else:
        ok = words[0] == "glyph" and int(words[1]) in REFUSED and words[2] == "0"
        ok = ok and "metrics" in out
    return name, ok, out.strip().replace("\n", " ") + " %.2fs" % spent

with ThreadPoolExecutor(max_workers=4) as pool:
    answers = list(pool.map(judge, enumerate(cases)))
wrong = [a for a in answers if not a[1]]
report("4-1 damaged fonts: %d cases, %d answered differently" % (len(answers), len(wrong)), not wrong)
for name, _, detail in wrong[:20]:
    print("    %s: %s" % (name, detail))

# The work limit ends quickly in the plain build too.
work_case = [c for c in cases if c[0] == "more work than a glyph may take"][0]
path = save("work.otf", work_case[1])
started = time.time()
code, out, err = run(["--expect", path, "1"], binary=tool, timeout=5)
report("4-2 work limit within 1 s", code == 0 and time.time() - started < 1.0, "%.2f s %s" % (time.time() - started, out.strip().replace("\n", " ")))

# The unbroken fonts the damaged ones are made from open and read, so a refusal above is the damage's.
controls = []
for label, extra in (("subroutines", {"subrs": [cs("return")]}), ("CID", {"cid": cid_base}),
                     ("CID format 3", {"cid": {"fds": [(None, sub0)], "select_format": 3, "select": [0, 0]}}), ("plain", {})):
    cff = build_cff([cs("endchar"), SQUARE], **extra)
    path = save("control-%s.otf" % label.replace(" ", "-"), font(cff, 2))
    code, out, err = run(["--expect", path, "1"])
    controls.append((label, code == 0 and out.split()[:4] == ["glyph", "0", "4", "1"], out.strip() + err[-300:]))
report("4-0 the unbroken fonts read", all(ok for _, ok, _ in controls), "; ".join("%s: %s" % (l, d) for l, ok, d in controls if not ok))

# A DICT longer than 64 KiB is refused, so 256 fonts naming one large Private DICT stay quick to open.
def shared_private(size):
    base = {"fds": [(None, ())], "select_format": 3, "select": [0, 0]}
    at = 0
    for _ in range(3):
        fdarray = index([dict_bytes([(18, [size, at])])] * 256)
        cff = build_cff([cs("endchar"), SQUARE], cid=base, patch={"fdarray_index": fdarray})
        at = len(cff)
    return cff + bytes(size)

for label, size, wanted in (("65536 bytes are read", 65536, ["glyph", "0", "4", "1"]),
                            ("65537 bytes are refused", 65537, ["open", str(errno.EINVAL)]),
                            ("4 MiB are refused", 4 << 20, ["open", str(errno.EINVAL)])):
    path = save("private-%d.otf" % size, font(shared_private(size), 2))
    started = time.time()
    code, out, err = run(["--expect", path, "1"], binary=tool, timeout=60)
    spent = time.time() - started
    report("4-2 a Private DICT shared by 256 fonts, %s within 1 s" % label,
           code == 0 and out.split()[:len(wanted)] == wanted and spent < 1.0, "%.2f s %s" % (spent, out.strip().replace("\n", " ")))

# Every length of the CFF table cut.
cid = {"fds": [(["0.001", 0, 0, "0.001", 0, 0], sub0), (None, sub1)], "select_format": 3, "select": [0, 0, 1]}
for label, content in (("plain", draws([cs("endchar"), call0, SQUARE], subrs=sub0)[0]), ("CID", draws([cs("endchar"), body, body], cid=cid)[0])):
    path = save("cut-%s.otf" % label, content)
    code, out, err = run(["--cut", path], timeout=300)
    line = out.strip().splitlines()[-1] if out.strip() else ""
    ok = code == 0 and ", 0 still read, 0 other codes" in line
    report("4-3 cut at every length: %s" % label, ok, line if code == 0 else err[-700:])

# ---- 5 Bytes changed at random.
targets = [all_fonts[0], all_fonts[1], all_fonts[2], all_fonts[-1], all_fonts[-3]]
per = max(1, seeds // len(targets))
def fuzz(item):
    name, content = item
    path = save("fuzz-%s.otf" % name, content)
    code, out, err = run(["--fuzz", path, str(per)], timeout=900)
    return name, code == 0 and "PASS" in out, err[-1500:]
with ThreadPoolExecutor(max_workers=4) as pool:
    answers = list(pool.map(fuzz, targets))
bad = [a for a in answers if not a[1]]
report("5 changed bytes: %d fonts, %d seeds each, %d bad" % (len(targets), per, len(bad)), not bad)
for name, _, detail in bad[:3]:
    print(name, detail)

# ---- 6 Web font files.
otf = all_fonts[0][1]
def packed(flavor):
    f = TTFont(io.BytesIO(otf))
    f.flavor = flavor
    buf = io.BytesIO()
    f.save(buf)
    return buf.getvalue()

tables = base_tables(2, 1000)
tables["CFF2"] = build_cff([cs("endchar"), SQUARE])
cff2 = sfnt(tables)
f = TTFont(io.BytesIO(cff2), recalcBBoxes=False, recalcTimestamp=False)
f.flavor = "woff2"
buf = io.BytesIO()
f.save(buf)
files = [("raw OTTO", otf, True), ("WOFF 1.0", packed("woff"), True), ("WOFF 2.0", packed("woff2"), True),
         ("raw CFF2", cff2, False), ("WOFF 2.0 CFF2", buf.getvalue(), False)]
for label, content, readable in files:
    path = save("file-%s" % label.replace(" ", "-"), content)
    code, out, err = run(["--file", path])
    words = out.split()
    if readable:
        ok = code == 0 and "font_file 0" in out and "open 0" in out and "errors 0" in out and "points 0 " not in out
    else:
        ok = code == 0 and ("font_file %d" % errno.ENOTSUP in out or "open %d" % errno.ENOTSUP in out)
    report("6 %s" % label, ok, out.strip().replace("\n", " ") if code == 0 else err[-600:])

sys.exit(1 if failed else 0)
PY
if [ "$fail" -eq 0 ]; then
	echo "libtruetype-cff-host-test: PASS"
else
	echo "libtruetype-cff-host-test: FAIL"
	exit 1
fi
