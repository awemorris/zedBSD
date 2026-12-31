#!/bin/sh
# Builds tests/libbrotli-stream-host-test.c against libbrotli's decoder in two builds (-O2 with warnings as
# errors, and AddressSanitizer with UndefinedBehaviorSanitizer) and runs BrotliDecoderDecompressStream on
# streams that python's brotli makes, cut and damaged ones, and streams written from RFC 7932.
#
#   sh tests/libbrotli-stream-host-test.sh [WORKDIR]
#
# T1 pieces of many sizes, T2 every cut into two pieces, T3 every start of a stream, T4 every bit flipped and
# random damage, T5 bytes behind the stream, T6 the peak of memory, T7 each allocation failing, T8 meta-blocks
# of the other kinds, and the answers of the calls at their edges.
#
# WORKDIR defaults to build/tmp/brotli-stream-host and is reused.  The last line is
# `libbrotli-stream-host-test: PASS` or FAIL.  T8 reads build/browser-lists/rfc7932.txt, and the parts that
# compress need the brotli module of the host's Python.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/brotli-stream-host}
LIB=$ROOT/userland/desktop/libbrotli
PY=${PYTHON:-/usr/bin/python3}
CC=${CC:-cc}
export ZEDBSD_DIRECT_PYTHON=1
mkdir -p "$WORK/inc" "$WORK/data"
ln -sfn "$ROOT/include/libc/brotli" "$WORK/inc/brotli"

SOURCES="$ROOT/tests/libbrotli-stream-host-test.c $LIB/brotli.c $LIB/dictionary.c $LIB/decode.c $LIB/stream.c"
INCLUDES="-I $WORK/inc -I $LIB"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Wpedantic -Wshadow -Wdeclaration-after-statement -Werror"

$CC $FLAGS -O2 $INCLUDES $SOURCES -o "$WORK/t" || { echo "libbrotli-stream-host-test: FAIL (build)"; exit 1; }
$CC $FLAGS -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all $INCLUDES $SOURCES -o "$WORK/t-asan" ||
	{ echo "libbrotli-stream-host-test: FAIL (sanitizer build)"; exit 1; }

"$PY" -I -B - "$ROOT" "$WORK" <<'PY' || { echo "libbrotli-stream-host-test: FAIL"; exit 1; }
import glob, importlib.util, os, random, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

root, work = sys.argv[1], sys.argv[2]
data_dir = os.path.join(work, "data")

try:
    import brotli
except ImportError:
    print("FAIL (python has no brotli module)")
    sys.exit(1)

BUILDS = ("t", "t-asan")
WORKERS = 3
failed = []


def write(name, data):
    path = os.path.join(data_dir, name)
    open(path, "wb").write(data)
    return path


def run(build, args, timeout=900):
    result = subprocess.run([os.path.join(work, build)] + args, capture_output=True, text=True, timeout=timeout)
    return result.returncode == 0 and not result.stderr, result.stdout[-1500:] + result.stderr[-3000:]


def report(name, jobs):
    """Runs each (build, arguments) job, three at a time, and prints one line for the group."""
    with ThreadPoolExecutor(max_workers=WORKERS) as pool:
        answers = list(pool.map(lambda job: (job, run(job[0], job[1])), jobs))
    bad = [(job, text) for job, (ok, text) in answers if not ok]
    print("%s %s: %d runs, %d failed" % ("ok  " if not bad else "FAIL", name, len(jobs), len(bad)), flush=True)
    for job, text in bad[:3]:
        print("   ", job[0], " ".join(os.path.basename(part) for part in job[1]))
        print(text)
    if bad:
        failed.append(name)
    return answers


# The inputs.
docs = b""
for path in sorted(glob.glob(os.path.join(root, "docs", "**", "*.md"), recursive=True)):
    docs += open(path, "rb").read()
    if len(docs) >= 1 << 20:
        break
rng = random.Random(1)
pattern = bytes(rng.randrange(97, 123) for _ in range(997))
inputs = {
    "text": docs[:300000],
    "random": rng.randbytes(65536),
    "empty": b"",
    "one": b"x",
    "repeat": (pattern * (20000000 // len(pattern) + 1))[:20000000],
}

# T1: pieces of many sizes.  A stream is decoded once for every pair of an input step and an output step.
jobs = []
with ThreadPoolExecutor(max_workers=WORKERS) as pool:
    def make(job):
        name, quality, window = job
        data = inputs[name]
        raw = write(name + ".raw", data)
        packed = write("%s-q%d-w%d.br" % job, brotli.compress(data, quality=quality, lgwin=window))
        return name, packed, raw
    made = list(pool.map(make, [(name, quality, window) for name in inputs
                                for quality in (0, 5, 11) for window in (10, 16, 22, 24)]))

checked = []
for name, packed, raw in made:
    for in_step in (1, 7, 4096, 0):
        for out_step in (1, 1000, 65536):
            for build in BUILDS:
                out = packed + ".%s.%d.%d.out" % (build, in_step, out_step)
                checked.append((out, raw))
                jobs.append((build, ["--stream", packed, out, str(in_step), str(out_step)]))
answers = report("T1 pieces", jobs)
wrong = 0
for out, raw in checked:
    if not os.path.exists(out) or open(out, "rb").read() != open(raw, "rb").read():
        wrong += 1
    if os.path.exists(out):
        os.remove(out)
print("%s T1 output: %d files, %d differ" % ("ok  " if not wrong else "FAIL", len(checked), wrong))
if wrong:
    failed.append("T1 output")

# T2 and T3: a stream of 24 KB of text cut in two at every byte, and every start of it.
small = docs[1000:25000]
raw = write("small.raw", small)
jobs = []
for quality in (0, 5, 11):
    packed = write("small-q%d.br" % quality, brotli.compress(small, quality=quality, lgwin=22))
    for build in BUILDS:
        jobs.append((build, ["--split", packed, raw]))
report("T2 two pieces", jobs)
report("T3 starts", [(build, ["--prefix", os.path.join(data_dir, "small-q%d.br" % quality), raw])
                     for quality in (0, 5, 11) for build in BUILDS])

# T4: every bit of a stream of about 4 KB flipped, and random damage with random pieces.
middle = write("middle.br", brotli.compress(docs[40000:52000], quality=11, lgwin=22))
print("    (the flipped stream has %d bytes)" % os.path.getsize(middle))
report("T4 flipped bits", [("t-asan", ["--flip", middle])])
jobs = []
for index, (name, data) in enumerate((("docs", docs[60000:80000]), ("mix", docs[:3000] + rng.randbytes(2000) + bytes(40000)),
                                      ("japanese", ("\u65e5\u672c\u8a9e\u306e\u6587\u7ae0\u3002" * 900).encode()))):
    for quality in (1, 5, 11):
        packed = write("%s-damage-q%d.br" % (name, quality), brotli.compress(data, quality=quality, lgwin=10 + 6 * index))
        jobs.append(("t-asan", ["--damage", packed, "1200"]))
        jobs.append(("t", ["--damage", packed, "4000"]))
report("T4 random damage", jobs)

# T5: bytes behind the stream.
jobs = []
for name, data in (("five", b"hello"), ("nothing", b""), ("page", docs[:100000])):
    raw = write(name + "-extra.raw", data)
    packed = write(name + "-extra.br", brotli.compress(data, quality=9, lgwin=22))
    for build in BUILDS:
        jobs.append((build, ["--extra", packed, raw]))
report("T5 bytes behind", jobs)

# T6: the peak of memory of a stream that grows a great deal.
bomb = write("zeros.br", brotli.compress(bytes(27000000)))
print("    (the stream of 27000000 zeros has %d bytes)" % os.path.getsize(bomb))
for job, (ok, text) in report("T6 peak", [(build, ["--peak", bomb, "27000000", str(40 * 1024 * 1024)])
                                          for build in BUILDS]):
    print("    " + job[0] + ": " + text.strip())

# T7: each allocation failing.
raw = write("alloc.raw", docs[:600000])
packed = write("alloc.br", brotli.compress(docs[:600000], quality=9, lgwin=18))
for job, (ok, text) in report("T7 allocations", [(build, ["--alloc", packed, raw]) for build in BUILDS]):
    print("    " + job[0] + ": " + text.strip())

# T8: the other kinds of meta-block, a byte at a time, against the decoding at once.
spec = importlib.util.spec_from_file_location("streams", os.path.join(root, "tests", "libbrotli-streams-host-test.py"))
streams = importlib.util.module_from_spec(spec)
spec.loader.exec_module(streams)


def silent_word():
    """A transformation that leaves nothing of a word of 4 bytes: the command writes no byte."""
    for number, (prefix, kind, suffix) in enumerate(streams.TRANSFORMS):
        if not prefix and not suffix and (15 <= kind or 6 <= kind <= 11):
            return number
    raise ValueError("no transformation leaves nothing")


cases = []
rng = random.Random(8)

stream = streams.Stream(rng)
stream.metadata(b"")
stream.metadata(b"note")
stream.metadata(b"y" * 70000)
stream.uncompressed(b"hello, hello")
stream.metadata(b"")
stream.uncompressed(b"z" * 70000)
cases.append(("metadata-uncompressed", stream.end(), len(stream.out)))

stream = streams.Stream(rng)
cases.append(("empty-last", stream.end(), 0))

stream = streams.Stream(rng)
stream.metadata(b"only metadata")
cases.append(("metadata-end", stream.end(), 0))

stream = streams.Stream(rng)
silent = silent_word()
stream.compressed([(b"", 4, ("word", silent, 3)), (b"", 4, ("word", silent, 5)), (b"abc", 4, ("word", 0, 7)),
                   (b"", 4, ("word", silent, 9)), (b"d", 2, None)])
cases.append(("words-of-nothing", stream.end(), len(stream.out)))

stream = streams.Stream(rng, 24)
stream.compressed([(b"a" * 100000, 2, None)], literal_lengths=[[1 if s == ord("a") else 0 for s in range(256)]])
cases.append(("codes-of-no-bits", stream.end(), len(stream.out)))

# References of exactly the window's length, after and while the history moved its bytes, and a word just
# beyond them.  The output is many times the history, so copies are cut at its end.
for lgwin in (10, 16, 18):
    window = (1 << lgwin) - 16
    stream = streams.Stream(rng, lgwin)
    stream.uncompressed(rng.randbytes(3 * window + 70000))
    commands = [(b"", 2000, ("dist", window)), (b"ab", 30, ("dist", window - 1)), (b"", 4, ("word", 0, 5)),
                (b"c", 700, ("dist", window))] * 150
    stream.compressed(commands)
    cases.append(("window-%d" % lgwin, stream.end(), len(stream.out)))

for number in range(150):
    made = streams.random_stream(rng)
    cases.append(("random-%d" % number, made[0], len(made[1])))

jobs = []
for name, packed, length in cases:
    path = write("t8-%s.br" % name, packed)
    for build in BUILDS:
        jobs.append((build, ["--same", path, str(length + 16)]))
report("T8 kinds of meta-block", jobs)

report("api", [(build, ["--api"]) for build in BUILDS])

sys.exit(1 if failed else 0)
PY

echo "libbrotli-stream-host-test: PASS"
