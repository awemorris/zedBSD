#!/bin/sh
# Builds and runs tests/libwoff-host-test.c against libwoff's WOFF 2.0 reader and checks it against fontTools
# (the oracle; its output is never the source of an expected value of the damaged files).
#
#   sh tests/libwoff-host-test.sh [WORKDIR]
#
# 1. The builds: -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror, and AddressSanitizer with UndefinedBehaviorSanitizer.
# 2. Correctness: the fonts of the tree, each made into a WOFF2 file by fontTools with the transforms {glyf,loca},
#    {glyf,loca,hmtx} and none, and the WOFF2 files named by WOFF2_EXTRA, decode to an sfnt whose records are in
#    order and whose checksums are right, whose tables other than glyf, loca and hmtx are the oracle's bytes, and
#    whose glyphs and metrics are those of fontTools' own reading of the WOFF2 file.
# 3. Damaged files: cut files, wrong header fields, and streams changed in the way the reader refuses.
# 4. (sanitizer build) Cut files, files with bits flipped, and files whose decompressed stream was changed and
#    compressed again (SEEDS of each, 3000 by default) end in 0, EINVAL or ENOTSUP and in no sanitizer report.
# 5. The time of a decoding of a 3.9 MB font (for the record).
#
# WORKDIR defaults to build/tmp/woff-host and is reused.  WOFF2_EXTRA is a list of WOFF2 files and directories of
# them (a place that is not there is skipped).  The last line is `libwoff-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/woff-host}
PY=${PYTHON:-/usr/bin/python3}
CC=${CC:-cc}
SEEDS=${SEEDS:-3000}
WOFF2_EXTRA=${WOFF2_EXTRA:-}
export ZEDBSD_DIRECT_PYTHON=1
mkdir -p "$WORK/inc" "$WORK/data"
ln -sfn "$ROOT/include/libc/brotli" "$WORK/inc/brotli"
ln -sfn "$ROOT/include/libc/woff" "$WORK/inc/woff"
BROTLI=$ROOT/userland/desktop/libbrotli
SOURCES="$ROOT/tests/libwoff-host-test.c $ROOT/userland/desktop/libwoff/woff2.c $BROTLI/brotli.c $BROTLI/dictionary.c $BROTLI/decode.c"
INCLUDES="-I $WORK/inc -I $BROTLI"

# 1. The builds.
$CC -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $INCLUDES $SOURCES -o "$WORK/t" || exit 2
$CC -std=c11 -O1 -g -Wall -Wextra -Wpedantic -fsanitize=address,undefined -fno-sanitize-recover=all $INCLUDES $SOURCES -o "$WORK/t-asan" || exit 2
echo "ok   1 builds (both warning free)"

fail=0
"$PY" -I - "$ROOT" "$WORK" "$SEEDS" "$WOFF2_EXTRA" <<'PY' || fail=1
import brotli, errno, glob, os, random, struct, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from fontTools.ttLib import TTFont
from fontTools.ttLib.woff2 import WOFF2FlavorData

root, work, seeds, extra = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4].split()
data_dir = os.path.join(work, "data")
tool = os.path.join(work, "t")
tool_asan = os.path.join(work, "t-asan")
failed = []

def report(name, ok, detail=""):
    print("%s %s%s" % ("ok  " if ok else "FAIL", name, (" " + detail) if detail else ""))
    if not ok:
        failed.append(name)

def decode(path, out, face=0, binary=tool):
    """Runs the reader on a file; returns the value woff2_decode returned."""
    r = subprocess.run([binary, "--decode", path, out, str(face)], capture_output=True, text=True)
    for line in r.stdout.splitlines():
        if line.startswith("result "):
            return int(line.split()[1])
    return -1

# ---- A reader of the WOFF2 container, written here from the specification (it is the test's, not the decoder's).
def base128(d, p):
    v = 0
    for i in range(5):
        c = d[p]; p += 1
        v = (v << 7) | (c & 0x7f)
        if not c & 0x80:
            return v, p
    raise ValueError("base128")

KNOWN = ["cmap","head","hhea","hmtx","maxp","name","OS/2","post","cvt ","fpgm","glyf","loca","prep","CFF ","VORG","EBDT","EBLC","gasp","hdmx","kern","LTSH","PCLT","VDMX","vhea","vmtx","BASE","GDEF","GPOS","GSUB","EBSC","JSTF","MATH","CBDT","CBLC","COLR","CPAL","SVG ","sbix","acnt","avar","bdat","bloc","bsln","cvar","fdsc","feat","fmtx","fvar","gvar","hsty","just","lcar","mort","morx","opbd","prop","trak","Zapf","Silf","Glat","Gloc","Feat","Sill"]

def parse(d):
    """The header, the directory and the places of the tables in the decompressed stream."""
    sig, flavor, length, n, _, _, comp = struct.unpack(">IIIHHII", d[:24])
    p = 48
    tables = []
    place = 0
    for _ in range(n):
        f = d[p]; p += 1
        tag = d[p:p+4].decode("latin1") if f & 63 == 63 else KNOWN[f & 63]
        if f & 63 == 63:
            p += 4
        version = f >> 6
        ol, p = base128(d, p)
        transformed = (version == 0) if tag in ("glyf", "loca") else (version != 0)
        tl = ol
        if transformed:
            tl, p = base128(d, p)
        tables.append(dict(tag=tag, transformed=transformed, orig=ol, length=tl, place=place))
        place += tl
    return dict(flavor=flavor, dir_end=p, comp=comp, tables=tables, total=place, head=d[:48], dir=d[48:p], file=d)

def stream_of(info):
    d = info["file"]
    return brotli.decompress(d[info["dir_end"]:info["dir_end"] + info["comp"]])

def assemble(info, stream, mutate_header=None):
    """A WOFF2 file of the directory of info and the stream (compressed again)."""
    comp = brotli.compress(bytes(stream), quality=5, lgwin=22, mode=brotli.MODE_FONT)
    head = bytearray(info["head"])
    total = 48 + len(info["dir"]) + len(comp)
    head[8:12] = struct.pack(">I", total)
    head[20:24] = struct.pack(">I", len(comp))
    head[28:48] = b"\0" * 20
    if mutate_header:
        mutate_header(head)
    return bytes(head) + info["dir"] + comp

def table(info, tag):
    for t in info["tables"]:
        if t["tag"] == tag:
            return t
    return None

# ---- 2-1 Correctness.
def sfnt_checks(out_path):
    """Order, alignment and checksums of the sfnt's own structure; returns a list of problems."""
    problems = []
    raw = open(out_path, "rb").read()
    flavor, n = struct.unpack(">IH", raw[:6])
    if len(raw) % 4:
        problems.append("length not a multiple of 4")
    sel = 0
    while (2 << sel) <= n:
        sel += 1
    if struct.unpack(">HHH", raw[6:12]) != ((1 << sel) * 16, sel, n * 16 - (1 << sel) * 16):
        problems.append("search fields")
    last_tag = b""
    ends = []
    sums = 0
    head_at = None
    for i in range(n):
        tag, cs, off, ln = struct.unpack(">4sIII", raw[12 + 16 * i:28 + 16 * i])
        if tag <= last_tag:
            problems.append("tags not ascending at %s" % tag)
        last_tag = tag
        if off % 4:
            problems.append("offset of %s not aligned" % tag)
        if off + ln > len(raw):
            problems.append("%s outside the file" % tag)
            continue
        body = bytearray(raw[off:off + ln])
        if tag == b"head":
            head_at = off
            body[8:12] = b"\0\0\0\0"
        padded = bytes(body) + b"\0" * (-ln % 4)
        want = sum(struct.unpack(">%dI" % (len(padded) // 4), padded)) & 0xffffffff
        if want != cs:
            problems.append("checksum of %s" % tag)
        sums += want
        ends.append((off, off + ln))
    ends.sort()
    for a, b in zip(ends, ends[1:]):
        if a[1] > b[0]:
            problems.append("tables overlap")
    if head_at is not None:
        whole = bytearray(raw)
        whole[head_at + 8:head_at + 12] = b"\0\0\0\0"
        total = sum(struct.unpack(">%dI" % (len(whole) // 4), bytes(whole))) & 0xffffffff
        adj = struct.unpack(">I", raw[head_at + 8:head_at + 12])[0]
        if (0xB1B0AFBA - total) & 0xffffffff != adj:
            problems.append("checkSumAdjustment")
    return problems

def glyph_checks(woff2_path, out_path, info):
    """Compares the sfnt with fontTools' reading of the WOFF2 file; returns a list of problems."""
    problems = []
    a = TTFont(woff2_path)
    b = TTFont(out_path)
    ta = sorted(a.reader.keys()); tb = sorted(b.reader.keys())
    if ta != tb:
        problems.append("tag sets differ")
        return problems
    transformed = set(t["tag"] for t in info["tables"] if t["transformed"])
    for tag in ta:
        if tag in transformed:
            continue
        ra = a.reader[tag]; rb = b.reader[tag]
        if tag == "head":
            ra = ra[:8] + ra[12:]; rb = rb[:8] + rb[12:]
        if ra != rb:
            problems.append("raw bytes of %s" % tag)
    if "glyf" in ta:
        ga = a["glyf"]; gb = b["glyf"]
        if a.getGlyphOrder() != b.getGlyphOrder():
            problems.append("glyph order")
        wrong = 0
        for name in a.getGlyphOrder():
            x = ga[name]; y = gb[name]
            if x.numberOfContours != y.numberOfContours:
                wrong += 1; continue
            if x.numberOfContours == 0:
                continue
            if (x.xMin, x.yMin, x.xMax, x.yMax) != (y.xMin, y.yMin, y.xMax, y.yMax):
                wrong += 1; continue
            if x.isComposite():
                ca = [(c.glyphName, c.flags, getattr(c, "x", None), getattr(c, "y", None), getattr(c, "transform", None)) for c in x.components]
                cb = [(c.glyphName, c.flags, getattr(c, "x", None), getattr(c, "y", None), getattr(c, "transform", None)) for c in y.components]
                if ca != cb:
                    wrong += 1; continue
            else:
                if list(x.coordinates) != list(y.coordinates) or list(x.endPtsOfContours) != list(y.endPtsOfContours):
                    wrong += 1; continue
                if [f & 1 for f in x.flags] != [f & 1 for f in y.flags] or (x.flags[0] & 0x40) != (y.flags[0] & 0x40):
                    wrong += 1; continue
            pa = x.program.getBytecode() if hasattr(x, "program") else b""
            pb = y.program.getBytecode() if hasattr(y, "program") else b""
            if pa != pb:
                wrong += 1
        if wrong:
            problems.append("%d glyphs differ" % wrong)
    if "hmtx" in ta and a["hmtx"].metrics != b["hmtx"].metrics:
        problems.append("hmtx metrics")
    return problems

def make_woff2(ttf, out, transforms):
    font = TTFont(ttf)
    font.flavor = "woff2"
    font.flavorData = WOFF2FlavorData(transformedTables=set(transforms))
    font.save(out)

sources = []
fonts = [
    "userland/desktop/fonts/mahora/Mahora-Regular.ttf",
    "userland/desktop/fonts/mahora/Mahora-Mono.ttf",
    "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf",
    "userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf",
    "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf",
]
forms = {"gl": ("glyf", "loca"), "glh": ("glyf", "loca", "hmtx"), "none": ()}
jobs = []
for rel in fonts:
    ttf = os.path.join(root, rel)
    if not os.path.exists(ttf):
        continue
    for form, transforms in forms.items():
        out = os.path.join(data_dir, "%s-%s.woff2" % (os.path.basename(rel)[:-4], form))
        jobs.append((out, ttf, transforms))
def build_one(job):
    out, ttf, transforms = job
    make_woff2(ttf, out, transforms)
    return out
with ThreadPoolExecutor(max_workers=4) as pool:
    sources = list(pool.map(build_one, jobs))
extra_files = []
for item in extra:
    if os.path.isdir(item):
        extra_files += sorted(glob.glob(os.path.join(item, "*.woff2")))
    elif os.path.exists(item):
        extra_files.append(item)
if extra:
    report("2-1 extra WOFF2 files given (%d)" % len(extra_files), len(extra_files) > 0)
else:
    print("skip 2-1 the files of WOFF2_EXTRA (not given)")

def check_one(path):
    info = parse(open(path, "rb").read())
    out = os.path.join(data_dir, path.replace("/", "_") + ".out.ttf")
    r = decode(path, out)
    if info["flavor"] == 0x4F54544F and table(info, "CFF ") is None:
        return path, r == errno.ENOTSUP, ["not supported expected, got %d" % r]
    if r != 0:
        return path, False, ["decode returned %d" % r]
    problems = sfnt_checks(out)
    try:
        problems += glyph_checks(path, out, info)
    except Exception as e:
        problems.append("oracle error %r" % (e,))
    return path, not problems, problems

bad = []
with ThreadPoolExecutor(max_workers=4) as pool:
    for path, ok, problems in pool.map(check_one, sources + extra_files):
        if not ok:
            bad.append((path, problems))
report("2-1 correctness: %d files (%d of the tree's fonts), %d differ" % (len(sources) + len(extra_files), len(sources), len(bad)), not bad)
for path, problems in bad[:10]:
    print("   ", os.path.basename(path), problems[:4])

# ---- 3 Damaged files.
base_path = os.path.join(data_dir, "Mahora-Regular-glh.woff2")
base = open(base_path, "rb").read()
info = parse(base)
stream = bytearray(stream_of(info))
glyf = table(info, "glyf"); hmtx = table(info, "hmtx")
assert glyf and glyf["transformed"] and hmtx and hmtx["transformed"]
cases = []   # (name, bytes, expected result)
cases += [("cut at %d" % n, base[:n], errno.EINVAL) for n in range(0, 48)]
cases += [("cut at %d" % n, base[:n], errno.EINVAL) for n in range(997, len(base), 997)]
hdr = bytearray(base); hdr[8:12] = struct.pack(">I", len(base) + 1)
cases.append(("length + 1", bytes(hdr), errno.EINVAL))
hdr = bytearray(base); hdr[4:8] = b"OTTO"
cases.append(("flavor OTTO", bytes(hdr), errno.ENOTSUP))
hdr = bytearray(base); hdr[4:8] = b"ttcf"
cases.append(("flavor ttcf", bytes(hdr), errno.ENOTSUP))
hdr = bytearray(base); hdr[4:8] = b"abcd"
cases.append(("flavor unknown", bytes(hdr), errno.EINVAL))
hdr = bytearray(base); hdr[20:24] = struct.pack(">I", len(base))
cases.append(("totalCompressedSize over the file", bytes(hdr), errno.EINVAL))
hdr = bytearray(base); hdr[12:14] = b"\0\0"
cases.append(("no tables", bytes(hdr), errno.EINVAL))
hdr = bytearray(base); hdr[0:4] = b"wOFF"
cases.append(("signature", bytes(hdr), errno.EINVAL))
cases.append(("stream one byte short", assemble(info, stream[:-1]), errno.EINVAL))
cases.append(("stream one byte long", assemble(info, stream + b"\0"), errno.EINVAL))
for value in (0x00, 0xFC):
    s = bytearray(stream); s[hmtx["place"]] = value
    cases.append(("hmtx flags %#x" % value, assemble(info, s), errno.EINVAL))
s = bytearray(stream); s[glyf["place"]:glyf["place"] + 2] = b"\0\1"
cases.append(("glyf reserved 1", assemble(info, s), errno.EINVAL))
s = bytearray(stream); s[glyf["place"] + 6:glyf["place"] + 8] = b"\0\2"
cases.append(("glyf index format 2", assemble(info, s), errno.EINVAL))
# The empty glyph with a box.
g0 = glyf["place"]
sizes = struct.unpack(">7I", stream[g0 + 8:g0 + 36])
number = struct.unpack(">H", stream[g0 + 4:g0 + 6])[0]
starts = [g0 + 36]
for z in sizes:
    starts.append(starts[-1] + z)
counts = struct.unpack(">%dh" % number, stream[starts[0]:starts[0] + 2 * number])
empty = [i for i, c in enumerate(counts) if c == 0]
assert empty, "the test font has no empty glyph"
s = bytearray(stream); s[starts[5] + (empty[0] >> 3)] |= 0x80 >> (empty[0] & 7)
cases.append(("box on an empty glyph", assemble(info, s), errno.EINVAL))
s = bytearray(stream); s[starts[1]] = 0
cases.append(("contour of no points", assemble(info, s), errno.EINVAL))
s = bytearray(stream); s[starts[0]:starts[0] + 2] = b"\xff\xfe"
cases.append(("nContours -2", assemble(info, s), errno.EINVAL))
head = table(info, "head"); maxp = table(info, "maxp")
s = bytearray(stream); s[maxp["place"] + 4] ^= 1
cases.append(("maxp glyph count differs", assemble(info, s), errno.EINVAL))

def run_case(item):
    name, content, want = item
    path = os.path.join(data_dir, "case.%d.woff2" % abs(hash(name)))
    open(path, "wb").write(content)
    got = decode(path, path + ".out")
    os.remove(path)
    return name, got, want
wrong = []
with ThreadPoolExecutor(max_workers=4) as pool:
    for name, got, want in pool.map(run_case, cases):
        if got != want:
            wrong.append((name, got, want))
report("3-1 damaged files: %d cases, %d answered differently" % (len(cases), len(wrong)), not wrong)
for name, got, want in wrong[:10]:
    print("    %s: returned %d, expected %d" % (name, got, want))
got = decode(base_path, os.path.join(data_dir, "face1.out"), face=1)
report("3-2 face 1 of a font that is not a collection is EINVAL", got == errno.EINVAL)

# ---- 4 Sturdiness (the sanitizer build).
env = dict(os.environ)
env["LD_LIBRARY_PATH"] = "/usr/lib/llvm-19/lib/clang/19/lib/linux:" + env.get("LD_LIBRARY_PATH", "")
env["ASAN_OPTIONS"] = "detect_leaks=1"

def fuzz_file(item):
    path, step = item
    r = subprocess.run([tool_asan, "--fuzz", path, str(step), str(seeds)], capture_output=True, text=True, env=env)
    last = r.stdout.strip().splitlines()[-1] if r.stdout.strip() else ""
    return path, r.returncode == 0 and last.endswith("PASS"), r.stdout[-300:] + r.stderr[-1500:]

targets = []
for form in forms:
    targets.append((os.path.join(data_dir, "Mahora-Regular-%s.woff2" % form), 1))
targets.append((os.path.join(data_dir, "Mahora-Mono-glh.woff2"), 7))
targets.append((os.path.join(data_dir, "JetBrainsMono-Regular-glh.woff2"), 4999))
bad = []
with ThreadPoolExecutor(max_workers=4) as pool:
    for path, ok, text in pool.map(fuzz_file, targets):
        if not ok:
            bad.append((path, text))
report("4-1 cut and flipped files: %d files, %d bad" % (len(targets), len(bad)), not bad)
for path, text in bad[:3]:
    print("   bad:", path); print(text)

# Files whose decompressed stream was changed and compressed again (half of the changes are in the glyf table's header and
# streams, where the reader's decisions are).
rng = random.Random(7)
mutants = []
for form in forms:
    path = os.path.join(data_dir, "Mahora-Regular-%s.woff2" % form)
    d = open(path, "rb").read()
    inf = parse(d)
    st = bytearray(stream_of(inf))
    g = table(inf, "glyf")
    for seed in range(1, seeds + 1):
        s = bytearray(st)
        for _ in range(1 + seed % 4):
            if seed % 2 and g and g["transformed"]:
                lo, hi = g["place"], g["place"] + min(g["length"], 4000)
            else:
                lo, hi = 0, len(s)
            s[rng.randrange(lo, hi)] = rng.randrange(256)
        mutants.append(os.path.join(data_dir, "mut-%s-%d.woff2" % (form, seed)))
        open(mutants[-1], "wb").write(assemble(inf, s))
def many(chunk):
    r = subprocess.run([tool_asan, "--many"] + chunk, capture_output=True, text=True, env=env)
    last = r.stdout.strip().splitlines()[-1] if r.stdout.strip() else ""
    return r.returncode == 0 and last.endswith("PASS"), r.stdout[-300:] + r.stderr[-1500:], r.stdout
chunks = [mutants[i:i + 250] for i in range(0, len(mutants), 250)]
bad = []
decoded = 0
with ThreadPoolExecutor(max_workers=4) as pool:
    for ok, text, out in pool.map(many, chunks):
        if not ok:
            bad.append(text)
        for line in out.splitlines():
            if line.startswith("many:"):
                decoded += int(line.split()[3])
report("4-2 changed streams: %d files (%d still decode), %d bad" % (len(mutants), decoded, len(bad)), not bad)
for text in bad[:3]:
    print(text)
for path in mutants:
    os.remove(path)

# 4-3 The extra files, cut and changed (a few).
if extra_files:
    pick = [p for p in extra_files if os.path.getsize(p) < 300000][:6]
    bad = []
    with ThreadPoolExecutor(max_workers=4) as pool:
        for path, ok, text in pool.map(fuzz_file, [(p, max(1, os.path.getsize(p) // 700)) for p in pick]):
            if not ok:
                bad.append((path, text))
    report("4-3 cut and flipped extra files: %d files, %d bad" % (len(pick), len(bad)), not bad)
    for path, text in bad[:3]:
        print("   bad:", path); print(text)

# ---- 5 The time of a decoding (for the record).
big = os.path.join(data_dir, "DroidSansFallbackFull-glh.woff2")
for item in [p for p in extra_files if os.path.basename(p).startswith("Google-Symbols")] + [big]:
    if os.path.exists(item):
        r = subprocess.run([tool, "--time", item], capture_output=True, text=True)
        print("time %s: %s" % (os.path.basename(item), r.stdout.strip()))

sys.exit(1 if failed else 0)
PY
if [ "$fail" -eq 0 ]; then
	echo "libwoff-host-test: PASS"
else
	echo "libwoff-host-test: FAIL"
	exit 1
fi
