#!/bin/sh
# Builds and runs tests/libbrotli-host-test.c against libbrotli's decoder and checks it against
# python's brotli (the oracle; its output is never the source of an expected value of the hand-written streams).
#
#   sh tests/libbrotli-host-test.sh [WORKDIR]
#
# 1. The generated table (dictionary.c) is the one tools/regenerate.sh makes from the pinned RFC text.
# 2. The streams written out by hand (both builds: -O2 -Wall -Wextra -Werror, and AddressSanitizer with
#    UndefinedBehaviorSanitizer).
# 3. Streams that python's brotli makes of nine inputs at the qualities, window sizes and modes of the design
#    decode to the input, byte for byte.
# 4. (sanitizer build) Cut streams and streams with bits flipped end in 0 or EINVAL and in no sanitizer report.
# 5. The time of a decoding of a 4 MB font (for the record).
# 6. (sanitizer build) tests/libbrotli-unit-host-test.c, which tests the decoder's own functions and fails each
#    allocation in turn, and tests/libbrotli-streams-host-test.py, whose streams are written from the RFC (and
#    damaged ones compared with python's brotli).
#
# Where python has no brotli module, the parts that need it are reported as not run.
#
# WORKDIR defaults to build/tmp/brotli-host and is reused.  The last line is `libbrotli-host-test: PASS` or
# FAIL.  The sanitizer build of clang needs LD_LIBRARY_PATH=/usr/lib/llvm-19/lib/clang/19/lib/linux; gcc's does not.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/brotli-host}
LIB=$ROOT/userland/desktop/libbrotli
PY=${PYTHON:-/usr/bin/python3}
CC=${CC:-cc}
export ZEDBSD_DIRECT_PYTHON=1
mkdir -p "$WORK/inc" "$WORK/data"
ln -sfn "$ROOT/include/libc/brotli" "$WORK/inc/brotli"
fail=0

SOURCES="$ROOT/tests/libbrotli-host-test.c $LIB/brotli.c $LIB/dictionary.c $LIB/decode.c $LIB/stream.c"
INCLUDES="-I $WORK/inc -I $LIB"

# 1. The generated table.
mkdir -p "$WORK/gen"
cp "$LIB/dictionary.c" "$WORK/gen/dictionary.c.committed"
if "$PY" -I "$LIB/tools/gen-brotli-dict.py" "$ROOT/build/browser-lists/rfc7932.txt" "$WORK/gen/dictionary.c" &&
   cmp -s "$WORK/gen/dictionary.c" "$LIB/dictionary.c"; then
	echo "ok   1-1 dictionary.c is what the generator makes"
else
	echo "FAIL 1-1 dictionary.c differs from the generator's output"
	fail=1
fi

# 2. The streams written out by hand, in two builds.
$CC -std=c11 -O2 -Wall -Wextra -Werror $INCLUDES $SOURCES -o "$WORK/t" || exit 2
$CC -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all $INCLUDES $SOURCES -o "$WORK/t-asan" || exit 2
for variant in t t-asan; do
	if "$WORK/$variant" > "$WORK/$variant.out" 2>&1 && tail -n 1 "$WORK/$variant.out" | grep -q 'PASS$'; then
		echo "ok   1-2 hand-written streams ($variant)"
	else
		echo "FAIL 1-2 hand-written streams ($variant)"
		cat "$WORK/$variant.out"
		fail=1
	fi
done

# 3 and 4. The oracle and the damaged streams.
"$PY" -I - "$ROOT" "$WORK" <<'PY' || fail=1
import os, random, subprocess, sys, glob
from concurrent.futures import ThreadPoolExecutor

try:
    import brotli
except ImportError:
    print("skip 1-3, 1-4 not run: python has no brotli module")
    sys.exit(0)

root, work = sys.argv[1], sys.argv[2]
data_dir = os.path.join(work, "data")

# The nine inputs.
inputs = {}
inputs["empty"] = b""
inputs["one"] = b"x"
inputs["hello"] = b"hello"
inputs["random64k"] = random.Random(1).randbytes(65536)
docs = b""
for path in sorted(glob.glob(os.path.join(root, "docs", "**", "*.md"), recursive=True)):
    docs += open(path, "rb").read()
    if len(docs) >= 1 << 20:
        break
inputs["docs1m"] = docs[: 1 << 20]
rng = random.Random(2)
repeat = bytearray()
while len(repeat) < 3 << 20:
    repeat += bytes(range(251)) * 400
    repeat += rng.randbytes(37)
inputs["repeat3m"] = bytes(repeat[: 3 << 20])
inputs["mahora"] = open(os.path.join(root, "userland/desktop/fonts/mahora/Mahora-Regular.ttf"), "rb").read()
inputs["droid"] = open(os.path.join(root, "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"), "rb").read()
inputs["long20m"] = (docs[: 1 << 20] * 19) + rng.randbytes(1 << 20)

qualities = [0, 1, 2, 4, 5, 9, 10, 11]
windows = [10, 16, 22, 24]
modes = {"generic": brotli.MODE_GENERIC, "text": brotli.MODE_TEXT, "font": brotli.MODE_FONT}

for name, data in inputs.items():
    open(os.path.join(data_dir, name + ".raw"), "wb").write(data)

jobs = []
for name, data in inputs.items():
    if name == "long20m":
        combos = [(q, 24, m) for q in (1, 5, 9) for m in modes]
    else:
        combos = [(q, w, m) for q in qualities for w in windows for m in modes]
    for q, w, m in combos:
        jobs.append((name, q, w, m))

def one(job):
    name, q, w, m = job
    data = inputs[name]
    tag = "%s-q%d-w%d-%s" % (name, q, w, m)
    comp = os.path.join(data_dir, tag + ".br")
    out = os.path.join(data_dir, tag + ".out")
    open(comp, "wb").write(brotli.compress(data, quality=q, lgwin=w, mode=modes[m]))
    r = subprocess.run([os.path.join(work, "t"), "--file", comp, out, str(len(data))], capture_output=True, text=True)
    ok = r.returncode == 0 and open(out, "rb").read() == data
    os.remove(comp)
    if os.path.exists(out):
        os.remove(out)
    return tag, ok

bad = []
with ThreadPoolExecutor(max_workers=4) as pool:
    for tag, ok in pool.map(one, jobs):
        if not ok:
            bad.append(tag)
print("%s 1-3 python's brotli: %d streams, %d differ" % ("ok  " if not bad else "FAIL", len(jobs), len(bad)))
for tag in bad[:20]:
    print("   differs:", tag)
status = 1 if bad else 0

# 4. Cut and flipped streams: quality 0, 5 and 11, text and font mode, over the font and over the text.
fuzz = []
for name, step in (("mahora", 1), ("docs1m", 997)):
    data = inputs[name]
    for q, m in ((0, "text"), (0, "font"), (5, "text"), (5, "font"), (11, "text"), (11, "font")):
        fuzz.append((name, q, m, step))
def two(job):
    name, q, m, step = job
    data = inputs[name]
    comp = os.path.join(data_dir, "fuzz-%s-q%d-%s.br" % (name, q, m))
    open(comp, "wb").write(brotli.compress(data, quality=q, lgwin=22, mode=modes[m]))
    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = "/usr/lib/llvm-19/lib/clang/19/lib/linux:" + env.get("LD_LIBRARY_PATH", "")
    env["ASAN_OPTIONS"] = "detect_leaks=1"
    r = subprocess.run([os.path.join(work, "t-asan"), "--fuzz", comp, str(len(data)), str(step)], capture_output=True, text=True, env=env)
    os.remove(comp)
    last = r.stdout.strip().splitlines()[-1] if r.stdout.strip() else ""
    return job, r.returncode == 0 and last.endswith("PASS"), r.stdout[-400:] + r.stderr[-1200:]

bad = []
with ThreadPoolExecutor(max_workers=4) as pool:
    for job, ok, text in pool.map(two, fuzz):
        if not ok:
            bad.append((job, text))
print("%s 1-4 cut and flipped streams: %d streams, %d bad" % ("ok  " if not bad else "FAIL", len(fuzz), len(bad)))
for job, text in bad[:3]:
    print("   bad:", job)
    print(text)
if bad:
    status = 1
sys.exit(status)
PY

# 5. The time of a decoding (for the record).
if "$PY" -I -c 'import brotli' 2>/dev/null && [ -f "$WORK/data/droid.raw" ]; then
	"$PY" -I -c "
import brotli, sys
d = open(sys.argv[1], 'rb').read()
open(sys.argv[2], 'wb').write(brotli.compress(d, quality=11, lgwin=24, mode=brotli.MODE_FONT))
" "$WORK/data/droid.raw" "$WORK/data/droid-q11.br"
	"$WORK/t" --time "$WORK/data/droid-q11.br" 4033420 || true
fi

# 6. The decoder's own functions and the streams written from the RFC.
$CC -std=c99 -Wall -Wextra -Wpedantic -Wshadow -Wdeclaration-after-statement -Werror -O2 -g \
	-fsanitize=address,undefined -fno-sanitize-recover=all $INCLUDES \
	"$ROOT/tests/libbrotli-unit-host-test.c" "$LIB/dictionary.c" -o "$WORK/unit" || exit 2
if timeout 300 "$WORK/unit"; then
	echo "ok   6-1 the decoder's functions"
else
	echo "FAIL 6-1 the decoder's functions"
	fail=1
fi
if timeout 900 "$PY" -I -B "$ROOT/tests/libbrotli-streams-host-test.py" "$WORK/unit"; then
	echo "ok   6-2 streams written from the RFC"
else
	echo "FAIL 6-2 streams written from the RFC"
	fail=1
fi

if [ "$fail" -eq 0 ]; then
	echo "libbrotli-host-test: PASS"
else
	echo "libbrotli-host-test: FAIL"
	exit 1
fi
