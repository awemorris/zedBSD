#!/bin/sh
# Builds and runs tests/browser-mse-vp9-host-test.c, under ASan and UBSan: a
# SourceBuffer's store (libbrowser's page/mse.c) as the feed of libmedia's
# engine, over a Vulkan Video runtime of the test's own, on VP9 in WebM that
# ffmpeg makes.  No Vulkan library is needed.
#
#   sh tests/browser-mse-vp9-host-test.sh [OUTDIR]
#
# The last line is `browser-mse-vp9-host-test: PASS (N checks)` or FAIL;
# exits 2 if it cannot build.  Needs ffmpeg with libvpx-vp9 and libopus.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/browser-mse-vp9-host-test}
CC=${CC:-cc}
name=browser-mse-vp9-host-test

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/inc/uapi" "$OUT/include" "$OUT/obj" "$ROOT/build/tmp" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
TMPDIR=${TMPDIR:-$ROOT/build/tmp}
export TMPDIR
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
# The headers of the tree's Vulkan, which libmedia is written against, in a
# directory of their own so that the C library's do not hide the host's.
if [ ! -e "$OUT/include/vulkan" ]; then
	ln -s "$ROOT/include/libc/vulkan" "$OUT/include/vulkan" || exit 2
fi
work=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

# made NAME OPTIONS...: a file the test reads.
made() {
	file=$1
	shift
	timeout 300 ffmpeg -v error -y "$@" "$work/$file" || exit 2
}

# Ten pictures of VP9 at 30 a second, with one key frame.
vp9="-frames:v 10 -c:v libvpx-vp9 -deadline realtime -cpu-used 8 -g 30 -b:v 300k -f webm"
made small.webm -f lavfi -i "testsrc2=size=640x360:rate=30" $vp9
made large.webm -f lavfi -i "testsrc2=size=1280x720:rate=30" $vp9
# The small pictures with a key frame at the first and at the sixth.
made keys.webm -f lavfi -i "testsrc2=size=640x360:rate=30" $vp9 -g 5 -keyint_min 5
# The same pictures with Opus sound.
made av.webm -f lavfi -i "testsrc2=size=640x360:rate=30" -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=0.34" \
    -ac 2 -c:a libopus $vp9

cd "$ROOT" || exit 2
U=userland/desktop
sources=$(printf 'include userland/desktop/libmedia/sources.mk\nall:\n\t@echo $(filter-out %%/video/vkvideo-runtime.c,$(LIBMEDIA_SOURCES))\n' | make -s -f -)
[ -n "$sources" ] || { echo "$name: FAIL (sources)"; exit 2; }
strict="tests/browser-mse-vp9-host-test.c tests/browser-vp9-fake-runtime.c $U/libbrowser/page/mse.c $U/libbrowser/base/media-type.c"
others="$U/libbrowser/base/ranges.c $U/libbrowser/base/thread.c userland/tests/browser-threads/threads-posix.c"
for file in $sources; do
	case " $others " in
	*" $file "*) ;;
	*) others="$others $file" ;;
	esac
done

flags="-std=gnu17 -D_GNU_SOURCE -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
    -I$OUT/inc -I. -I$U/libmedia -I$U/libbrowser -Iapps/keiland/include -I$OUT/include -idirafter include"
compile() {
	compile_warnings=$1
	shift
	for file in $@; do
		printf '%s\n' "$file"
	done | xargs -P 3 -I @SRC@ sh -c '"$1" $2 $3 -c "$5" -o "$4/$(printf %s "$5" | tr / -).o"' \
	    compile "$CC" "$(echo $flags)" "$compile_warnings" "$OUT/obj" @SRC@
}
compile "-Wall -Wextra -Werror -Wno-format-truncation" $strict || { echo "$name: FAIL (build)"; exit 2; }
compile -w $others || { echo "$name: FAIL (build)"; exit 2; }
objects=
for file in $strict $others; do
	objects="$objects $OUT/obj/$(printf %s "$file" | tr / -).o"
done
"$CC" -fsanitize=address,undefined $objects -lpthread -ldl -lm -o "$OUT/$name" ||
	{ echo "$name: FAIL (build)"; exit 2; }

UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 timeout 600 "$OUT/$name" "$work" >"$OUT/run.log" 2>&1
status=$?
grep -v '^MEDIA ' "$OUT/run.log" | tail -n 45
exit $status
