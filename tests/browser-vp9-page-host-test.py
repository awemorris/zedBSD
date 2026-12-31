#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""VP9 in the browser's pages, on a headless weston with pages served on the loopback.

  browser-vp9-page-host-test.py --plain PROGRAM --fake PROGRAM --out DIR

"none": the plain Linux build with no BROWSER_VP9, which asks no hardware and
refuses every VP9 type.  "fail": the plain build with BROWSER_VP9=1, where VP9
types are taken but the decoder cannot be opened: the element's error comes,
and inside its event the types refuse VP9, and the page plays H.264 instead.
"play": a build whose Vulkan Video runtime is tests/browser-vp9-fake-runtime.c
(pictures painted grey), where VP9 and Opus in MediaSource play with a change
of size, the end of the stream and seeks, and decodingInfo answers by the
device's largest picture.  "hardware-*": the fake build, which asks the
hardware without BROWSER_VP9 as zedBSD's build does, with no hardware, that of
H.264 only, of VP9 only and of both: what canPlayType, isTypeSupported and
decodingInfo answer for each codec.  "forced-off": both, with BROWSER_VP9=0.
The expected values are written by hand from the pictures' sizes and times.
The last line is "browser-vp9-page-host-test: PASS (N checks)" or FAIL.
"""

import argparse
import json
import os
import signal
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

VP9 = 'video/webm; codecs="vp9"'
OPUS = 'audio/webm; codecs="opus"'
H264 = 'video/mp4; codecs="avc1.42C01E"'

# decodingInfo's rows: the configuration (video type, width, height, framerate; audio type) and supported, smooth and
# powerEfficient where the device takes VP9 up to 4096x2304.
TAKEN_ROWS = [
    ((VP9, 640, 360, 30), None, [True, True, True]),
    ((VP9, 1920, 1080, 60), None, [True, True, True]),
    ((VP9, 1920, 1080, 61), None, [True, False, True]),
    ((VP9, 3840, 2160, 30), None, [True, False, True]),
    ((VP9, 4097, 100, 30), None, [False, False, False]),
    ((VP9, 100, 2305, 30), None, [False, False, False]),
    ((VP9, 640, 360, 30), OPUS, [True, True, True]),
    ((H264, 640, 360, 30), None, [True, True, False]),
    ((H264, 1920, 1080, 30), None, [True, False, False]),
    (None, OPUS, [True, True, False]),
]
# The same where VP9 is not taken.
REFUSED_ROWS = [
    ((VP9, 640, 360, 30), None, [False, False, False]),
    ((VP9, 640, 360, 30), OPUS, [False, False, False]),
    ((H264, 640, 360, 30), None, [True, True, False]),
    ((H264, 1920, 1080, 30), None, [True, False, False]),
    (None, OPUS, [True, True, False]),
]
# H.264's rows where the hardware decodes it up to 4096x4096: power efficient and smooth up to 1080p60; a picture
# the hardware does not take is the software decoder's, smooth up to 720p60.
H264_HARDWARE_ROWS = [
    ((H264, 640, 360, 30), None, [True, True, True]),
    ((H264, 1920, 1080, 30), None, [True, True, True]),
    ((H264, 1920, 1080, 60), None, [True, True, True]),
    ((H264, 1920, 1080, 61), None, [True, False, True]),
    ((H264, 4097, 2160, 30), None, [True, False, False]),
]
# The same without it.
H264_SOFTWARE_ROWS = [
    ((H264, 640, 360, 30), None, [True, True, False]),
    ((H264, 1920, 1080, 30), None, [True, False, False]),
    ((H264, 1920, 1080, 60), None, [True, False, False]),
    ((H264, 1920, 1080, 61), None, [True, False, False]),
    ((H264, 4097, 2160, 30), None, [True, False, False]),
]
# VP9's rows where the hardware decodes it up to 4096x2304, and where it does not.
VP9_HARDWARE_ROWS = [
    ((VP9, 640, 360, 30), None, [True, True, True]),
    ((VP9, 1920, 1080, 60), None, [True, True, True]),
    ((VP9, 3840, 2160, 30), None, [True, False, True]),
    ((VP9, 4097, 100, 30), None, [False, False, False]),
]
VP9_REFUSED_ROWS = [(video, audio, [False, False, False]) for video, audio, _ in VP9_HARDWARE_ROWS]

checks = 0
failures = []


def check(name, ok, detail=""):
    global checks
    checks += 1
    if not ok:
        failures.append(name)
        print("FAIL %s %s" % (name, detail), flush=True)


def ffmpeg(*arguments):
    subprocess.run(["ffmpeg", "-v", "error", "-y", *arguments], check=True, timeout=300)


def make_media(media):
    os.makedirs(media, exist_ok=True)
    join = lambda name: os.path.join(media, name)
    vp9 = ["-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-g", "30", "-b:v", "400k", "-f", "webm"]
    ffmpeg("-f", "lavfi", "-i", "testsrc2=size=640x360:rate=30:duration=2", *vp9, join("small.webm"))
    ffmpeg("-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=30:duration=1", *vp9, join("large.webm"))
    # The sound ends before the last picture, so the stream's length is the pictures'.
    ffmpeg("-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=2.9", "-ac", "2", "-c:a", "libopus",
           "-f", "webm", join("sound.webm"))
    ffmpeg("-f", "lavfi", "-i", "testsrc2=size=160x90:rate=25:duration=3", "-c:v", "libx264", "-profile:v", "baseline",
           "-pix_fmt", "yuv420p", "-g", "25", "-movflags", "frag_keyframe+empty_moov+default_base_moof", "-f", "mp4",
           join("h264.mp4"))


PAGE = """<!DOCTYPE html><meta charset="utf-8"><body><script>
var CFG = %s;
var result = { log: [], events: [], rows: [] };
var sent = false;
function send() { if (sent) return; sent = true; fetch('/report', { method: 'POST', body: JSON.stringify(result) }); }
function wait(target, name) { return new Promise(function (ok) { target.addEventListener(name, ok, { once: true }); }); }
function sleep(ms) { return new Promise(function (ok) { setTimeout(ok, ms); }); }
async function until(test, ms) { for (var spent = 0; spent < ms && !test(); spent += 20) await sleep(20); return test(); }
setTimeout(function () { result.log.push('page timeout'); send(); }, 30000);
function element() {
  var v = document.createElement('video');
  document.body.appendChild(v);
  v.addEventListener('resize', function () { result.events.push(v.videoWidth + 'x' + v.videoHeight); });
  v.addEventListener('error', function () { result.log.push('error ' + (v.error && v.error.code)); });
  return v;
}
async function attach(v) {
  var ms = new MediaSource();
  v.src = URL.createObjectURL(ms);
  await wait(ms, 'sourceopen');
  return ms;
}
async function append(sb, name, size) {
  var buffer = await (await fetch(name)).arrayBuffer();
  size = size || buffer.byteLength;
  for (var at = 0; at < buffer.byteLength; at += size) {
    sb.appendBuffer(buffer.slice(at, at + size));
    await wait(sb, 'updateend');
  }
}
async function rows() {
  var uses = ['file', 'media-source'];
  for (var u = 0; u < uses.length; u++) {
    for (var k = 0; k < CFG.rows.length; k++) {
      var video = CFG.rows[k][0], audio = CFG.rows[k][1], what = { type: uses[u] };
      if (video) what.video = { contentType: video[0], width: video[1], height: video[2], bitrate: 1000000, framerate: video[3] };
      if (audio) what.audio = { contentType: audio };
      var got = await navigator.mediaCapabilities.decodingInfo(what);
      result.rows.push([got.supported, got.smooth, got.powerEfficient]);
    }
  }
}
function types() {
  var probe = document.createElement('video');
  return [MediaSource.isTypeSupported(CFG.vp9), probe.canPlayType(CFG.vp9), probe.canPlayType('video/webm')];
}
function h264Types() {
  var probe = document.createElement('video');
  return [MediaSource.isTypeSupported(CFG.h264), probe.canPlayType(CFG.h264)];
}
async function table() {
  await sleep(1000);
  result.types = types();
  result.h264Types = h264Types();
  await rows();
}
async function none() {
  await sleep(1000);
  result.types = types();
  await rows();
}
async function fail() {
  result.taken = await until(function () { return MediaSource.isTypeSupported(CFG.vp9); }, 5000);
  var v = element();
  var ms = await attach(v);
  var failed = new Promise(function (ok) {
    v.addEventListener('error', function () {
      result.inside = types();
      result.code = v.error && v.error.code;
      ok();
    }, { once: true });
  });
  var pictures = ms.addSourceBuffer(CFG.vp9);
  var sound = ms.addSourceBuffer(CFG.opus);
  await append(pictures, 'small.webm');
  await append(sound, 'sound.webm');
  await failed;
  await rows();
  var again = element();
  var next = await attach(again);
  try { next.addSourceBuffer(CFG.vp9); result.added = 'taken'; } catch (e) { result.added = e.name; }
  var h264 = next.addSourceBuffer(CFG.h264);
  await append(h264, 'h264.mp4');
  next.endOfStream();
  await again.play();
  await until(function () { return again.currentTime > 1.0; }, 10000);
  result.h264 = again.currentTime;
}
async function play() {
  result.taken = await until(function () { return MediaSource.isTypeSupported(CFG.vp9); }, 5000);
  result.types = types();
  await rows();
  var v = element();
  var ms = await attach(v);
  var pictures = ms.addSourceBuffer(CFG.vp9);
  var sound = ms.addSourceBuffer(CFG.opus);
  await append(pictures, 'small.webm', 4096);
  await append(sound, 'sound.webm', 1000);
  pictures.timestampOffset = 2;
  await append(pictures, 'large.webm');
  ms.endOfStream();
  result.duration = ms.duration;
  await v.play();
  result.ended = await until(function () { return v.ended; }, 12000);
  result.frames = v.getVideoPlaybackQuality().totalVideoFrames;
  result.sizes = result.events.slice();
  var seeked = wait(v, 'seeked');
  v.currentTime = 2.2;
  await seeked;
  result.large = await until(function () { return v.videoWidth === 1280; }, 5000);
  seeked = wait(v, 'seeked');
  v.currentTime = 0.5;
  await seeked;
  result.small = await until(function () { return v.videoWidth === 640; }, 5000);
  result.after = v.currentTime;
}
({ none: none, fail: fail, play: play, table: table })[CFG.mode]().catch(function (e) { result.log.push('exception ' + e.name + ' ' + e.message); })
  .then(send);
</script>
"""


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, media, pages):
        super().__init__(("127.0.0.1", 0), Handler)
        self.media = media
        self.pages = pages
        self.report = None
        self.got = threading.Event()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *arguments):
        pass

    def answer(self, kind, body):
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        name = os.path.basename(self.path.split("?", 1)[0])
        if name == "favicon.ico":
            self.answer("image/x-icon", b"")
            return
        page = name.endswith(".html")
        target = os.path.join(self.server.pages if page else self.server.media, name)
        if not os.path.isfile(target):
            self.send_error(404)
            return
        with open(target, "rb") as stream:
            self.answer("text/html; charset=utf-8" if page else "application/octet-stream", stream.read())

    def do_POST(self):
        self.server.report = json.loads(self.rfile.read(int(self.headers["Content-Length"])).decode())
        self.server.got.set()
        self.answer("text/plain", b"")


def end(process):
    """Ends a process started here, with the ones in its group, whatever its state."""
    if process.poll() is None:
        os.killpg(process.pid, signal.SIGTERM)
        try:
            process.wait(10)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait(10)


def run_page(server, out, socket, runtime, name, program, mode, vp9, rows, hardware=None):
    """Runs one page in the program; gives (its report or None, the program's output).

    vp9 is BROWSER_VP9 and hardware the fake runtime's FAKE_HARDWARE, each unset when None.
    """
    config = {"mode": mode, "vp9": VP9, "opus": OPUS, "h264": H264, "rows": [[video, audio] for video, audio, _ in rows]}
    with open(os.path.join(server.pages, name + ".html"), "w") as stream:
        stream.write(PAGE % json.dumps(config))
    home = os.path.join(out, "home", name)
    sound = os.path.join(out, "wav", name)
    os.makedirs(home, exist_ok=True)
    os.makedirs(sound, exist_ok=True)
    env = dict(os.environ, HOME=home, XDG_DATA_HOME=os.path.join(home, "data"), XDG_CONFIG_HOME=os.path.join(home, "config"),
               XDG_CACHE_HOME=os.path.join(home, "cache"), XDG_RUNTIME_DIR=runtime, WAYLAND_DISPLAY=socket,
               KEILAND_AUDIO="wav:" + sound, ASAN_OPTIONS="detect_leaks=0")
    env.pop("DISPLAY", None)
    env.pop("BROWSER_VP9", None)
    if vp9 is not None:
        env["BROWSER_VP9"] = vp9
    env.pop("FAKE_HARDWARE", None)
    if hardware is not None:
        env["FAKE_HARDWARE"] = hardware
    server.report = None
    server.got.clear()
    url = "http://127.0.0.1:%d/%s.html" % (server.server_address[1], name)
    log_path = os.path.join(out, name + ".log")
    with open(log_path, "w") as log:
        process = subprocess.Popen([program, "--no-gpu", url], env=env, stdout=log, stderr=subprocess.STDOUT,
                                   start_new_session=True)
        try:
            deadline = time.time() + 45
            while time.time() < deadline and process.poll() is None and not server.got.wait(0.1):
                pass
            code = process.poll()
        finally:
            end(process)
    with open(log_path, errors="replace") as log:
        output = log.read()
    check("%s: the page ran" % name, server.report is not None and code is None, "rc=%s" % code)
    print("%s: %s" % (name, json.dumps(server.report)), flush=True)
    return server.report or {}, output


def check_rows(name, report, rows):
    # Each row is asked for a file and then for MediaSource.
    expected = [row[2] for row in rows] * 2
    got = report.get("rows", [])
    check("%s: decodingInfo rows" % name, got == expected, "got %s" % got)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--plain", required=True)
    parser.add_argument("--fake", required=True)
    parser.add_argument("--out", required=True)
    arguments = parser.parse_args()
    out = os.path.abspath(arguments.out)
    media = os.path.join(out, "media")
    pages = os.path.join(out, "pages")
    runtime = os.path.join(out, "xdg")
    os.makedirs(pages, exist_ok=True)
    os.makedirs(runtime, mode=0o700, exist_ok=True)
    os.chmod(runtime, 0o700)
    make_media(media)

    server = Server(media, pages)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    socket = "wl-vp9-%d" % os.getpid()
    env = dict(os.environ, XDG_RUNTIME_DIR=runtime, HOME=os.path.join(out, "home"))
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    with open(os.path.join(out, "weston.log"), "w") as log:
        weston = subprocess.Popen(["weston", "--backend=headless", "--socket=" + socket, "--no-config", "--idle-time=0"],
                                  env=env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    try:
        for _ in range(100):
            if os.path.exists(os.path.join(runtime, socket)):
                break
            time.sleep(0.1)

        report, output = run_page(server, out, socket, runtime, "none", arguments.plain, "none", None, REFUSED_ROWS)
        check("none: VP9 refused", report.get("types") == [False, "", ""], str(report.get("types")))
        check("none: the hardware is not asked", "BROWSER MEDIA VP9" not in output and "BROWSER MEDIA H264" not in output)
        check_rows("none", report, REFUSED_ROWS)

        report, output = run_page(server, out, socket, runtime, "fail", arguments.plain, "fail", "1", REFUSED_ROWS)
        check("fail: VP9 taken by force", report.get("taken") is True)
        check("fail: the probe refused", "BROWSER MEDIA VP9 hardware=0 width=4096 height=4096" in output)
        check("fail: an error of the element", report.get("code") in (3, 4), str(report.get("code")))
        check("fail: refused inside the error event", report.get("inside") == [False, "", ""], str(report.get("inside")))
        check("fail: VP9 lost is logged", "BROWSER MEDIA VP9 lost" in output)
        check("fail: a VP9 SourceBuffer is refused", report.get("added") == "NotSupportedError", str(report.get("added")))
        check("fail: H.264 plays", report.get("h264", 0) > 1.0, str(report.get("h264")))
        check_rows("fail", report, REFUSED_ROWS)

        report, output = run_page(server, out, socket, runtime, "play", arguments.fake, "play", "1", TAKEN_ROWS)
        check("play: the probe", "BROWSER MEDIA VP9 hardware=1 width=4096 height=2304" in output)
        check("play: VP9 taken", report.get("types") == [True, "probably", "maybe"], str(report.get("types")))
        check_rows("play", report, TAKEN_ROWS)
        # 60 pictures of 2 s and 30 of 1 s from 2 s on: the last one ends at 3 s, after the sound.
        duration = report.get("duration") or 0
        check("play: the duration holds the last picture", abs(duration - 3.0) < 0.005, str(duration))
        check("play: played to the end", report.get("ended") is True)
        check("play: every picture counted", report.get("frames") == 90, str(report.get("frames")))
        check("play: both sizes told", report.get("sizes") == ["640x360", "1280x720"], str(report.get("sizes")))
        check("play: a seek into the larger pictures", report.get("large") is True)
        check("play: a seek back into the smaller ones", report.get("small") is True)
        check("play: no error", not [line for line in report.get("log", [])], str(report.get("log")))
        check("play: VP9 kept", "BROWSER MEDIA VP9 lost" not in output)

        for name, hardware, h264, vp9 in (("hardware-none", "", False, False), ("hardware-h264", "h264", True, False),
                                          ("hardware-vp9", "vp9", False, True), ("hardware-both", "h264,vp9", True, True)):
            rows = (H264_HARDWARE_ROWS if h264 else H264_SOFTWARE_ROWS) + (VP9_HARDWARE_ROWS if vp9 else VP9_REFUSED_ROWS)
            report, output = run_page(server, out, socket, runtime, name, arguments.fake, "table", None, rows, hardware)
            answered = "BROWSER MEDIA H264 hardware=1 width=4096 height=4096" if h264 \
                else "BROWSER MEDIA H264 hardware=0 width=0 height=0"
            check("%s: H.264 asked" % name, answered in output)
            answered = "BROWSER MEDIA VP9 hardware=1 width=4096 height=2304" if vp9 \
                else "BROWSER MEDIA VP9 hardware=0 width=0 height=0"
            check("%s: VP9 asked" % name, answered in output)
            check("%s: H.264 taken" % name, report.get("h264Types") == [True, "probably"], str(report.get("h264Types")))
            taken = [True, "probably", "maybe"] if vp9 else [False, "", ""]
            check("%s: the VP9 types" % name, report.get("types") == taken, str(report.get("types")))
            check_rows(name, report, rows)

        rows = H264_HARDWARE_ROWS + VP9_REFUSED_ROWS
        report, output = run_page(server, out, socket, runtime, "forced-off", arguments.fake, "table", "0", rows,
                                  "h264,vp9")
        check("forced-off: H.264 asked", "BROWSER MEDIA H264 hardware=1 width=4096 height=4096" in output)
        check("forced-off: VP9 not asked", "BROWSER MEDIA VP9" not in output)
        check("forced-off: VP9 refused", report.get("types") == [False, "", ""], str(report.get("types")))
        check_rows("forced-off", report, rows)
    finally:
        end(weston)
        server.shutdown()

    if failures:
        print("browser-vp9-page-host-test: FAIL (%d of %d checks)" % (len(failures), checks))
        return 1
    print("browser-vp9-page-host-test: PASS (%d checks)" % checks)
    return 0


if __name__ == "__main__":
    sys.exit(main())
