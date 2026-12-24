#!/bin/sh
# Builds and runs tests/libtruetype-variation-host-test.c against libtruetype's variable fonts.  The fonts are made
# here.  The expected outlines and advances are those of fontTools' instancer (a static instance of each font), used
# only as the oracle; the HVAR cases that differ from gvar, the clamps and the refusals are derived by hand from the
# OpenType specification.
#
#   sh tests/libtruetype-variation-host-test.sh [WORKDIR]
#
# 1. The builds: -std=c11 -O2 -Wall -Wextra -Werror, and AddressSanitizer with UndefinedBehaviorSanitizer.
# 2. Instances: two axes, intermediate and corner regions, partial point numbers (inferred deltas), composites
#    (offsets, a scale, matched points, nesting), a moved left side, no HVAR, HVAR, avar, long gvar offsets.
# 3. The default instance, the clamps, the order the axes are set in, and the counts and ENOSPC.
# 4. HVAR by hand: implicit indices, delta set index maps of formats 0 and 1, long words, no variation.
# 5. The answers for a missing axis, a static font, CFF outlines and a value that is not a number.
# 6. fvar, avar, gvar and HVAR cut at every length and changed at random (SEEDS, 1000 by default), and a font
#    whose work is large, deltas stacked on one point and glyphs and curves scaled past an int: no sanitizer
#    report.
#
# WORKDIR defaults to build/tmp/variation-host and is reused.  The last line is `libtruetype-variation-host-test: PASS`
# or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/variation-host}
PY=${PYTHON:-/usr/bin/python3}
CC=${CC:-cc}
SEEDS=${SEEDS:-1000}
export ZEDBSD_DIRECT_PYTHON=1
mkdir -p "$WORK/inc" "$WORK/data"
ln -sfn "$ROOT/include/libc/truetype" "$WORK/inc/truetype"
d=$ROOT/userland/desktop/libtruetype
SOURCES="$ROOT/tests/libtruetype-variation-host-test.c
	$d/face.c $d/cmap.c $d/outline.c $d/render.c $d/glyph.c $d/design.c $d/contour.c $d/color.c
	$d/companion.c $d/cff.c $d/variation.c"
INCLUDES="-I $WORK/inc -I $ROOT -I $d"

# 1. The builds.
$CC -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror $INCLUDES $SOURCES -lm -o "$WORK/t" || exit 2
$CC -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all $INCLUDES $SOURCES -lm -o "$WORK/t-asan" || exit 2
echo "ok   1 builds (both warning free)"

fail=0
"$PY" -I - "$WORK" "$SEEDS" <<'PY' || fail=1
import errno, io, math, os, struct, subprocess, sys, time
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.t2CharStringPen import T2CharStringPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont, newTable
from fontTools.ttLib.tables._g_l_y_f import Glyph, GlyphComponent, GlyphCoordinates
from fontTools.ttLib.tables.DefaultTable import DefaultTable
from fontTools.ttLib.tables.TupleVariation import TupleVariation
from fontTools.varLib import instancer
from fontTools.varLib.hvar import add_HVAR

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

def run(args, binary=tool_asan, timeout=300):
    """Runs the driver; returns (returncode, stdout, stderr); a timeout is returncode -999."""
    try:
        r = subprocess.run([binary] + args, capture_output=True, text=True, env=env, timeout=timeout)
    except subprocess.TimeoutExpired:
        return -999, "", "timeout"
    return r.returncode, r.stdout, r.stderr

def path_of(name):
    return os.path.join(data_dir, name)

# ---- The test font.
UPEM = 1000
ORDER = [".notdef", "space", "box", "partial", "comp", "compscale", "compalign", "shift", "nest"]
ADVANCES = {".notdef": 500, "space": 300, "box": 500, "partial": 700, "comp": 1200, "compscale": 400,
            "compalign": 1100, "shift": 600, "nest": 1800}

def polygon(*contours):
    """A simple glyph of contours of (x, y, on) points."""
    pen = TTGlyphPen(None)
    for contour in contours:
        pen.moveTo(contour[0][:2])
        pending = []
        for x, y, on in contour[1:]:
            if on:
                if pending:
                    pen.qCurveTo(*pending, (x, y))
                    pending = []
                else:
                    pen.lineTo((x, y))
            else:
                pending.append((x, y))
        if pending:
            pen.qCurveTo(*pending, contour[0][:2])
        pen.closePath()
    return pen.glyph()

def component(name, x=None, y=None, transform=None, first=None, second=None):
    c = GlyphComponent()
    c.glyphName = name
    c.flags = 0
    if x is None:
        c.firstPt, c.secondPt = first, second
    else:
        c.x, c.y = x, y
        c.flags |= 0x0002 | 0x0004
    if transform is not None:
        c.transform = transform
    return c

def composite(*components):
    g = Glyph()
    g.numberOfContours = -1
    g.components = list(components)
    return g

def square(x0, y0, x1, y1):
    return [(x0, y0, 1), (x0, y1, 1), (x1, y1, 1), (x1, y0, 1)]

def base_glyphs():
    box = polygon(square(50, 0, 450, 700),
                  [(150, 200, 1), (250, 360, 0), (350, 200, 1), (250, 100, 0)])
    partial = polygon([(0, 0, 1), (0, 300, 1), (0, 600, 1), (300, 600, 1), (600, 600, 1), (600, 300, 1),
                       (600, 0, 1), (300, 0, 1)], square(100, 100, 200, 200))
    glyphs = {
        ".notdef": TTGlyphPen(None).glyph(),
        "space": TTGlyphPen(None).glyph(),
        "box": box,
        "partial": partial,
        "shift": polygon(square(100, 0, 500, 500)),
    }
    glyphs["comp"] = composite(component("box", 60, 40), component("partial", 500, 0))
    glyphs["compscale"] = composite(component("box", 100, 100, transform=[[0.5, 0], [0, 0.5]]))
    glyphs["compalign"] = composite(component("box", 0, 0), component("partial", first=2, second=0))
    glyphs["nest"] = composite(component("comp", 0, 0), component("shift", 1200, 0))
    return glyphs

N = None

def tv(axes, deltas):
    return TupleVariation(axes, deltas)

def phantom(pp1=(0, 0), pp2=(0, 0)):
    return [pp1, pp2, (0, 0), (0, 0)]

def variations():
    up = {"wght": (0.0, 1.0, 1.0)}
    down = {"wght": (-1.0, -1.0, 0.0)}
    wide = {"wdth": (0.0, 1.0, 1.0)}
    corner = {"wght": (0.0, 1.0, 1.0), "wdth": (0.0, 1.0, 1.0)}
    mid = {"wght": (0.0, 0.6, 1.0)}
    wmid = {"wdth": (0.2, 0.6, 1.0)}
    v = {}
    v["space"] = [tv(up, phantom(pp2=(40, 0)))]
    v["box"] = [
        tv(up, [(-40, 0), (-40, 20), (40, 20), (40, 0), (-20, 0), (0, 40), (20, 0), (0, -20)] + phantom(pp2=(100, 0))),
        tv(down, [(20, 0), (20, -20), (-20, -20), (-20, 0), (0, 0), (0, -20), (0, 0), (0, 20)] + phantom(pp2=(-60, 0))),
        tv(wide, [(0, 0), (0, 0), (200, 0), (200, 0), (100, 0), (100, 0), (100, 0), (100, 0)] + phantom(pp2=(200, 0))),
        tv(corner, [(0, 0), (0, 40), (40, 40), (40, 0), (0, 0), (0, 0), (0, 0), (0, 0)] + phantom(pp2=(40, 0))),
        tv(mid, [(0, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 200), (0, 0), (0, 0)] + phantom()),
    ]
    v["partial"] = [
        tv(up, [(-20, 0), N, (-60, 20), N, (40, 20), N, (40, 0), N, N, N, N, N] + phantom(pp2=(80, 0))),
        tv(down, [N, (20, 0), N, N, N, (-20, 40), N, N, (20, 40), N, N, N] + phantom(pp2=(-40, 0))),
        tv(wmid, [N, N, N, (100, 60), N, N, N, N, N, N, N, N] + phantom()),
    ]
    v["comp"] = [
        tv(up, [(40, 20), (120, 0)] + phantom(pp2=(160, 0))),
        tv(wide, [N, (200, 0)] + phantom(pp2=(200, 0))),
    ]
    v["compscale"] = [tv(up, [(20, 40)] + phantom(pp2=(40, 0)))]
    v["compalign"] = [tv(up, [(20, 0), (100, 100)] + phantom(pp2=(20, 0)))]
    v["shift"] = [
        tv(up, [(40, 0), (40, 0), (60, 0), (60, 0)] + phantom(pp1=(40, 0), pp2=(100, 0))),
        tv(down, [(0, 0), (0, 0), (0, 0), (0, 0)] + phantom(pp1=(-20, 0), pp2=(-20, 0))),
    ]
    v["nest"] = [tv(up, [(20, 0), (40, 0)] + phantom(pp2=(60, 0)))]
    return v

AXES = [("wght", 100, 400, 900, "Weight"), ("wdth", 50, 100, 200, "Width")]

def build(with_variation=True, avar=False, hvar=False, name="var.ttf"):
    glyphs = base_glyphs()
    builder = FontBuilder(UPEM, isTTF=True)
    builder.setupGlyphOrder(ORDER)
    builder.setupCharacterMap({32: "space", 97: "box", 98: "partial", 99: "comp"})
    builder.setupGlyf(glyphs)
    metrics = {}
    for n in ORDER:
        g = builder.font["glyf"][n]
        g.recalcBounds(builder.font["glyf"])
        metrics[n] = (ADVANCES[n], getattr(g, "xMin", 0))
    builder.setupHorizontalMetrics(metrics)
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Vary", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    if with_variation:
        builder.setupFvar([(tag, lo, d, hi, label) for tag, lo, d, hi, label in AXES], [])
        builder.setupGvar(variations())
    font = builder.font
    if avar:
        table = newTable("avar")
        # Mappings at which the oracle's rounding of points and offsets is exact: 500 to 0.5, 700 to 0.75, 250 to -0.25.
        table.segments = {"wght": {-1.0: -1.0, -0.5: -0.25, 0.0: 0.0, 0.2: 0.5, 0.6: 0.75, 1.0: 1.0},
                          "wdth": {-1.0: -1.0, 0.0: 0.0, 1.0: 1.0}}
        font["avar"] = table
    if hvar:
        add_HVAR(font)
    path = path_of(name)
    font.save(path)
    return path

def long_offsets(source, name):
    """The same font with gvar's offsets in their 32-bit form."""
    font = TTFont(source)
    gvar = font.reader["gvar"]
    head = struct.unpack_from(">HHHHIHHI", gvar, 0)
    major, minor, axes, shared_count, shared_offset, glyphs, flags, data_offset = head
    assert flags & 1 == 0
    offsets = [2 * v for v in struct.unpack_from(">%dH" % (glyphs + 1), gvar, 20)]
    shared = gvar[shared_offset:shared_offset + shared_count * axes * 2]
    data = gvar[data_offset:]
    new_shared = 20 + 4 * (glyphs + 1)
    new_data = new_shared + len(shared)
    table = struct.pack(">HHHHIHHI", major, minor, axes, shared_count, new_shared, glyphs, 1, new_data)
    table += struct.pack(">%dI" % (glyphs + 1), *offsets) + shared + data
    raw = DefaultTable("gvar")
    raw.data = table
    font["gvar"] = raw
    path = path_of(name)
    font.save(path)
    return path

# ---- Reading what the driver prints.
def parse(text):
    glyphs = {}
    cur = None
    for line in text.splitlines():
        f = line.split()
        if not f:
            continue
        if f[0] == "glyph":
            cur = {"error": int(f[2]), "npoints": int(f[3]), "ncontours": int(f[4]), "advance": int(f[5]),
                   "box": tuple(int(v) for v in f[6:10]), "points": [], "ends": []}
            glyphs[int(f[1])] = cur
        elif f[0] == "p":
            cur["points"].append((float(f[1]), float(f[2]), int(f[3])))
        elif f[0] == "end":
            cur["ends"].append(len(cur["points"]) - 1)
        elif f[0] == "pixel":
            glyphs[int(f[1])]["pixel"] = tuple(int(v) for v in f[2:8])
        elif f[0] == "render":
            glyphs[int(f[1])]["render"] = int(f[2])
    return glyphs

def glyphs_of(font_path, settings, binary=tool_asan):
    code, out, err = run(["--glyphs", font_path] + settings, binary)
    if code != 0:
        raise RuntimeError("driver %d: %s" % (code, err[-2000:]))
    return parse(out), out

def expected(font_path, location):
    """fontTools' static instance: each glyph's points (moved by its left side), ends, flags and advance."""
    font = instancer.instantiateVariableFont(TTFont(font_path), location)
    buf = io.BytesIO()
    font.save(buf)
    buf.seek(0)
    font = TTFont(buf)
    glyf = font["glyf"]
    result = {}
    for i, n in enumerate(ORDER):
        g = glyf[n]
        width, lsb = font["hmtx"][n]
        if g.numberOfContours == 0:
            result[i] = {"points": [], "ends": [], "advance": width}
            continue
        coords, ends, flags = g.getCoordinates(glyf)
        shift = g.xMin - lsb
        points = [(x - shift, y, flags[k] & 1) for k, (x, y) in enumerate(coords)]
        result[i] = {"points": points, "ends": list(ends), "advance": width}
    return result

def compare(got, want):
    """Differences between a driver's glyphs and the expected ones."""
    bad = []
    for i, n in enumerate(ORDER):
        g, w = got.get(i), want[i]
        if g is None or g["error"] != 0:
            bad.append("%s: %r" % (n, g and g["error"]))
            continue
        if g["advance"] != w["advance"]:
            bad.append("%s advance %d != %d" % (n, g["advance"], w["advance"]))
        if len(g["points"]) != len(w["points"]) or g["ends"] != w["ends"]:
            bad.append("%s points %d/%d ends %r %r" % (n, len(g["points"]), len(w["points"]), g["ends"], w["ends"]))
            continue
        worst = 0.0
        for a, b in zip(g["points"], w["points"]):
            if a[2] != b[2]:
                bad.append("%s flags" % n)
            worst = max(worst, abs(a[0] - b[0]), abs(a[1] - b[1]))
        if worst > 0.51:
            bad.append("%s off by %.3f" % (n, worst))
        pix = g.get("pixel")
        if pix is None or pix[0] != 0 or pix[1] != w["advance"]:
            bad.append("%s pixel %r" % (n, pix))
            continue
        if w["points"]:
            xs = [p[0] for p in w["points"]]
            ys = [p[1] for p in w["points"]]
            # The pixel box at 1000 pixels per em, where a unit is a pixel: within the rounding of the outline's box.
            if (abs(pix[4] - math.floor(min(xs))) > 1 or abs(pix[5] - math.ceil(max(ys))) > 1
                    or abs(pix[2] - (math.ceil(max(xs)) - math.floor(min(xs)))) > 2):
                bad.append("%s pixel box %r" % (n, pix))
    return bad

# Instances whose deltas the oracle's integer rounding keeps within a fraction of a unit.
LOCATIONS = [(100, 100), (400, 100), (900, 100), (500, 100), (700, 100), (700, 150), (900, 200), (250, 50),
             (400, 200), (700, 130)]

def settings_of(wght, wdth):
    return ["wght=%s" % wght, "wdth=%s" % wdth]

# ---- 2. Instances.
plain = build(name="plain.ttf")
hvar = build(hvar=True, name="hvar.ttf")
avar = build(avar=True, name="avar.ttf")
longs = long_offsets(plain, "long.ttf")
for label, source in (("no HVAR", plain), ("HVAR", hvar), ("avar", avar), ("long offsets", longs)):
    bad = []
    for wght, wdth in LOCATIONS:
        got, _ = glyphs_of(source, settings_of(wght, wdth))
        oracle = source if source != longs else plain
        for line in compare(got, expected(oracle, {"wght": wght, "wdth": wdth})):
            bad.append("(%d,%d) %s" % (wght, wdth, line))
    report("2 instances, %s (%d locations)" % (label, len(LOCATIONS)), not bad, "; ".join(bad[:6]))
assert "HVAR" in TTFont(hvar)

# ---- 3. The default, the clamps, the order, the contract.
_, none = glyphs_of(plain, [])
_, default = glyphs_of(plain, ["wght=400", "wdth=100"])
_, back = glyphs_of(plain, ["wght=900", "wght=400"])
strip = lambda text: [l for l in text.splitlines() if not l.startswith("set ")]
report("3 the default instance reads as opened", strip(none) == strip(default) == strip(back))
_, high = glyphs_of(plain, ["wght=2000"])
_, top = glyphs_of(plain, ["wght=900"])
_, low = glyphs_of(plain, ["wght=-50"])
_, bottom = glyphs_of(plain, ["wght=100"])
report("3 values are clamped to the range", strip(high) == strip(top) and strip(low) == strip(bottom) and strip(top) != strip(none))
_, a = glyphs_of(plain, ["wght=700", "wdth=150"])
_, b = glyphs_of(plain, ["wdth=150", "wght=700"])
report("3 the order of the axes does not matter", strip(a) == strip(b))
code, out, err = run(["--contract", plain, "wght=700", "wdth=150"])
report("3 counts and ENOSPC", code == 0 and "0 bad" in out, out.strip() + err[-500:])

# ---- 4. HVAR by hand.
def norm(value, lo, d, hi):
    """The specification's normalization in 16.16, then 2.14."""
    v = int(math.floor(min(max(value, lo), hi) * 65536 + 0.5))
    lo, d, hi = lo * 65536, d * 65536, hi * 65536
    if v < d:
        n = -(((d - v) * 65536 + (d - lo) // 2) // (d - lo))
    elif v > d:
        n = ((v - d) * 65536 + (hi - d) // 2) // (hi - d)
    else:
        n = 0
    return (n + 2) >> 2

def scalar(region, coords):
    """A region's share: region is a (start, peak, end) of each axis, in 1/16384."""
    s = 1.0
    for (start, peak, end), v in zip(region, coords):
        if peak == 0:
            continue
        if v < start or v > end:
            return 0.0
        if v == peak:
            continue
        s *= (v - start) / (peak - start) if v < peak else (end - v) / (end - peak)
    return s

ONE = 16384
REGIONS = [[(0, ONE, ONE), (0, 0, 0)], [(-ONE, -ONE, 0), (0, 0, 0)], [(0, 9830, ONE), (0, 0, 0)],
           [(0, 0, 0), (0, ONE, ONE)]]
# Outer 0: two int16 and two int8 per row; outer 1: one int32 and one int16 per row (LONG_WORDS), regions 0 and 3.
DATA0 = [[0, 0, 0, 0], [300, -300, 100, -100], [1000, -200, 90, 80], [-5000, 0, 0, 0], [32000, 4000, -128, 127],
         [200, 30, 1, -1], [10, 20, 30, 40], [-8, -9, 7, 6], [500, 400, 100, 90]]
DATA1 = [[70000, -3], [-20, 500]]

def store():
    axes = 2
    region_list = struct.pack(">HH", axes, len(REGIONS))
    for region in REGIONS:
        for start, peak, end in region:
            region_list += struct.pack(">hhh", start, peak, end)
    vd0 = struct.pack(">HHH", len(DATA0), 2, 4) + struct.pack(">4H", 0, 1, 2, 3)
    for row in DATA0:
        vd0 += struct.pack(">hhbb", *row)
    vd1 = struct.pack(">HHH", len(DATA1), 0x8000 | 1, 2) + struct.pack(">2H", 0, 3)
    for row in DATA1:
        vd1 += struct.pack(">ih", *row)
    head = 8 + 4 * 2
    offsets = [head + len(region_list), head + len(region_list) + len(vd0)]
    return struct.pack(">HIH2I", 1, head, 2, *offsets) + region_list + vd0 + vd1

def delta_map(fmt, size, bits, entries):
    ef = ((size - 1) << 4) | (bits - 1)
    out = struct.pack(">BBH", 0, ef, len(entries)) if fmt == 0 else struct.pack(">BBI", 1, ef, len(entries))
    for outer, inner in entries:
        out += ((outer << bits) | inner).to_bytes(size, "big")
    return out

def hvar_table(mapping):
    s = store()
    map_offset = 20 + len(s) if mapping else 0
    return struct.pack(">HHIIII", 1, 0, 20, map_offset, 0, 0) + s + (mapping or b"")

def with_hvar(mapping, name):
    font = TTFont(plain)
    raw = DefaultTable("HVAR")
    raw.data = hvar_table(mapping)
    font["HVAR"] = raw
    path = path_of(name)
    font.save(path)
    return path

def hvar_expect(glyph, entry, coords):
    outer, inner = entry
    if (outer, inner) == (0xffff, 0xffff):
        delta = 0.0
    elif outer == 0 and inner < len(DATA0):
        delta = sum(scalar(REGIONS[r], coords) * v for r, v in zip([0, 1, 2, 3], DATA0[inner]))
    elif outer == 1 and inner < len(DATA1):
        delta = sum(scalar(REGIONS[r], coords) * v for r, v in zip([0, 3], DATA1[inner]))
    else:
        delta = 0.0
    delta = max(-65535.0, min(65535.0, delta))
    return max(0, ADVANCES[ORDER[glyph]] + math.floor(delta + 0.5))

maps = [
    ("implicit", None, [(0, g) for g in range(len(ORDER))]),
    ("format 0", delta_map(0, 2, 4, [(0, 1), (0, 2), (1, 0), (0, 4), (1, 1)]),
     [(0, 1), (0, 2), (1, 0), (0, 4)] + [(1, 1)] * 5),
    ("format 1 3-byte", delta_map(1, 3, 5, [(0, 3), (1, 0), (0, 20), (2, 0), (0, 8), (0, 2), (1, 1), (0, 5), (0, 6)]),
     [(0, 3), (1, 0), (0, 20), (2, 0), (0, 8), (0, 2), (1, 1), (0, 5), (0, 6)]),
    ("4-byte with no variation", delta_map(0, 4, 16, [(0xffff, 0xffff), (0, 1), (0, 2), (0, 3), (1, 0), (0, 5),
                                                      (0, 6), (0, 7), (0, 8)]),
     [(0xffff, 0xffff), (0, 1), (0, 2), (0, 3), (1, 0), (0, 5), (0, 6), (0, 7), (0, 8)]),
    ("1-byte", delta_map(0, 1, 4, [(0, 2), (1, 0)]), [(0, 2)] + [(1, 0)] * 8),
]
for label, mapping, entries in maps:
    path = with_hvar(mapping, "hand.ttf")
    bad = []
    for wght, wdth in ((900, 100), (500, 150), (100, 50), (700, 200), (650, 120)):
        coords = [norm(wght, 100, 400, 900), norm(wdth, 50, 100, 200)]
        got, _ = glyphs_of(path, settings_of(wght, wdth))
        for g in range(len(ORDER)):
            want = hvar_expect(g, entries[g], coords)
            if got[g]["advance"] != want or got[g]["pixel"][1] != want:
                bad.append("(%d,%d) %s %d/%d != %d" % (wght, wdth, ORDER[g], got[g]["advance"], got[g]["pixel"][1], want))
    report("4 HVAR %s" % label, not bad, "; ".join(bad[:5]))

# ---- 5. The answers.
code, out, err = run(["--axis", plain, "wght"])
report("5 the axis is found", out.strip() == "axis 0 100.0000 400.0000 900.0000", out.strip())
code, out, err = run(["--axis", plain, "opsz"])
report("5 a missing axis", out.startswith("axis %d " % errno.ENOENT), out.strip())
static = build(with_variation=False, name="static.ttf")
code, out, err = run(["--axis", static, "wght"])
report("5 a static font has no axis", out.startswith("axis %d " % errno.ENOENT), out.strip())
code, out, err = run(["--set", static, "wght", "700"])
report("5 a static font cannot be set", out.strip() == "set %d" % errno.ENOENT, out.strip())
code, out, err = run(["--set", plain, "wght", "nan"])
report("5 a value that is not a number", out.strip() == "set %d" % errno.EINVAL, out.strip())

def build_cff():
    builder = FontBuilder(UPEM, isTTF=False)
    builder.setupGlyphOrder([".notdef"])
    builder.setupCharacterMap({})
    pen = T2CharStringPen(500, None)
    builder.setupCFF("Vary", {}, {".notdef": pen.getCharString()}, {})
    builder.setupHorizontalMetrics({".notdef": (500, 0)})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Vary", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    builder.setupFvar([(tag, lo, d, hi, label) for tag, lo, d, hi, label in AXES], [])
    path = path_of("cff.otf")
    builder.font.save(path)
    return path

code, out, err = run(["--set", build_cff(), "wght", "700"])
report("5 CFF outlines are not varied", out.strip() == "set %d" % errno.ENOTSUP, out.strip())

# ---- 6. Damaged fonts.
def sfnt(tables, last):
    """A font file with the named table at its very end."""
    tags = sorted(tables)
    place = 12 + 16 * len(tags)
    places, body = {}, b""
    for tag in [t for t in tags if t != last] + [last]:
        places[tag] = place + len(body)
        body += tables[tag]
        if tag != last:
            body += b"\0" * (-len(tables[tag]) % 4)
    head = struct.pack(">IHHHH", 0x00010000, len(tags), 0, 0, 0)
    for tag in tags:
        head += struct.pack(">4sIII", tag.encode(), 0, places[tag], len(tables[tag]))
    return head + body

full = build(avar=True, hvar=True, name="full.ttf")
reader = TTFont(full).reader
tables = {tag: reader[tag] for tag in reader.keys()}
hand_tables = dict(tables, HVAR=hvar_table(maps[2][1]))
for tag in ("fvar", "avar", "gvar", "HVAR"):
    source = hand_tables if tag == "HVAR" else tables
    path = path_of("last-%s.ttf" % tag)
    open(path, "wb").write(sfnt(source, tag))
    code, out, err = run(["--cut", path, tag, "wght=700", "wdth=150"])
    report("6 %s cut at every length" % tag, code == 0 and "PASS" in out, (out + err)[-600:])
    code, out, err = run(["--fuzz", path, tag, str(seeds), "wght=700", "wdth=150"], timeout=900)
    report("6 %s changed at random" % tag, code == 0 and "PASS" in out, (out + err)[-600:])

# Without HVAR the advances come from gvar: damage it there too.
path = path_of("last-gvar-nohvar.ttf")
reader = TTFont(plain).reader
open(path, "wb").write(sfnt({tag: reader[tag] for tag in reader.keys()}, "gvar"))
code, out, err = run(["--fuzz", path, "gvar", str(seeds), "wght=900", "wdth=200"], timeout=900)
report("6 gvar without HVAR changed at random", code == 0 and "PASS" in out, (out + err)[-600:])

# An fvar that claims far more axes than a font has, and a gvar of a heavy glyph named many times over.
patched = dict(tables)
fvar = bytearray(patched["fvar"])
struct.pack_into(">H", fvar, 8, 0xffff)
patched["fvar"] = bytes(fvar)
path = path_of("axes.ttf")
open(path, "wb").write(sfnt(patched, "fvar"))
code, out, err = run(["--set", path, "wght", "700"])
report("6 an fvar of 65535 axes is not variable", out.strip() == "set %d" % errno.ENOENT, out.strip() + err[-300:])

def heavy():
    big = polygon([(k % 50 * 10, k // 50 * 10, 1) for k in range(3000)])
    glyphs = {".notdef": TTGlyphPen(None).glyph(), "big": big,
              "many": composite(*[component("big", k, 0) for k in range(20)])}
    builder = FontBuilder(UPEM, isTTF=True)
    builder.setupGlyphOrder([".notdef", "big", "many"])
    builder.setupCharacterMap({97: "big"})
    builder.setupGlyf(glyphs)
    builder.setupHorizontalMetrics({n: (500, 0) for n in [".notdef", "big", "many"]})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Heavy", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    builder.setupFvar([("wght", 100, 400, 900, "Weight")], [])
    deltas = [(1, 1)] * 3000 + phantom()
    builder.setupGvar({"big": [tv({"wght": (0.0, 1.0, 1.0)}, deltas) for _ in range(800)]})
    path = path_of("heavy.ttf")
    builder.font.save(path)
    return path

# A font written table by table: glyf entries and gvar data a font tool would not make.
def raw_font(name, entries, variation):
    order = [".notdef"] + ["g%d" % i for i in range(1, len(entries))]
    builder = FontBuilder(UPEM, isTTF=True)
    builder.setupGlyphOrder(order)
    builder.setupCharacterMap({97: "g1"})
    builder.setupGlyf({n: TTGlyphPen(None).glyph() for n in order})
    builder.setupHorizontalMetrics({n: (500, 0) for n in order})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Raw", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    builder.setupFvar([("wght", 100, 400, 900, "Weight")], [])
    path = path_of(name)
    builder.font.save(path)
    saved = TTFont(path).reader
    raw = {tag: saved[tag] for tag in saved.keys()}
    body, places = b"", [0]
    for entry in entries:
        body += entry + b"\0" * (-len(entry) % 4)
        places.append(len(body))
    raw["glyf"] = body
    raw["loca"] = struct.pack(">%dI" % len(places), *places)
    head = bytearray(raw["head"])
    head[50:52] = b"\0\1"
    raw["head"] = bytes(head)
    data, offsets = b"", [0]
    for i in range(len(entries)):
        data += variation.get(i, b"")
        offsets.append(len(data))
    shared = struct.pack(">h", ONE)
    start = 20 + 4 * len(offsets)
    raw["gvar"] = (struct.pack(">HHHHIHHI", 1, 0, 1, 1, start, len(entries), 1, start + len(shared))
                   + struct.pack(">%dI" % len(offsets), *offsets) + shared + data)
    open(path, "wb").write(sfnt(raw, "gvar"))
    return path

def raw_simple(points, step):
    """One contour of on-curve points, each step units right of the one before (the first at step)."""
    out = struct.pack(">hhhhh", 1, 0, 0, 0, 0) + struct.pack(">HH", points - 1, 0)
    left = points
    while left > 0:
        run_length = min(left, 256)
        out += bytes([0x01 | 0x08 | 0x20, run_length - 1])
        left -= run_length
    return out + struct.pack(">h", step) * points

def raw_composite(glyph, scale=None):
    """One component at offset 0, with an optional uniform scale in 1/16384."""
    flags = 0x0003 | (0x0008 if scale is not None else 0)
    out = struct.pack(">hhhhh", -1, 0, 0, 0, 0) + struct.pack(">HHhh", flags, glyph, 0, 0)
    if scale is not None:
        out += struct.pack(">h", scale)
    return out

def packed_runs(count, control, value):
    out = b""
    while count:
        run_length = min(count, 64)
        out += bytes([control | (run_length - 1)]) + value * run_length
        count -= run_length
    return out

def stacked():
    """Four tuples that each name point 0 30000 times with the largest delta: far past an int when summed."""
    count = 30000
    numbers = struct.pack(">H", 0x8000 | count)
    left = count
    while left:
        run_length = min(left, 128)
        numbers += bytes([run_length - 1]) + b"\0" * run_length
        left -= run_length
    deltas = packed_runs(count, 0x40, struct.pack(">h", 32767)) + packed_runs(count, 0x80, b"")
    header = 4 + 4 * 4
    data = struct.pack(">HH", 0x8000 | 4, header) + struct.pack(">HH", len(deltas), 0) * 4 + numbers + deltas * 4
    return raw_font("stacked.ttf", [b"", raw_simple(4, 10), raw_composite(1)], {1: data})

# Stacked deltas are held to 65535 units a point: the four points of one contour all move as the one named does.
got, _ = glyphs_of(stacked(), ["wght=900"])
bad = []
for g in (1, 2):
    xs = [p[0] for p in got[g]["points"]]
    if got[g]["error"] != 0 or xs != [10.0 + 65535, 20.0 + 65535, 30.0 + 65535, 40.0 + 65535]:
        bad.append("glyph %d %d %r" % (g, got[g]["error"], xs))
    if got[g]["box"] != (65545, 0, 65575, 0):
        bad.append("glyph %d box %r" % (g, got[g]["box"]))
report("6 stacked deltas are clamped", not bad, "; ".join(bad))

# Composites scaled by almost two, five deep: the points pass 2^30, the box stops short of it and no pixel box is made.
TWICE = 32767
chain = [b"", raw_simple(4096, 32767)] + [raw_composite(k, TWICE) for k in range(1, 6)]
got, _ = glyphs_of(raw_font("scaled.ttf", chain, {}), ["wght=900"])
bad = []
for g in (5, 6):
    if got[g]["error"] != 0 or got[g]["box"][2] != 1073741760:
        bad.append("glyph %d %d box %r" % (g, got[g]["error"], got[g]["box"]))
    if got[g]["pixel"][0] == 0:
        bad.append("glyph %d pixel %r" % (g, got[g]["pixel"]))
report("6 a box past an int is held, and its pixels refused", not bad, "; ".join(bad))

def raw_curve():
    """4095 on-curve points climbing by the largest step, then one off-curve point where the last one is."""
    points = 4096
    out = struct.pack(">hhhhh", 1, 0, 0, 0, 0) + struct.pack(">HH", points - 1, 0)
    out += bytes([0x01]) * (points - 1) + bytes([0x00])
    steps = struct.pack(">h", 32767) * (points - 1) + struct.pack(">h", 0)
    return out + steps + steps

# A curve scaled so far that its distance from the chord is past an unsigned: the pixels are refused, not computed.
curve = [b"", raw_curve()] + [raw_composite(k, TWICE) for k in range(1, 8)]
got, _ = glyphs_of(raw_font("curve.ttf", curve, {}), [])
report("6 a curve past an unsigned is bounded", got[8]["error"] == 0 and got[8]["pixel"][0] != 0, repr(got[8]["pixel"]))

started = time.time()
path = heavy()
built = time.time()
code, out, err = run(["--glyphs", path, "wght=900"], binary=tool, timeout=120)
elapsed = time.time() - built
report("6 heavy work is bounded", code == 0 and elapsed < 20.0, "%.1f s %s" % (elapsed, err[-300:]))

sys.exit(1 if failed else 0)
PY

if [ $fail -eq 0 ]; then
	echo "libtruetype-variation-host-test: PASS"
else
	echo "libtruetype-variation-host-test: FAIL"
	exit 1
fi
