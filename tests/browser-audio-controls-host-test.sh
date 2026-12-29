#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-audio-controls-host-test.c against it, from the top of the tree.
# Generates a two-second silent WAVE file locally without ffmpeg, and runs two
# loopback HTTP servers on 127.0.0.1 for cross-origin iframe checks.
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
server=

cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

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

# Starts two loopback HTTP servers on distinct ports (distinct origins on 127.0.0.1).
: > "$out/ports"
/usr/bin/python3 -I - "$out" 2>"$out/server.log" <<'PY' &
import http.server
import sys
import threading

WORK = sys.argv[1]
WAV = open(WORK + "/silence.wav", "rb").read()
PORT_B = 0


class HandlerA(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = (
            "<!DOCTYPE html><meta charset=utf-8>"
            "<style>body{margin:0;background:#ffffff}iframe{display:block;border:0;width:360px;height:100px}</style>"
            "<body><iframe src='http://127.0.0.1:%d/child.html'></iframe>"
            "<script>addEventListener('message',function(e){console.log(e.data);});</script></body>"
            % PORT_B
        ).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


class HandlerB(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path.startswith("/silence.wav"):
            self.send_response(200)
            self.send_header("Content-Type", "audio/wav")
            self.send_header("Content-Length", str(len(WAV)))
            self.end_headers()
            self.wfile.write(WAV)
            return
        body = (
            "<!DOCTYPE html><meta charset=utf-8>"
            "<style>body{margin:0;background:#ffffff}</style>"
            "<body><audio id=a controls src='/silence.wav'></audio>"
            "<script>"
            "var a=document.getElementById('a');"
            "function report(){if(a.readyState>=1){var r=a.getBoundingClientRect();"
            "parent.postMessage('REMOTE_READY '+Math.round(r.width)+'x'+Math.round(r.height),'*');}}"
            "a.addEventListener('loadedmetadata',report);"
            "a.addEventListener('play',function(){parent.postMessage('REMOTE_PLAYED','*');});"
            "setInterval(report,50);"
            "</script></body>"
        ).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


srv_b = http.server.ThreadingHTTPServer(("127.0.0.1", 0), HandlerB)
PORT_B = srv_b.server_port
srv_a = http.server.ThreadingHTTPServer(("127.0.0.1", 0), HandlerA)
with open(WORK + "/ports", "w") as stream:
    stream.write("%d %d\n" % (srv_a.server_port, srv_b.server_port))
t_b = threading.Thread(target=srv_b.serve_forever, daemon=True)
t_b.start()
srv_a.serve_forever()
PY
server=$!

port_a=
port_b=
for unused in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
	if [ -s "$out/ports" ]; then
		read -r port_a port_b < "$out/ports"
		break
	fi
	sleep 0.1
done
[ -n "$port_a" ] && [ -n "$port_b" ] || { echo "$name: FAIL (server)"; exit 1; }

XDG_DATA_HOME=$out timeout 120 "$out/test" "$out" "$port_a" "$port_b"
