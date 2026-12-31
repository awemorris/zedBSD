#!/bin/sh
# Checks that a video whose MP4 track header turns the picture (a phone's
# upright recording) is shown turned: its size, the pictures of a <video> and
# of one fed by MSE, and the pictures canvas 2D and WebGL take of it.  Each
# rotation is drawn three ways: by the CPU, with WebGL on the GPU, and by the
# GPU's shader from the picture's planes.
# Needs ffmpeg and a Vulkan driver (VK_DRIVER_FILES, lavapipe's by default).
# Last line: browser-video-turn-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-video-turn-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-video-turn}
name=browser-video-turn-host-test
font=${FONT:-/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf}
VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
export VK_DRIVER_FILES
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
command -v ffmpeg >/dev/null 2>&1 || { echo "$name: FAIL (no ffmpeg)"; exit 1; }
mkdir -p "$work" || exit 1

# The corners of the picture as stored: red top left, green top right, blue
# bottom right, white bottom left.  f<r>.mp4 is the fragmented file MSE takes.
picture="color=c=black:s=320x180:r=10:d=2"
picture="$picture,drawbox=x=0:y=0:w=80:h=45:c=red:t=fill"
picture="$picture,drawbox=x=240:y=0:w=80:h=45:c=green:t=fill"
picture="$picture,drawbox=x=240:y=135:w=80:h=45:c=blue:t=fill"
picture="$picture,drawbox=x=0:y=135:w=80:h=45:c=white:t=fill"
ffmpeg -v error -y -f lavfi -i "$picture" -threads 4 -c:v libx264 -g 10 -pix_fmt yuv420p "$work/base.mp4" ||
	{ echo "$name: FAIL (media)"; exit 1; }
for rotation in 0 90 180 270; do
	ffmpeg -v error -y -display_rotation $rotation -i "$work/base.mp4" -c copy "$work/r$rotation.mp4" ||
		{ echo "$name: FAIL (media)"; exit 1; }
	ffmpeg -v error -y -display_rotation $rotation -i "$work/base.mp4" -c copy \
		-movflags +frag_keyframe+empty_moov+default_base_moof "$work/f$rotation.mp4" ||
		{ echo "$name: FAIL (media)"; exit 1; }
	/usr/bin/python3 -I tests/browser-video-turn-page.py "$work" $rotation > "$work/p$rotation.html" ||
		{ echo "$name: FAIL (page)"; exit 1; }
done

status=0

# Fails the check $1 unless the file $2 has the line $3.
expect() {
	if ! grep -q -x -F "$3" "$2"; then
		echo "FAIL $1: no line '$3'"
		status=1
	fi
}

# ffmpeg's rotation is anticlockwise: 270 turns the picture one quarter turn
# clockwise.  The size and the corners expected, clockwise from the top left.
for rotation in 0 270 180 90; do
	case $rotation in
	0)   width=320; height=180; corners="100 000 001 111" ;;
	270) width=180; height=320; corners="111 100 000 001" ;;
	180) width=320; height=180; corners="001 111 100 000" ;;
	90)  width=180; height=320; corners="000 001 111 100" ;;
	esac

	for mode in render gpu-first render-gpu; do
		case $mode in
		render)     options="--render" ;;
		gpu-first)  options="--render --gpu-first" ;;
		render-gpu) options="--render-gpu" ;;
		esac

		label="rotation $rotation $mode"
		out=$work/$mode-$rotation
		# shellcheck disable=SC2086
		BROWSER_WEBGL=1 timeout 60 "$browser" $options --threads --stats --output="$out.ppm" \
			--width=1000 --height=340 --settle-ms=3000 --font="$font" "$work/p$rotation.html" \
			> "$out.log" 2>&1 || { echo "FAIL $label: browser"; status=1; continue; }
		grep -o 'TURN .*' "$out.log" > "$out.turn"

		expect "$label" "$out.turn" "TURN size ${width}x${height} mse ${width}x${height}"
		expect "$label" "$out.turn" "TURN canvas $corners"
		if [ $mode = gpu-first ]; then
			expect "$label" "$out.turn" "TURN webgl $corners error 0"
		fi

		# The shader drew the pictures from their planes.
		if [ $mode = render-gpu ]; then
			grep -q 'gpu\.video\.pictures\.count=[1-9]' "$out.log" ||
				{ echo "FAIL $label: no picture drawn from planes"; status=1; }
		fi

		# What the two videos show: the corners of the picture drawn.
		if [ $mode != gpu-first ]; then
			/usr/bin/python3 -I - "$out.ppm" $width $height "$corners" <<'PY' || { echo "FAIL $label: picture"; status=1; }
import sys

path, width, height, want = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
data = open(path, "rb").read()
header = data.split(b"\n", 3)
columns = int(header[1].split()[0])
pixels = header[3]
failed = False
for origin in (0, 330):
    places = [(10, 10), (width - 10, 10), (width - 10, height - 10), (10, height - 10)]
    seen = []
    for x, y in places:
        offset = (y * columns + origin + x) * 3
        seen.append("".join("1" if value > 200 else "0" for value in pixels[offset:offset + 3]))
    if " ".join(seen) != want:
        print("video at %d: corners %s, expected %s" % (origin, " ".join(seen), want))
        failed = True
sys.exit(1 if failed else 0)
PY
		fi
	done
done

if [ $status -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
