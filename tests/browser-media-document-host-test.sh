#!/bin/sh
# Checks, on the Linux host, the documents made around a picture, a sound or
# a video opened by itself: a local file and an HTTP response show an <img> or
# a <video controls>, the response is asked for once (an empty one too), names
# from outside are text only, what cannot be shown or played says so, and the
# page's img-src still stops every other picture.  The media are made with the host's
# ffmpeg.  Then builds
# tests/browser-media-document-host-test.c with the engine's objects and runs
# it against the same server.
# Last line: browser-media-document-host-test: PASS or FAIL.
#   sh tests/browser-media-document-host-test.sh [WORK_DIR]
# BUILD is the engine's build directory (build/browser-linux); SANITIZE=address
# builds with the sanitizer (give it a build directory of its own).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-media-document-host-test
build=${BUILD:-build/browser-linux}
sanitize=${SANITIZE:-}
work=${1:-$root/build/tmp/browser-media-document}
browser=$build/bin/browser
mkdir -p "$work" || exit 1
server=
failed=0

# The media: a second of a tone, and a second of a red video.
ff() {
	ffmpeg -hide_banner -loglevel error -nostdin -y "$@" || { echo "$name: FAIL (ffmpeg)"; exit 1; }
}
ff -f lavfi -i sine=frequency=440:duration=1 "$work/tone.wav"
ff -f lavfi -i sine=frequency=440:duration=1 -c:a flac "$work/tone.flac"
ff -f lavfi -i sine=frequency=440:duration=1 -c:a libmp3lame -id3v2_version 0 -f mp3 "$work/bare.mp3"
ff -f lavfi -i sine=frequency=440:duration=1 -c:a libmp3lame -metadata title=Tone -f mp3 "$work/tagged.mp3"
ff -f lavfi -i color=c=0xff0000:s=160x120:r=10:d=1 -c:v libx264 -profile:v baseline -pix_fmt yuv420p "$work/clip.mp4"

make -f apps/browser/linux/Makefile -j4 CC="${CC:-cc}" MIKUSCAPE_LINUX_BUILD="$build" \
    MIKUSCAPE_LINUX_SANITIZE="$sanitize" browser >"$work/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $work/make.log)"; exit 1; }
extra=
if [ -n "$sanitize" ]; then
	extra="-fsanitize=$sanitize -fno-omit-frame-pointer"
	case $(${CC:-cc} --version | head -n 1) in
	*clang*)
		# The shared runtime, which the engine's objects need, is beside the compiler.
		extra="$extra -shared-libsan"
		runtime=$(${CC:-cc} -print-file-name="libclang_rt.$([ "$sanitize" = address ] && echo asan || echo "$sanitize")-$(uname -m).so")
		export LD_LIBRARY_PATH="$(dirname -- "$runtime")"
		;;
	esac
	# The leaks of the libraries the engine links are not what this test is about.
	export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}"
fi

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

: > "$work/port"
: > "$work/requests.log"
/usr/bin/python3 -I - "$work" 2> "$work/server.log" <<'PY' &
import base64
import http.server
import struct
import sys
import zlib

WORK = sys.argv[1]


def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))


def png(width, height):
    raw = (b"\0" + b"\xff\0\0" * width) * height
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def made(name):
    with open(WORK + "/" + name, "rb") as stream:
        return stream.read()


RED = png(40, 20)
TONE = made("tone.wav")
FLAC = made("tone.flac")
BARE_MP3 = made("bare.mp3")
TAGGED_MP3 = made("tagged.mp3")
CLIP = made("clip.mp4")
BIG = png(3000, 2000)
JPEG = base64.b64decode(
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAMCAgMCAgMDAwMEAwMEBQgFBQQEBQoHBwYIDAoMDAsKCwsNDhIQDQ4RDgsLEBYQERMU"
    "FRUVDA8XGBYUGBIUFRT/2wBDAQMEBAUEBQkFBQkUDQsNFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQU"
    "FBQUFBQUFBT/wAARCAAIAAgDASIAAhEBAxEB/8QAHwAAAQUBAQEBAQEAAAAAAAAAAAECAwQFBgcICQoL/8QAtRAAAgEDAwIEAwUF"
    "BAQAAAF9AQIDAAQRBRIhMUEGE1FhByJxFDKBkaEII0KxwRVS0fAkM2JyggkKFhcYGRolJicoKSo0NTY3ODk6Q0RFRkdISUpTVFVW"
    "V1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5usLDxMXGx8jJytLT1NXW19jZ2uHi"
    "4+Tl5ufo6erx8vP09fb3+Pn6/8QAHwEAAwEBAQEBAQEBAQAAAAAAAAECAwQFBgcICQoL/8QAtREAAgECBAQDBAcFBAQAAQJ3AAEC"
    "AxEEBSExBhJBUQdhcRMiMoEIFEKRobHBCSMzUvAVYnLRChYkNOEl8RcYGRomJygpKjU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVm"
    "Z2hpanN0dXZ3eHl6goOEhYaHiImKkpOUlZaXmJmaoqOkpaanqKmqsrO0tba3uLm6wsPExcbHyMnK0tPU1dbX2Nna4uPk5ebn6Onq"
    "8vP09fb3+Pn6/9oADAMBAAIRAxEAPwD50ooor8MP9Uz/2Q==")

with open(WORK + "/red.png", "wb") as stream:
    stream.write(RED)

IMG = {"Content-Type": "image/png"}
PAGES = {
    "/noext": (IMG, RED),
    "/bare": ({}, RED),
    "/pix.jpg": ({"Content-Type": "image/jpeg"}, JPEG),
    "/big.png": (IMG, BIG),
    "/csp.png": ({"Content-Type": "image/png", "Content-Security-Policy": "sandbox; default-src 'none'"}, RED),
    "/broken.png": (IMG, b"\x89PNG\r\n\x1a\nnonsense"),
    "/x.avif": ({"Content-Type": "image/avif"}, b"\0\0\0\x1cftypavif\0\0\0\0mif1miaf"),
    "/html.png": (IMG, b"<!DOCTYPE html><h1>x</h1><script>console.log('ran')</script>"),
    "/text.txt": ({"Content-Type": "text/plain"}, b"plain words"),
    "/data.json": ({"Content-Type": "application/json"}, b"{\"a\": 1}"),
    "/vector.svg": ({"Content-Type": "image/svg+xml"}, b"<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4'/>"),
    "/other.html": ({"Content-Type": "text/html"}, b"<!DOCTYPE html><p>other"),
    "/blocked.html": ({"Content-Type": "text/html", "Content-Security-Policy": "img-src 'none'"},
                      b"<!DOCTYPE html><img src=/refused.png onerror=\"console.log('CHK refused')\">"),
    "/post.html": ({"Content-Type": "text/html"},
                   b"<!DOCTYPE html><form method=post action=/posted></form>"
                   b"<script>onload = function () { setTimeout(function () { document.forms[0].submit(); }, 10); };</script>"),
    "/frame.html": ({"Content-Type": "text/html"}, None),
    "/same.html": ({"Content-Type": "text/html"}, b"<!DOCTYPE html><body style=margin:0><iframe src=/pix.png></iframe>"),
    "/same-media.html": ({"Content-Type": "text/html"}, b"<!DOCTYPE html><iframe src=/framed.wav></iframe>"),
    "/tone.wav": ({"Content-Type": "audio/wav"}, TONE),
    "/clip.mp4": ({"Content-Type": "video/mp4"}, CLIP),
    "/bare-tone": ({}, TONE),
    "/bare-mp3": ({}, BARE_MP3),
    "/tagged-mp3": ({}, TAGGED_MP3),
    "/tone.mp3": ({"Content-Type": "audio/mpeg"}, TAGGED_MP3),
    "/bare-clip": ({}, CLIP),
    "/tone.ogg": ({"Content-Type": "application/ogg"}, b"OggS nothing more"),
    "/csp.wav": ({"Content-Type": "audio/wav", "Content-Security-Policy": "sandbox; default-src 'none'"}, TONE),
    "/view.wav": ({"Content-Type": "audio/wav"}, TONE),
    "/tone.flac": ({"Content-Type": "audio/flac"}, FLAC),
    "/tone-x.flac": ({"Content-Type": "audio/x-flac"}, FLAC),
    "/view.flac": ({"Content-Type": "audio/flac"}, FLAC),
    "/view.mp4": ({"Content-Type": "video/mp4"}, CLIP),
    "/framed.wav": ({"Content-Type": "audio/wav"}, TONE),
    "/empty.mp4": ({"Content-Type": "video/mp4"}, b""),
    "/empty.wav": ({"Content-Type": "audio/wav"}, b""),
    "/empty-view.mp4": ({"Content-Type": "video/mp4"}, b""),
    "/empty-post.html": ({"Content-Type": "text/html"},
                         b"<!DOCTYPE html><form method=post action=/posted-empty></form>"
                         b"<script>onload = function () { setTimeout(function () { document.forms[0].submit(); }, 10); };</script>"),
}


class Handler(http.server.BaseHTTPRequestHandler):
    def answer(self, headers, body):
        self.send_response(200)
        for name, value in headers.items():
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)))
        # The page kept for Back may be kept; every other answer is asked for again each time.
        if self.path != "/back.png":
            self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def note(self):
        with open(WORK + "/requests.log", "a") as stream:
            stream.write("%s %s\n" % (self.command, self.path))
            if self.headers.get("Range") is not None:
                stream.write("RANGE %s %s\n" % (self.path, self.headers.get("Range")))

    def do_POST(self):
        self.note()
        self.rfile.read(int(self.headers.get("Content-Length", "0")))
        if self.path == "/posted-empty":
            self.answer({"Content-Type": "video/mp4"}, b"")
            return
        self.answer(IMG, RED)

    def do_GET(self):
        self.note()
        path = self.path.split("?")[0]
        if path == "/frame.html":
            other = "http://localhost:%d/remote.png" % self.server.server_port
            self.answer({"Content-Type": "text/html"},
                        ("<!DOCTYPE html><body style=margin:0><iframe style=border:0 src=%s></iframe>" % other).encode())
            return
        if path in PAGES:
            headers, body = PAGES[path]
            self.answer(headers, body)
            return
        # Every other name of a png is the picture and of a wav the sound, so that names of any kind can be asked for.
        if path.endswith(".wav"):
            self.answer({"Content-Type": "audio/wav"}, TONE)
            return
        self.answer(IMG, RED)

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
with open(WORK + "/port", "w") as stream:
    stream.write("%d\n" % server.server_port)
server.serve_forever()
PY
server=$!
port=
for unused in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25; do
	port=$(cat "$work/port")
	[ -n "$port" ] && break
	sleep 0.2
done
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }
base=http://127.0.0.1:$port

# Reports one check.
result() {
	if [ "$1" -eq 0 ]; then
		echo "PASS $2"
	else
		echo "FAIL $2"
		failed=1
	fi
}

# Dumps a page's DOM into a file.
dump() {
	timeout 60 "$browser" --dump=dom "$2" > "$work/$1.dom" 2> "$work/$1.err"
}

# The title line of a dump.
title() {
	sed -n '/<title>$/{n;s/^|  *"\(.*\)"$/\1/p;}' "$work/$1.dom"
}

# Counts the requests of a path in the server's log.
requests() {
	grep -c -- "^$1 $2\$" "$work/requests.log"
}

# A dump holds one <img> and no text written out.
picture() {
	[ "$(grep -c '<img>$' "$work/$1.dom")" -eq 1 ] && ! grep -q '<pre>' "$work/$1.dom"
}

# Local files: with an extension, a JPEG, and without one.
cp "$work/red.png" "$work/pix.png"
cp "$work/red.png" "$work/no-extension"
dump file-png "$work/pix.png"
picture file-png && [ "$(title file-png)" = "pix.png (40×20)" ]
result $? "a local png"
dump file-bare "$work/no-extension"
picture file-bare && [ "$(title file-bare)" = "no-extension (40×20)" ]
result $? "a local picture with no extension"

# Names from outside are text in the title and an attribute, nothing more.
odd='"><script>&a.png'
cp "$work/red.png" "$work/$odd"
dump file-odd "$work/$odd"
picture file-odd && ! grep -q '<script>$' "$work/file-odd.dom" && [ "$(title file-odd)" = "$odd (40×20)" ]
result $? "a local name with markup in it"
cp "$work/red.png" "$work/日本.png"
dump file-utf8 "$work/日本.png"
picture file-utf8 && [ "$(title file-utf8)" = "日本.png (40×20)" ]
result $? "a local name in Japanese"

# Responses: each asked for once.
for path in /pix.png /noext /bare /pix.jpg /csp.png; do
	id=http$(echo "$path" | tr '/.' '--')
	dump "$id" "$base$path"
	picture "$id" && [ "$(requests GET "$path")" -eq 1 ]
	result $? "one request for $path"
done
[ "$(title http-pix-jpg)" = "pix.jpg (8×8)" ]
result $? "a jpeg's size in the title"
dump http-percent "$base/%22%3E%3Cimg%20x.png"
picture http-percent && [ "$(title http-percent)" = '"><img x.png (40×20)' ]
result $? "a percent-encoded name is text"

# What cannot be shown says so, and HTML that says it is a picture is not read as HTML.
for path in /broken.png /x.avif /html.png; do
	id=bad$(echo "$path" | tr '/.' '--')
	dump "$id" "$base$path"
	grep -q '<p>$' "$work/$id.dom" && grep -q 'This picture cannot be shown: ' "$work/$id.dom" &&
	    ! grep -q '<img>$\|<pre>\|<h1>\|<script>$' "$work/$id.dom" && ! grep -q 'ran' "$work/$id.err"
	result $? "a message for $path"
done

# The other types are as before.
dump vector "$base/vector.svg"
grep -q '<svg svg>$' "$work/vector.dom"
result $? "an svg is an svg document"
dump text "$base/text.txt"
grep -q '<pre>$' "$work/text.dom"
result $? "a text is a text"
dump json "$base/data.json"
grep -q '<pre>$' "$work/json.dom"
result $? "json is a text"

# A page whose policy forbids pictures asks for none.
timeout 60 "$browser" --run --async --settle-ms=5000 "$base/blocked.html" > "$work/blocked.out" 2>&1
grep -q 'CHK refused' "$work/blocked.out" && [ "$(requests GET /refused.png)" -eq 0 ]
result $? "img-src 'none' still refuses"

# Drawn: a picture larger than the window is made to fit it, its shape kept, on the dark ground.
timeout 60 "$browser" --render --output="$work/big.ppm" --width=500 --height=700 "$base/big.png" 2> "$work/big.err"
/usr/bin/python3 -I - "$work/big.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 500 * 700 * 3:]
at = lambda x, y: tuple(pixels[(y * 500 + x) * 3:(y * 500 + x) * 3 + 3])
red = (255, 0, 0)
ground = (14, 14, 14)
ok = at(2, 350) == red and at(497, 350) == red and at(250, 190) == red and at(250, 510) == red
ok = ok and at(250, 170) == ground and at(250, 530) == ground
sys.exit(0 if ok else 1)
PY
result $? "a large picture fits the window"
[ "$(requests GET /big.png)" -eq 1 ]
result $? "one request for the large picture"

# A frame's picture is at the frame's corner in its own size, on what is behind the frame: in one of another origin on a
# thread of its own, and in one on the page's thread.
corner() {
	timeout 60 "$browser" --render --threads --output="$work/$1.ppm" --width=300 --height=200 "$base/$1.html" 2> "$work/$1.err"
	/usr/bin/python3 -I - "$work/$1.ppm" "$2" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
edge = int(sys.argv[2])
pixels = data[len(data) - 300 * 200 * 3:]
at = lambda x, y: tuple(pixels[((y + edge) * 300 + x + edge) * 3:((y + edge) * 300 + x + edge) * 3 + 3])
red = (255, 0, 0)
white = (255, 255, 255)
sys.exit(0 if at(1, 1) == red and at(38, 18) == red and at(42, 10) == white and at(150, 75) == white else 1)
PY
}
corner frame 0
result $? "a frame of another origin shows the picture"
[ "$(requests GET /remote.png)" -eq 1 ]
result $? "one request for the frame's picture"
before=$(requests GET /pix.png)
corner same 2
result $? "a frame on the page's thread shows the picture"
[ "$(requests GET /pix.png)" -eq $((before + 1)) ]
result $? "one request for the picture of a frame on the page's thread"

# A sound and a video: each a <video controls> of its own address, asked for once and whole.
player() {
	[ "$(grep -c '<video>$' "$work/$1.dom")" -eq 1 ] && grep -q '  controls=""$' "$work/$1.dom" &&
	    grep -q '  autoplay=""$' "$work/$1.dom" && ! grep -q '<pre>\|<img>$' "$work/$1.dom"
}
# An MP3 with an ID3 tag and one without are told by their bytes.
grep -q '^ID3' "$work/tagged.mp3" && ! head -c 3 "$work/bare.mp3" | grep -q ID3
result $? "the MP3 files with and without a tag"
for path in /tone.wav /clip.mp4 /bare-tone /bare-clip /tone.ogg /csp.wav /tone.mp3 /bare-mp3 /tagged-mp3 /tone.flac /tone-x.flac; do
	id=media$(echo "$path" | tr '/.' '--')
	dump "$id" "$base$path"
	player "$id" && [ "$(requests GET "$path")" -eq 1 ]
	result $? "a player and one request for $path"
done
dump media-percent "$base/%22%3E%3Cimg%20x.wav"
player media-percent && [ "$(title media-percent)" = '"><img x.wav' ]
result $? "a percent-encoded name of a sound is text"

# A response with no byte of media: a message and no element, asked for once.
for path in /empty.mp4 /empty.wav; do
	id=empty$(echo "$path" | tr '/.' '--')
	dump "$id" "$base$path"
	grep -q 'This file cannot be played: empty\.' "$work/$id.dom" && ! grep -q '<video>$\|<pre>' "$work/$id.dom" &&
	    [ "$(requests GET "$path")" -eq 1 ]
	result $? "a message and one request for $path"
done

# Local media: found by the extension, also when nothing in the bytes says what they are.
cp "$work/clip.mp4" "$work/$odd.mp4"
cp "$work/red.png" "$work/broken-type.flac"
for file in tone.wav bare.mp3 tone.flac clip.mp4 "$odd.mp4" broken-type.flac; do
	dump local-media "$work/$file"
	player local-media
	result $? "a player for the local $file"
done
printf 'plain words\n' > "$work/broken.png.d.png"
dump local-broken "$work/broken.png.d.png"
grep -q 'This picture cannot be shown: ' "$work/local-broken.dom" && ! grep -q '<pre>' "$work/local-broken.dom"
result $? "a local text named png says it cannot be shown"
for path in /threads.png /threads.wav; do
	timeout 60 "$browser" --dump=dom --threads "$base$path" > "$work/threads.dom" 2> "$work/threads.err"
	grep -q '<img>$\|<video>$' "$work/threads.dom" && [ "$(requests GET "$path")" -eq 1 ]
	result $? "one request for $path with threads"
done
dump same-media "$base/same-media.html"
! grep -q '<video>$' "$work/same-media.dom"
result $? "a frame on the page's thread stays empty for a sound"

# The engine's objects and the C checks.
# WebGL's and WebGPU's objects are left out: they need EGL or a GPU.  bind/webgl-none.c and webgpu-none.c answer what the others ask of them.
objects=$(make -n -W userland/desktop/libbrowser/base/vector.c -f apps/browser/linux/Makefile CC="${CC:-cc}" \
    MIKUSCAPE_LINUX_BUILD="$build" MIKUSCAPE_LINUX_SANITIZE="$sanitize" browser |
    grep -- '-soname,libbrowser.so' | tr ' ' '\n' | grep '\.o$' | grep -vE '/webgl/|/bind/webg(l|pu)(-[a-z]+)?\.o$')
[ -n "$objects" ] || { echo "$name: FAIL (the engine's objects were not found)"; exit 1; }
. "$root/tests/browser-host-heap.sh"
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }
# The object list is split into words on purpose.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $extra $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
    tests/browser-media-document-host-test.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
    -L"$build/lib" -ltruetype -ljpeg -lpng -lz -lgif -lzed-egl -lzed-gles -l:libvulkan.so.1 -Wl,-rpath,"$PWD/$build/lib" \
    -Wl,-rpath-link,"$build/lib" -lm -ldl -lpthread -o "$work/test" 2>"$work/link.log" ||
	{ echo "$name: FAIL (build, see $work/link.log)"; exit 1; }
timeout 300 "$work/test" "$port" "$work" > "$work/c.out" 2>&1
status=$?
cat "$work/c.out"
result "$status" "the C checks"

# Nothing the policy refused was asked for, the pictures the documents were made around never were, the one kept for
# Back was asked for once, and a POST's response was not asked for again.
! grep -q -- '?other-\|?frame-\|?opened-\|GET /kept' "$work/requests.log"
result $? "no refused or given file was asked for"
[ "$(requests GET /view.wav)" -eq 1 ] && [ "$(requests GET /view.mp4)" -eq 1 ] && [ "$(requests GET /view.flac)" -eq 1 ]
result $? "one request for each media of a view"
# A frame's own document is not given the response it came with, so its media asks for it in parts.
! grep '^RANGE ' "$work/requests.log" | grep -v '?again \|/framed\.wav ' | grep -q .
result $? "no media of a view was asked for in parts"
[ "$(grep -c '^GET /clip\.mp4?again$' "$work/requests.log")" -ge 2 ]
result $? "the video compared was fetched"
[ "$(requests GET /empty-view.mp4)" -eq 1 ]
result $? "one request for an empty media in a view"
[ "$(requests POST /posted-empty)" -eq 1 ] && [ "$(requests GET /posted-empty)" -eq 0 ]
result $? "one POST for a POST's empty media"
[ "$(requests GET /back.png)" -eq 1 ]
result $? "one request for the picture kept for Back"
[ "$(requests POST /posted)" -eq 1 ] && [ "$(requests GET /posted)" -eq 0 ]
result $? "one POST for a POST's picture"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
