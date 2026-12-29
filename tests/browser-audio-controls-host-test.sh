#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-audio-controls-host-test.c against it, from the top of the tree.
# Generates a two-second silent WAVE file locally without ffmpeg or network access.
# Last line: browser-audio-controls-host-test: PASS or FAIL.
#   sh tests/browser-audio-controls-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-audio-controls-host-test
out=${1:-build/tmp/browser-audio-controls}
mkdir -p "$out" || exit 1
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
build=${BUILD:-build/browser-linux}
lib=$build/lib

# Two seconds of silence: 8000 Hz, mono, 8-bit unsigned PCM.
/usr/bin/python3 -I - "$out/silence.wav" <<'PY' || { echo "$name: FAIL (wav)"; exit 1; }
import sys
import wave

with wave.open(sys.argv[1], "wb") as stream:
    stream.setnchannels(1)
    stream.setsampwidth(1)
    stream.setframerate(8000)
    stream.writeframes(b"\x80" * 16000)
PY

ZEDBSD_DIRECT_PYTHON=1 make -f apps/browser/linux/Makefile -j"${JOBS:-4}" CC="${CC:-cc}" \
    MIKUSCAPE_LINUX_BUILD="$build" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }

${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-audio-controls-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "$name: FAIL (test build)"; exit 1; }

XDG_DATA_HOME=$out timeout 120 "$out/test" "$out"
