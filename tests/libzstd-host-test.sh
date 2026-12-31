#!/bin/sh
# Builds and runs tests/libzstd-host-test.c against libzstd and checks it against
# the zstd command (the oracle; its output is never the source of an expected value of the hand-written frames).
#
#   sh tests/libzstd-host-test.sh [WORKDIR]
#
# 1. The checksum, the hand-written frames and the refusals (both builds: -O2 -Wall -Wextra -Werror, and
#    AddressSanitizer with UndefinedBehaviorSanitizer).
# 2. Incompressible input the zstd command keeps in raw blocks, decoded in pieces of several sizes.
# 3. Every truncation of those.
# 4. The frames of the zstd command at its levels, over several kinds of input and every short length.
# 5. A frame with small FSE tables.
# 6. Every truncation of compressed frames.
# 7. Every bit of a compressed frame flipped, and each block of compressed frames cut and flipped alone in
#    buffers of its exact size (sanitizer build).
# 8. A window of 128 MB over 200 MB, and the memory held.
# 9. The speed (for the record).
#
# WORKDIR defaults to build/tmp/zstd-host and is reused.  The last line is `libzstd-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/zstd-host}
LIB=$ROOT/userland/base/libzstd
PY=${PYTHON:-/usr/bin/python3}
ZSTD=${ZSTD:-/usr/bin/zstd}
CC=${CC:-cc}
export ZEDBSD_DIRECT_PYTHON=1
mkdir -p "$WORK/inc" "$WORK/data"
ln -sfn "$ROOT/include/libc/zstd" "$WORK/inc/zstd"
fail=0

# The test program includes block.c itself.
SOURCES="$ROOT/tests/libzstd-host-test.c $LIB/stream.c $LIB/literals.c $LIB/hash.c"
INCLUDES="-I $WORK/inc -I $LIB"
WRAP="-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free"

$CC -std=c99 -O2 -g -Wall -Wextra -Werror $INCLUDES $SOURCES $WRAP -o "$WORK/t" || exit 2
$CC -std=c99 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all $INCLUDES $SOURCES $WRAP -o "$WORK/t-asan" || exit 2

# 1. The tests in the program.
for variant in t t-asan; do
	if timeout 300 "$WORK/$variant" > "$WORK/$variant.out" 2>&1 && tail -n 1 "$WORK/$variant.out" | grep -q 'PASS$'; then
		echo "ok   1 hand-written tests ($variant)"
	else
		echo "FAIL 1 hand-written tests ($variant)"
		head -n 40 "$WORK/$variant.out"
		fail=1
	fi
done

# The inputs: random bytes (raw blocks) and text.
"$PY" -I - "$WORK/data" <<'PY'
import random, sys
data = sys.argv[1]
rng = random.Random(1)
open(data + "/random100k", "wb").write(rng.randbytes(100 * 1000))
open(data + "/random1m", "wb").write(rng.randbytes(1000 * 1000))
open(data + "/random300", "wb").write(rng.randbytes(300))
open(data + "/random20k", "wb").write(rng.randbytes(20000))
PY
cat "$ROOT"/userland/base/libz/*.c > "$WORK/data/text"

# one NAME EXPECTED FRAME IN_STEP OUT_STEP LOG: decodes with both builds and compares.
one() {
	name=$1
	expected=$2
	frame=$3
	for variant in t t-asan; do
		if timeout 600 "$WORK/$variant" --stream "$frame" "$WORK/data/out" "$4" "$5" "$6" 2> "$WORK/data/err" && cmp -s "$expected" "$WORK/data/out"; then
			:
		else
			echo "FAIL $name ($variant, in $4 out $5)"
			tail -n 5 "$WORK/data/err"
			fail=1
		fi
	done
}

# 2. Raw blocks.
count=0
for input in random100k random1m; do
	"$ZSTD" -q -f -19 --no-check "$WORK/data/$input" -o "$WORK/data/$input.19.zst"
	"$ZSTD" -q -f "$WORK/data/$input" -o "$WORK/data/$input.check.zst"
	for frame in "$WORK/data/$input.19.zst" "$WORK/data/$input.check.zst"; do
		for in_step in 1 7 0; do
			for out_step in 1 1000 0; do
				one "2 raw $input" "$WORK/data/$input" "$frame" $in_step $out_step 0
				count=$((count + 1))
			done
		done
	done
done
echo "     2 raw blocks: $count combinations"

# 3. Every truncation.
for input in random300 random20k; do
	"$ZSTD" -q -f "$WORK/data/$input" -o "$WORK/data/$input.zst"
	for variant in t t-asan; do
		if [ $variant = t-asan ] && [ $input = random20k ]; then
			continue
		fi
		if timeout 600 "$WORK/$variant" --cut "$WORK/data/$input.zst" "$WORK/data/$input" > "$WORK/data/cut.out" 2>&1; then
			echo "ok   3 cuts of $input ($variant)"
		else
			echo "FAIL 3 cuts of $input ($variant)"
			head -n 20 "$WORK/data/cut.out"
			fail=1
		fi
	done
done

# 4. The frames of the zstd command: six levels, with and without the checksum, from a file (content size
# written) and from standard input (not written), over text, programs, zeros, four letters and every length
# from 1 to 300, decoded a byte at a time, 4096 at a time and at once.
cat > "$WORK/data/frames.py" <<'EOF'
import glob, os, random, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

root, data, zstd = sys.argv[1], sys.argv[2], sys.argv[3]
rng = random.Random(3)

text = b""
for path in sorted(glob.glob(os.path.join(root, "docs", "**", "*.md"), recursive=True)):
    text += open(path, "rb").read()
    if len(text) >= 1000000:
        break
text = text[:1000000]
programs = b""
for path in [zstd, "/usr/bin/bash", "/usr/bin/sort", "/usr/bin/tar", "/usr/bin/find", "/usr/bin/gawk", "/usr/bin/ls"]:
    if os.path.exists(path):
        programs += open(path, "rb").read()
    if len(programs) >= 4000000:
        break
inputs = {
    "text": text,
    "programs": programs[:4000000],
    "zeros": bytes(30000000),
    "letters": bytes(rng.choice(b"acgt") for _ in range(300000)),
}
for length in range(1, 301):
    inputs["n%03d" % length] = text[5000 + length:5000 + 2 * length] if length % 3 else (b"ab" * 200)[:length]

os.makedirs(data + "/in", exist_ok=True)
os.makedirs(data + "/z", exist_ok=True)
for name, content in inputs.items():
    open(data + "/in/" + name, "wb").write(content)

levels = [["--fast=5"], ["-1"], ["-3"], ["-9"], ["-19"], ["--ultra", "-22", "--long=27"]]
jobs = []
for name in inputs:
    for number, level in enumerate(levels):
        for check in ("check", "nocheck"):
            for source in ("file", "pipe"):
                jobs.append((name, number, level, check, source))

def compress(job):
    name, number, level, check, source = job
    frame = "%s/z/%s-%d-%s-%s" % (data, name, number, check, source)
    command = [zstd, "-q", "-c"] + level + ([] if check == "check" else ["--no-check"])
    with open(frame, "wb") as out:
        if source == "file":
            subprocess.run(command + [data + "/in/" + name], stdout=out, check=True)
        else:
            subprocess.run(command, input=inputs[name], stdout=out, check=True)
    return frame, data + "/in/" + name

with ThreadPoolExecutor(max_workers=3) as pool:
    frames = list(pool.map(compress, jobs))
parts = [[], [], []]
for number, (frame, expected) in enumerate(frames):
    for step in (1, 4096, 0):
        parts[number % 3].append("%s %s %d\n" % (frame, expected, step))
for number, lines in enumerate(parts):
    open("%s/pairs-%d" % (data, number), "w").write("".join(lines))
print("     4 frames of the zstd command: %d, each in three steps" % len(frames))
EOF
"$PY" -I "$WORK/data/frames.py" "$ROOT" "$WORK/data" "$ZSTD" || fail=1

for variant in t t-asan; do
	pids=""
	for part in 0 1 2; do
		timeout 3000 "$WORK/$variant" --pairs "$WORK/data/pairs-$part" > "$WORK/data/pairs-$part.out" 2>&1 &
		pids="$pids $!"
	done
	bad=0
	for pid in $pids; do
		wait "$pid" || bad=1
	done
	if [ $bad -eq 0 ]; then
		echo "ok   4 frames of the zstd command ($variant)"
	else
		echo "FAIL 4 frames of the zstd command ($variant)"
		head -n 5 "$WORK"/data/pairs-?.out
		fail=1
	fi
done

# 5. A frame with small FSE tables (the expected bytes are those the zstd command makes of it).
"$PY" -I -c 'import sys; open(sys.argv[1], "wb").write(bytes.fromhex(sys.argv[2]))' "$WORK/data/fse.zst" 28b52ffd2027c5000080f3f1f0ecebc6c5c7f09d43000000e0e006580100603e52
"$ZSTD" -q -f -d "$WORK/data/fse.zst" -o "$WORK/data/fse.expected"
for step in 1 0; do
	one "5 small FSE tables" "$WORK/data/fse.expected" "$WORK/data/fse.zst" $step 0 0
done
echo "     5 small FSE tables: $(wc -c < "$WORK/data/fse.expected") bytes"

# 6. Every truncation of compressed frames.
head -c 60000 "$WORK/data/in/text" > "$WORK/data/part"
"$ZSTD" -q -f -3 "$WORK/data/part" -o "$WORK/data/part.zst"
head -c 3000 "$WORK/data/in/programs" > "$WORK/data/part19"
"$ZSTD" -q -f -19 "$WORK/data/part19" -o "$WORK/data/part19.zst"
for variant in t t-asan; do
	for name in part part19; do
		if timeout 2400 "$WORK/$variant" --cut "$WORK/data/$name.zst" "$WORK/data/$name" > "$WORK/data/cut.out" 2>&1; then
			echo "ok   6 cuts of $name.zst ($variant, $(wc -c < "$WORK/data/$name.zst") bytes)"
		else
			echo "FAIL 6 cuts of $name.zst ($variant)"
			head -n 20 "$WORK/data/cut.out"
			fail=1
		fi
	done
done

# 7. Every bit of a frame of about 20 KB flipped, three processes (sanitizer build).
pids=""
for part in 0 1 2; do
	timeout 3000 "$WORK/t-asan" --flip "$WORK/data/part.zst" "$WORK/data/part" $part 3 > "$WORK/data/flip-$part.out" 2>&1 &
	pids="$pids $!"
done
bad=0
for pid in $pids; do
	wait "$pid" || bad=1
done
if [ $bad -eq 0 ]; then
	echo "ok   7 flipped bits of $(wc -c < "$WORK/data/part.zst") bytes"
	cat "$WORK"/data/flip-?.out
else
	echo "FAIL 7 flipped bits"
	head -n 10 "$WORK"/data/flip-?.out
	fail=1
fi

# 7b. Each compressed block alone, in buffers of exactly the block's and the output's size.
head -c 400000 "$WORK/data/in/text" > "$WORK/data/blocks"
"$ZSTD" -q -f -19 "$WORK/data/blocks" -o "$WORK/data/blocks.zst"
for frame in part part19 blocks; do
	if timeout 2400 "$WORK/t-asan" --blocks "$WORK/data/$frame.zst" > "$WORK/data/blocks.out" 2>&1; then
		echo "ok   7 blocks of $frame.zst alone"
		cat "$WORK/data/blocks.out"
	else
		echo "FAIL 7 blocks of $frame.zst alone"
		head -n 40 "$WORK/data/blocks.out"
		fail=1
	fi
done

# 8. A long window: 200 MB, at most 200 MiB held by the library.
cat > "$WORK/data/long.py" <<'EOF'
import random, sys
rng = random.Random(4)
words = [bytes(rng.choice(b"etaoinshrdlu") for _ in range(rng.randrange(2, 9))) for _ in range(3000)]
text = b" ".join(rng.choice(words) for _ in range(200000))
piece = bytes(3000000) + text
total = 200 * 1000 * 1000
while total > 0:
    part = piece[:total]
    sys.stdout.buffer.write(part)
    total -= len(part)
EOF
"$PY" -I "$WORK/data/long.py" | "$ZSTD" -q -c --long=27 > "$WORK/data/long.zst"
expected=$("$PY" -I "$WORK/data/long.py" | sha256sum)
for variant in t t-asan; do
	got=$(timeout 900 "$WORK/$variant" --stream "$WORK/data/long.zst" - 65536 0 0 2> "$WORK/data/err" | sha256sum)
	peak=$(sed -n 's/^peak //p' "$WORK/data/err")
	if [ "$got" = "$expected" ] && [ -n "$peak" ] && [ "$peak" -lt 209715200 ]; then
		echo "ok   8 long window ($variant): peak $peak bytes"
	else
		echo "FAIL 8 long window ($variant): peak ${peak:-none}"
		cat "$WORK/data/err"
		fail=1
	fi
done

# 9. The speed (for the record): this decoder, and the zstd command's own benchmark at level 3.
"$ZSTD" -q -f -3 "$WORK/data/in/programs" -o "$WORK/data/programs.zst"
"$WORK/t" --time "$WORK/data/programs.zst" || fail=1
"$ZSTD" -b3 -i3 "$WORK/data/in/programs" 2>&1 | tr '\r' '\n' | grep -a 'MB/s,' | tail -n 1

if [ "$fail" -eq 0 ]; then
	echo "libzstd-host-test: PASS"
else
	echo "libzstd-host-test: FAIL"
	exit 1
fi
