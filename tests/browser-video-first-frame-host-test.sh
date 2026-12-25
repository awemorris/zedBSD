#!/bin/sh
# Builds libbrowser for the Linux host and checks a video whose pictures come before the page's first frame
# (tests/browser-video-first-frame-host-test.c).  The video is made with the host's ffmpeg.
# Last line: PASS, FAIL or UNDECIDED.
#   sh tests/browser-video-first-frame-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-video-first-frame}
mkdir -p "$out"
out=$(cd "$out" && pwd)
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j"${JOBS:-4}" browser > "$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
ffmpeg -hide_banner -loglevel error -nostdin -y -f lavfi -i color=c=0x2060c0:s=320x240:r=10:d=8 -c:v libx264 \
    -profile:v baseline -pix_fmt yuv420p -g 10 -movflags +faststart "$out/video.mp4" || { echo "FAIL (ffmpeg)"; exit 1; }

# The page starts the video at its top; the rest of it is long, so that its first layout takes longer than the video's opening.
{
	echo '<!DOCTYPE html><html><body style="margin:0;background:#ffffff">'
	echo '<video id="v" muted preload="auto" src="video.mp4" width="320" height="240" style="display:block"></video>'
	echo '<script>document.getElementById("v").play();</script>'
	awk 'BEGIN { for (i = 0; i < 20000; i++) printf "<div><p>row %d <b>bold</b> of the text that is laid out</p></div>\n", i }'
	echo '</body></html>'
} > "$out/page.html"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Iapps/keiland/include -I. \
    tests/browser-video-first-frame-host-test.c userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" || { echo "FAIL (build)"; exit 1; }
XDG_DATA_HOME=$out timeout 60 "$out/test" "$out/page.html" 2060c0
