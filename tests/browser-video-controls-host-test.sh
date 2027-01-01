#!/bin/sh
# Checks the controls of a <video> through browser --run.  Where the picture is
# smaller than the video's box, a click counts where the bar is drawn, at the
# bottom of the picture, and not below it.  The mouse drags along the track, the
# time following it, while a video that plays stands still; so it does along
# the track of an <audio>.  A finger drags along the track as well, and off it
# keeps what it does elsewhere.  The button at the right end of the bar takes
# the video into the full screen and out of it, and shows only where the
# document may go there.
# Needs ffmpeg with libx264, for the video.
# Last line: browser-video-controls-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-video-controls-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-video-controls}
name=browser-video-controls-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
ffmpeg -loglevel error -y -f lavfi -i testsrc2=size=640x360:rate=25:duration=20 -c:v libx264 -pix_fmt yuv420p -g 25 \
    "$work/video.mp4" || { echo "$name: FAIL (video)"; exit 1; }
failures=0

# page NAME STYLE: a page of the video in a box at the top left, which writes the video's events.
page() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><style>body{margin:0}video{display:block;$2}</style>
<video id="v" controls muted src="video.mp4"></video>
<script>
for (const type of ['play', 'pause', 'seeking', 'fullscreenchange'])
	v.addEventListener(type, () => console.log('EV ' + type + (type === 'seeking' ? ' ' + v.currentTime.toFixed(1) : '') +
	    (type === 'fullscreenchange' ? ' ' + (document.fullscreenElement === v) : '')));
addEventListener('unhandledrejection', () => console.log('EV unhandled'));
</script>
HTML
}

# check LABEL PAGE OPTION STEPS PATTERN: the events the steps make, in a line, against a pattern of the shell's.
check() {
	timeout 60 "$browser" --run $3 --settle-ms=1000 --steps="$4" "$work/$2.html" > "$work/log" 2>&1
	status=$?
	events=$(sed -n 's/^EV //p' "$work/log" | tr '\n' ';')
	if [ "$status" -ne 0 ]; then
		echo "FAIL: $1: the browser ended with $status"
		failures=$((failures + 1))
	fi
	case $events in
	$5)
		;;
	*)
		echo "FAIL: $1: got '$events', expected '$5'"
		failures=$((failures + 1))
		;;
	esac
}

# A page of an <audio> of ten seconds.
/usr/bin/python3 -I - "$work/audio.wav" <<'PY' || { echo "$name: FAIL (audio)"; exit 1; }
import sys
import wave

with wave.open(sys.argv[1], "wb") as stream:
    stream.setnchannels(1)
    stream.setsampwidth(1)
    stream.setframerate(8000)
    stream.writeframes(b"\x80" * 80000)
PY
cat > "$work/audio.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}audio{display:block;width:400px}</style><audio id="v" controls src="audio.wav"></audio>
<script>
for (const type of ['play', 'pause', 'seeking'])
	v.addEventListener(type, () => console.log('EV ' + type + (type === 'seeking' ? ' ' + v.currentTime.toFixed(1) : '')));
</script>
HTML

# vanish NAME WORK: a page of the video where a script does WORK as soon as a drag has begun, and each release is told.
vanish() {
	page "$1" 'width:640px;height:360px'
	cat >> "$work/$1.html" <<HTML
<div style="height:500px"></div>
<script>
const video = v;
let begun = false;
v.addEventListener('seeking', () => { if (!begun) { begun = true; $2; console.log('EV done'); } });
addEventListener('mouseup', () => console.log('EV up ' + video.isConnected + ' ' + video.controls));
</script>
HTML
}

# A document of the page's shown by another, with the full screen allowed to it and not.
for allow in fullscreen "fullscreen 'none'"; do
	file=framed
	[ "$allow" = fullscreen ] || file=refused
	printf '<!DOCTYPE html><style>body{margin:0}iframe{display:block;border:0;width:640px;height:360px}</style>%s\n' \
	    "<iframe allow=\"$allow\" src=\"exact.html\"></iframe>" > "$work/$file.html"
done

page exact 'width:640px;height:360px'
page tall 'width:640px;height:480px'
page wide 'width:900px;height:360px'

# The bar is 45 pixels high: from 315 to 360 of the picture, its track from 45 to 618 across.
check 'a click on the track' exact --no-fullscreen 'click:331,337' 'seeking 10.0;'
check 'a click on the picture' exact --no-fullscreen 'click:331,100' 'play;'
check 'a click on the play button' exact --no-fullscreen 'click:20,337' 'play;'

# The picture is 60 pixels below the top of its box, and as many above the bottom.
check 'a click on the track of a picture in a tall box' tall --no-fullscreen 'click:331,397' 'seeking 10.0;'
check 'a click on the play button of a picture in a tall box' tall --no-fullscreen 'click:20,397' 'play;'
check 'a click below the picture' tall --no-fullscreen 'click:331,450' 'play;'

# The picture is 130 pixels from the left of its box.
check 'a click on the track of a picture in a wide box' wide --no-fullscreen 'click:461,337' 'seeking 10.0;'
check 'a click on the play button of a picture in a wide box' wide --no-fullscreen 'click:150,337' 'play;'

# A press seeks, the moves follow, and the release keeps the last place, above the bar and past its ends too.
check 'a press on the track' exact --no-fullscreen 'down:100,337' 'seeking 1.9;'
check 'a drag along the track' exact --no-fullscreen 'down:100,337;move:200,337;move:400,337;up:400,337' 'seeking 1.9;*seeking 12.4;'
check 'a drag released above the bar' exact --no-fullscreen 'down:100,337;move:400,100;up:400,100' 'seeking 1.9;*seeking 12.4;'
check 'a drag past the start' exact --no-fullscreen 'down:400,337;move:5,337;up:5,337' 'seeking 12.4;*seeking 0.0;'
check 'a drag of a video that plays' exact --no-fullscreen 'click:331,100;down:100,337;move:300,337;up:300,337' \
    'play;pause;seeking 1.9;*seeking 8.9;play;'
check 'a drag of an audio' audio --no-fullscreen 'down:150,27;move:200,27;up:200,27' 'seeking 1.2;*seeking 3.9;'

# A script that takes the video, its controls or its file away ends the drag: the moves seek no more, and the release and a later press are safe.
vanish removed 'v.remove()'
vanish bare 'v.controls = false'
vanish emptied 'v.removeAttribute("src"); v.load()'
twice='down:100,337;move:200,337;move:300,337;up:300,337;down:100,337;move:200,337;up:200,337'
check 'a drag of a video that is taken out' removed --no-fullscreen "$twice" 'seeking 1.9;done;up false true;up false true;'
check 'a drag of a video whose controls go' bare --no-fullscreen "$twice" 'seeking 1.9;done;up true false;up true false;'
check 'a drag of a video whose file goes' emptied --no-fullscreen "$twice" 'seeking 1.9;done;up true true;up true true;'

# A finger takes the track where it goes down, and lets it go when it is lifted or its touch is taken away.
check 'a finger along the track' exact --no-fullscreen 'touch:1,100,337,down;touch:1,200,337,move;touch:1,400,337,move;touch:1,400,337,up' \
    'seeking 1.9;*seeking 12.4;'
check 'a tap on the track' exact --no-fullscreen 'tap:1,331,337' 'seeking 10.0;'
check 'a tap on the picture' exact --no-fullscreen 'tap:1,331,100' 'play;'
check 'a finger on a video that plays' exact --no-fullscreen 'click:331,100;touch:1,100,337,down;touch:1,300,337,move;touch:1,300,337,cancel' \
    'play;pause;seeking 1.9;*play;'
check 'a finger along an audio' audio --no-fullscreen 'touch:1,150,27,down;touch:1,200,27,move;touch:1,200,27,up' 'seeking 1.2;*seeking 3.9;'
check 'a finger on a video that is taken out' removed --no-fullscreen 'touch:1,100,337,down;touch:1,200,337,move;touch:1,300,337,move;touch:1,300,337,up' \
    'seeking 1.9;done;'
check 'a finger on a video whose controls go' bare --no-fullscreen 'touch:1,100,337,down;touch:1,200,337,move;touch:1,300,337,move;touch:1,300,337,up' \
    'seeking 1.9;done;'

# The window is 1024 by 768: the picture is 1024 by 576 in it, and its bar 72 high, from 600 to 672, with the button from 952.
check 'the full screen button' exact '' 'click:618,337' 'fullscreenchange true;'
check 'the button again' exact '' 'click:618,337;click:988,636' 'fullscreenchange true;fullscreenchange false;'
check 'the track in the full screen' exact '' 'click:618,337;click:503,636' 'fullscreenchange true;seeking 10.0;'
check 'below the picture in the full screen' exact '' 'click:618,337;click:988,720' 'fullscreenchange true;play;'
check 'the track beside the button' exact '' 'click:314,337' 'seeking 10.0;'
check 'a tap on the button' exact '' 'tap:1,618,337' 'fullscreenchange true;'
check 'the button of a framed video' framed '' 'click:618,337' 'fullscreenchange true;'
check 'no button in a frame that may not' refused '' 'click:331,337' 'seeking 10.0;'
check 'no button in a program with no full screen' exact --no-fullscreen 'click:618,337' 'seeking 20.0;'

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($failures)"
exit 1
