#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Plays Opus in the browser and measures what was heard.

  browser-opus-host-test.py [--out DIR] [--program PATH] [--record PATH] [--only engine|page] [--filter TEXT]

Two ways.  "engine" plays files and MediaSource stores through libmedia's engine into a sink that keeps every
frame (tests/browser-opus-record.c), so the place of every sample is exact.  "page" runs the Linux browser on a
headless weston with libkeiland's sound written to WAV files (KEILAND_AUDIO=wav:), and pages drive audio and video
elements and MediaSource.  Every file is made here or by ffmpeg from a sound made here; nothing is played on the
host's speakers.  The last line is "browser-opus-host-test: PASS (N checks)" or FAIL.

Build first:
  make -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD=build/opus-linux all
  sh tests/browser-opus-record.sh build/tmp/opus-record
"""

import argparse
import glob
import importlib.util
import json
import os
import signal
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import numpy as np

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
spec = importlib.util.spec_from_file_location("opus_media", os.path.join(ROOT, "tests/browser-opus-media.py"))
om = importlib.util.module_from_spec(spec)
spec.loader.exec_module(om)

RATE = om.RATE
checks = 0
failures = []
rows = []


def check(name, ok, detail=""):
    global checks
    checks += 1
    if not ok:
        failures.append(name + (": " + detail if detail else ""))
        print("FAIL %s %s" % (name, detail), flush=True)


def row(item, **values):
    text = " ".join("%s=%s" % (key, fmt(value)) for key, value in values.items())
    rows.append((item, text))
    print("ROW %-34s %s" % (item, text), flush=True)


def fmt(value):
    if isinstance(value, float):
        return "%.4g" % value
    return str(value).replace(" ", "")


# ---- The files. ----

def make_files(media):
    os.makedirs(media, exist_ok=True)
    join = lambda name: os.path.join(media, name)
    om.write_wav(join("src.wav"), om.source(2))
    om.write_wav(join("mono.wav"), om.source(1))
    om.write_wav(join("six.wav"), om.source(6, 1))
    om.ffmpeg("-i", join("src.wav"), "-c:a", "libopus", "-b:a", "128k", join("opus.ogg"))
    om.ffmpeg("-i", join("opus.ogg"), "-c", "copy", join("opus.webm"))
    om.ffmpeg("-i", join("opus.ogg"), "-c", "copy", join("opus.mp4"))
    om.ffmpeg("-i", join("src.wav"), "-c:a", "aac", "-b:a", "160k", join("aac.mp4"))
    om.ffmpeg("-i", join("src.wav"), "-c:a", "aac", "-b:a", "160k", "-movflags", "frag_keyframe+empty_moov+default_base_moof",
              "-frag_duration", "500000", join("aac-frag.mp4"))
    for name, extra in (("av.mp4", []), ("av.mkv", [])):
        om.ffmpeg("-f", "lavfi", "-i", "testsrc2=size=96x64:rate=25:duration=3", "-i", join("src.wav"), "-c:v", "libx264",
                  "-pix_fmt", "yuv420p", "-c:a", "libopus", "-b:a", "128k", *extra, join(name))
    om.ffmpeg("-i", join("six.wav"), "-c:a", "libopus", "-mapping_family", "1", join("six.webm"))

    # Frame lengths and coders, mono and stereo.
    variants = []
    for application, channels, rate, lengths in (
            ("audio", 2, "128k", ("2.5", "5", "10", "20", "40", "60")),
            ("voip", 1, "16k", ("10", "20", "40", "60")),
            ("voip", 1, "32k", ("10", "20", "40", "60")),
            ("voip", 2, "32k", ("20",))):
        for length in lengths:
            name = "v-%s-%dch-%s-%sms" % (application, channels, rate, length)
            om.ffmpeg("-i", join("src.wav" if channels == 2 else "mono.wav"), "-c:a", "libopus", "-b:a", rate,
                      "-application", application, "-frame_duration", length, join(name + ".ogg"))
            variants.append((name, channels))

    # A stream that changes coder: 1 s of SILK, then 1 s of hybrid, then CELT (mono, 20 ms).
    for name, options in (("s-silk", ["-b:a", "16k", "-application", "voip"]),
                          ("s-hybrid", ["-b:a", "40k", "-application", "voip", "-cutoff", "20000"]),
                          ("s-celt", ["-b:a", "128k", "-application", "audio"])):
        om.ffmpeg("-i", join("mono.wav"), "-c:a", "libopus", *options, "-frame_duration", "20", join(name + ".ogg"))
    silk, hybrid, celt = (om.Stream(join(n + ".ogg")) for n in ("s-silk", "s-hybrid", "s-celt"))
    silk.packets = silk.packets[:50] + hybrid.packets[50:100] + celt.packets[100:]
    silk.write_ogg(join("switch.ogg"))

    # Another encode of the same sound, for a second initialization segment.
    om.ffmpeg("-i", join("src.wav"), "-c:a", "libopus", "-b:a", "64k", join("opus64.ogg"))
    base = om.Stream(join("opus.ogg"))
    other = om.Stream(join("opus64.ogg"))
    base.write_webm(join("part-a.webm"), stop=75)
    other.write_webm(join("part-b.webm"), start=75)
    base.write_webm(join("from-1s.webm"), start=50)

    # A second sound encoded on its own from 1.5 s, to be appended at a timestamp offset.
    om.write_wav(join("tail.wav"), om.source(2)[72000:])
    om.ffmpeg("-i", join("tail.wav"), "-c:a", "libopus", "-b:a", "128k", "-f", "webm", join("tail.webm"))

    # The pre-skips 0 and 3840 in place of the encoder's 312.
    for skip in (0, 312, 3840):
        stream = om.Stream(join("opus.ogg"))
        stream.set_pre_skip(skip)
        stream.write_ogg(join("skip%d.ogg" % skip))
        stream.write_webm(join("skip%d.webm" % skip))
        om.mp4_set_edit(join("opus.mp4"), join("skip%d.mp4" % skip), skip, stream.granule)

    # Packets left out (1, 3 and 10 of them from 1.24 s) and damaged, each in Ogg, WebM and MP4.
    cases = {"drop1": {"drop": range(62, 63)}, "drop3": {"drop": range(62, 65)}, "drop200ms": {"drop": range(62, 72)},
             "invalid": {"change": lambda p: bytes([p[0] | 3, 0])},
             "random": {"change": lambda p: p[:1] + np.random.default_rng(7).integers(0, 256, len(p) - 1, dtype=np.uint8).tobytes()},
             "toc-only": {"change": lambda p: p[:1]}}
    for name, case in cases.items():
        stream = om.Stream(join("opus.ogg"))
        if "drop" in case:
            stream.write_ogg(join(name + ".ogg"), lost=case["drop"])
            stream.packets = [item for index, item in enumerate(stream.packets) if index not in case["drop"]]
            stream.write_webm(join(name + ".webm"))
            # ffmpeg drops the packets as it copies, keeping the times of the others.
            dropped = "noise=drop=between(n\\,%d\\,%d)" % (case["drop"][0], case["drop"][-1])
            om.ffmpeg("-i", join("opus.ogg"), "-c", "copy", "-bsf:a", dropped, join(name + ".mp4"))
        else:
            at, packet = stream.packets[62]
            stream.packets[62] = (at, case["change"](packet))
            stream.write_ogg(join(name + ".ogg"))
            stream.write_webm(join(name + ".webm"))
            om.ffmpeg("-i", join(name + ".ogg"), "-c", "copy", join(name + ".mp4"))

    # Three packets left out of an Ogg whose pages are numbered without a break: only the granule positions tell.
    om.Stream(join("opus.ogg")).write_ogg(join("hole.ogg"), lost=range(62, 65), renumber=True)
    return variants


# ---- The engine. ----

class Engine:
    def __init__(self, program, media, work):
        self.program = program
        self.media = media
        self.work = work
        self.count = 0

    def run(self, *arguments):
        """Runs the recorder; gives (frames, the record line's fields, its whole output)."""
        self.count += 1
        out = os.path.join(self.work, "r%d.raw" % self.count)
        result = subprocess.run([self.program, out] + [str(a) for a in arguments], capture_output=True, text=True, timeout=120,
                                cwd=self.media, errors="replace")
        text = result.stdout + result.stderr
        fields = {}
        for line in result.stdout.split("\n"):
            if line.startswith("record state="):
                fields = dict(item.split("=") for item in line.split()[1:])
            if line.startswith("record buffered"):
                fields_buffered = line[len("record buffered"):].strip()
                self.buffered = fields_buffered
        if result.returncode != 0 or "runtime error" in text or "AddressSanitizer" in text:
            check("recorder ran " + " ".join(str(a) for a in arguments), False, "rc=%d %s" % (result.returncode, text[-600:]))
        frames = om.read_raw(out) if os.path.exists(out) else np.zeros((0, 2))
        return frames, fields, text

    def file(self, name, seek=None):
        arguments = ["file", name]
        if seek is not None:
            arguments.append("seek=%s" % seek)
        return self.run(*arguments)


def measure(frames, source):
    """The sound against the source: its length, the clicks' places, and the levels of difference."""
    moved = om.clicks_at(frames, source, om.CLICKS)
    return {"frames": len(frames), "clicks": moved, "snr200": om.snr(frames[:9600], source[:9600]), "snr": om.snr(frames, source)}


def placed(moved, expect=0, slack=1):
    """1 when every click found is within slack samples of expect and at least four are found."""
    found = [m for m in moved if m is not None]
    return len(found) >= 4 and all(abs(m - expect) <= slack for m in found)


def engine_tests(engine, media, variants, wanted):
    src = om.source(2)
    mono = om.source(1)
    mono2 = np.concatenate([mono, mono], 1)

    if wanted("basic"):
        for name, frames_expected, slack in (("src.wav", 144000, 0), ("aac.mp4", 144000, 0), ("opus.ogg", 144000, 0),
                                             ("opus.webm", 144000, 648), ("opus.mp4", 144000, 0)):
            y, fields, _ = engine.file(name)
            m = measure(y, src)
            row("basic " + name, duration=fields.get("duration"), state=fields.get("state"), frames=m["frames"],
                clicks=m["clicks"], head_peak=om.peak(y[:200]), snr200=m["snr200"], snr=m["snr"])
            check("basic %s ended" % name, fields.get("state") == "3")
            check("basic %s clicks" % name, placed(m["clicks"]), str(m["clicks"]))
            check("basic %s head" % name, m["snr200"] > 20, "snr200=%.1f" % m["snr200"])
            # WebM's DiscardPadding is not read: the end keeps up to one frame of the encoder's padding.
            check("basic %s length" % name, frames_expected <= m["frames"] <= frames_expected + slack, str(m["frames"]))

    if wanted("skip"):
        for skip in (0, 312, 3840):
            for kind in ("ogg", "webm", "mp4"):
                name = "skip%d.%s" % (skip, kind)
                y, fields, _ = engine.file(name)
                # ffmpeg's encoder delays the sound by 312 samples, so a pre-skip of P puts it at 312 - P.
                expect = om.DELAY - skip
                expected = np.zeros((144000 + 960, 2))
                if expect >= 0:
                    expected[expect:expect + 144000] = src
                else:
                    expected[:144000 + expect] = src[-expect:]
                total = 144312 - skip
                if kind == "webm":
                    total = 144960 - skip
                if kind == "mp4":
                    total = (144312 - skip) // 48 * 48
                places = [c for c in om.CLICKS if c + expect >= 240]
                moved = om.clicks_at(y, src, places)
                row("preskip " + name, frames=len(y), expect_frames=total, clicks=moved, expect=expect,
                    snr200=om.snr(y[:9600], expected[:9600]))
                check("preskip %s place" % name, placed(moved, expect), "%s expect %d" % (moved, expect))
                check("preskip %s length" % name, len(y) == total, "%d expect %d" % (len(y), total))

    if wanted("seek"):
        os.makedirs(media, exist_ok=True)
        for name in ("opus.ogg", "opus.webm", "opus.mp4", "v-voip-1ch-16k-20ms.ogg", "v-voip-1ch-32k-20ms.ogg", "aac.mp4",
                     "src.wav"):
            full, _, _ = engine.file(name)
            for target in (0.02, 0.5, 1.234567, 2.95):
                y, fields, _ = engine.file(name, seek=target)
                # The first sample at or after the time sought.
                start = int(np.ceil(target * RATE - 1e-6))
                offset = om.best_shift(y, full, start)
                at = start + (offset or 0)
                length = min(9600, len(full) - at, len(y))
                quality = om.snr(y[:length], full[at:at + length])
                row("seek %s %s" % (name, target), frames=len(y), expect=len(full) - start, offset=offset, snr200=quality,
                    snr=om.snr(y, full[at:]))
                # AAC and WAV are the references; their numbers are told and only Opus is judged.
                if name.startswith(("aac", "src")):
                    continue
                check("seek %s %s offset" % (name, target), offset is not None and abs(offset) <= 1, str(offset))
                check("seek %s %s head" % (name, target), quality > 20, "snr200=%.1f" % quality)
                check("seek %s %s length" % (name, target), abs(len(y) - (len(full) - start)) <= 1,
                      "%d expect %d" % (len(y), len(full) - start))

    if wanted("frames"):
        for name, channels in variants + [("switch", 1)]:
            y, fields, _ = engine.file(name + ".ogg")
            truth = src if channels == 2 else mono2
            m = measure(y, truth)
            modes = om.Stream(os.path.join(media, name + ".ogg")).modes()
            side = om.peak(y[:, 0] - y[:, 1]) if channels == 1 else om.snr(y[:, 0], y[:, 1])
            row("frames " + name, modes=modes, frames=m["frames"], clicks=m["clicks"], snr200=m["snr200"], snr=m["snr"],
                peak=om.peak(y))
            check("frames %s ended" % name, fields.get("state") == "3")
            check("frames %s length" % name, m["frames"] == 144000, str(m["frames"]))
            # SILK adds up to a few samples of delay, and the first click (5 ms) is inside the encoder's start.
            if "silk" in modes or "hybrid" in modes:
                check("frames %s clicks" % name, placed(m["clicks"][1:], 0, 4), str(m["clicks"]))
            else:
                check("frames %s clicks" % name, placed(m["clicks"], 0, 2), str(m["clicks"]))
            if channels == 1:
                check("frames %s both channels alike" % name, side == 0, str(side))

    if wanted("six"):
        # Six channels of one sound, mixed to two at 0.4142 + 0.2929 + 0.2929 = 1: the source's left on both sides.
        y, fields, text = engine.file("six.webm")
        left = om.source(2, 1)[:, :1]
        truth = np.concatenate([left, left], 1)
        opened = [line for line in text.split("\n") if "MEDIA open" in line]
        moved = om.clicks_at(y, truth, om.CLICKS[:2]) if len(y) else []
        # The container's discard padding at the end is not read, so up to 648 frames of the encoder's padding follow.
        sides = om.peak(y[:48000, 0] - y[:48000, 1]) if len(y) else None
        row("6 channels six.webm", state=fields.get("state"), error=fields.get("error"), problem=fields.get("problem"),
            frames=len(y), clicks=moved, sides=sides, log=opened[:1])
        check("six channels ended", fields.get("state") == "3", str(fields))
        check("six channels length", 48000 <= len(y) <= 48648, str(len(y)))
        check("six channels clicks", len(moved) == 2 and all(m is not None and abs(m) <= 2 for m in moved), str(moved))
        check("six channels sides alike", sides is not None and sides <= 0.001, str(sides))

    if wanted("loss"):
        for name in ("drop1", "drop3", "drop200ms", "invalid", "random", "toc-only"):
            for kind in ("ogg", "webm", "mp4"):
                y, fields, text = engine.file("%s.%s" % (name, kind))
                moved = om.clicks_at(y, src, [c for c in om.CLICKS if c >= 72000])
                gaps = sum(1 for line in text.split("\n") if "sound gap" in line)
                gap = {"drop1": 960, "drop3": 2880, "drop200ms": 9600}.get(name, 960)
                lost = slice(59520 - om.DELAY, 59520 - om.DELAY + gap)
                loud = om.peak(y[lost.start + 120:lost.stop - 120])
                base = om.peak(src[lost])
                row("loss %s.%s" % (name, kind), state=fields.get("state"), frames=len(y), clicks_after=moved,
                    peak_in_gap=loud, source_peak=base, gap_logs=gaps)
                check("loss %s.%s ended" % (name, kind), fields.get("state") == "3", str(fields))
                check("loss %s.%s later sound in place" % (name, kind),
                      all(m is not None and abs(m) <= 48 for m in moved), str(moved))
                if name != "random":
                    check("loss %s.%s concealment not loud" % (name, kind), loud <= base * 1.2 + 0.02,
                          "%.3f source %.3f" % (loud, base))

        # The hole of 60 ms is told by the granule positions alone.
        y, fields, text = engine.file("hole.ogg")
        moved = om.clicks_at(y, src, om.CLICKS)
        row("loss hole.ogg", state=fields.get("state"), frames=len(y), clicks=moved)
        check("loss hole.ogg sound in place", fields.get("state") == "3" and whole(moved), str(moved))

    if wanted("mse"):
        mse_engine_tests(engine, src)


def mse_engine_tests(engine, src):
    def mse(*steps):
        engine.buffered = ""
        y, fields, text = engine.run("mse", *steps)
        return y, fields, text

    whole, fields, _ = mse("container=webm", "append=opus.webm")
    whole_buffered = engine.buffered
    m = measure(whole, src)
    row("mse whole webm", buffered=whole_buffered, frames=m["frames"], clicks=m["clicks"], snr200=m["snr200"], snr=m["snr"])
    check("mse whole clicks", placed(m["clicks"]), str(m["clicks"]))
    y, _, _ = mse("container=mp4", "append=aac-frag.mp4")
    ma = measure(y, src)
    row("mse whole aac fmp4 (reference)", buffered=engine.buffered, frames=ma["frames"], clicks=ma["clicks"], snr200=ma["snr200"])

    for piece in (1, 137, 4096):
        y, _, _ = mse("container=webm", "pieces=%d" % piece, "append=opus.webm")
        same = y.shape == whole.shape and bool(np.array_equal(y, whole))
        row("mse pieces=%d" % piece, buffered=engine.buffered, frames=len(y), same_as_whole=same)
        check("mse pieces %d same" % piece, same and engine.buffered == whole_buffered)

    y, fields, text = mse("container=webm", "append=part-a.webm", "append=part-b.webm")
    m = measure(y, src)
    edge = slice(72000 - 2400, 72000 + 2400)
    jump = om.peak(np.diff(y[edge], axis=0))
    row("mse two inits (same timeline)", buffered=engine.buffered, frames=m["frames"], clicks=m["clicks"],
        snr_edge=om.snr(y[edge], src[edge]), jump_edge=jump, jump_source=om.peak(np.diff(src[edge], axis=0)),
        gaps=sum(1 for line in text.split("\n") if "sound gap" in line))
    check("mse two inits clicks", placed(m["clicks"]), str(m["clicks"]))
    check("mse two inits edge", om.snr(y[edge], src[edge]) > 10)

    y, _, text = mse("container=webm", "append=part-a.webm", "offset=1.5", "append=tail.webm")
    m = measure(y, src)
    row("mse second stream at offset 1.5", buffered=engine.buffered, frames=m["frames"], clicks=m["clicks"],
        snr_edge=om.snr(y[edge], src[edge]), jump_edge=om.peak(np.diff(y[edge], axis=0)),
        gaps=sum(1 for line in text.split("\n") if "sound gap" in line))
    check("mse offset append clicks", placed(m["clicks"]), str(m["clicks"]))

    y, _, _ = mse("container=webm", "append=opus.webm", "remove=1:2", "append=opus.webm")
    m = measure(y, src)
    row("mse remove 1..2 then append", buffered=engine.buffered, frames=m["frames"], clicks=m["clicks"],
        same_as_whole=bool(y.shape == whole.shape and np.array_equal(y, whole)))
    check("mse remove append clicks", placed(m["clicks"]), str(m["clicks"]))
    check("mse remove append one range", engine.buffered == whole_buffered, engine.buffered)

    y, _, _ = mse("container=webm", "offset=1.5", "append=opus.webm")
    # The first packet starts 312 samples of the encoder's delay before the offset, which are heard there.
    moved = om.clicks_at(y, src, om.CLICKS)
    row("mse timestampOffset 1.5", buffered=engine.buffered, frames=len(y), clicks=moved)
    check("mse offset buffered", engine.buffered.startswith("[1.500000,"), engine.buffered)
    check("mse offset clicks", placed(moved, om.DELAY), str(moved))

    # What is left after a removal starts a millisecond past 1.0 (WebM's rounding), so that seek is to 1.01.
    for name, steps, target in (("preroll buffered", ["append=opus.webm"], 1.0), ("preroll missing", ["append=from-1s.webm"], 1.0),
                                ("preroll removed", ["append=opus.webm", "remove=0:1"], 1.01)):
        y, fields, text = mse("container=webm", *steps, "seek=%s" % target)
        # The stored times are the container's less the CodecDelay: the whole stream's sample 48000 is the time 1.0.
        start = int(round(target * RATE))
        shift = om.best_shift(y, whole, start)
        at = start + (shift or 0)
        row("mse seek %s %s" % (target, name), state=fields.get("state"), buffered=engine.buffered, frames=len(y),
            offset=shift, snr20=om.snr(y[:960], whole[at:at + 960]), snr200=om.snr(y[:9600], whole[at:at + 9600]),
            peak200=om.peak(y[:9600]))
        check("mse seek %s plays" % name, fields.get("state") == "3" and len(y) > 90000, str(fields))
        check("mse seek %s offset" % name, shift is not None and abs(shift) <= 312, str(shift))


# ---- The pages. ----

PAGE = """<!DOCTYPE html><meta charset="utf-8"><body><script>
var CFG = %s;
var result = { events: [], log: [], buffered: null };
var sent = false;
function send() { if (sent) return; sent = true; fetch('/report', { method: 'POST', body: JSON.stringify(result) }); }
function wait(target, name) { return new Promise(function (ok) { target.addEventListener(name, ok, { once: true }); }); }
function sleep(ms) { return new Promise(function (ok) { setTimeout(ok, ms); }); }
function ranges(r) { var out = []; for (var i = 0; i < r.length; i++) out.push([+r.start(i).toFixed(4), +r.end(i).toFixed(4)]); return out; }
setTimeout(function () { result.log.push('page timeout'); send(); }, 25000);
async function run() {
  var media = document.createElement(CFG.tag || 'audio');
  document.body.appendChild(media);
  ['loadedmetadata', 'playing', 'waiting', 'stalled', 'seeking', 'seeked', 'pause', 'ended', 'error', 'durationchange'].forEach(function (name) {
    media.addEventListener(name, function () {
      result.events.push(name + '@' + media.currentTime.toFixed(3) + (name === 'durationchange' ? '/' + media.duration : ''));
      if (name === 'error') { result.error = media.error && media.error.code; result.message = media.error && media.error.message; send(); }
    });
  });
  var ms, sb;
  for (var i = 0; i < CFG.ops.length; i++) {
    var op = CFG.ops[i];
    if (op[0] === 'src') media.src = op[1];
    else if (op[0] === 'mse') { ms = new MediaSource(); media.src = URL.createObjectURL(ms); await wait(ms, 'sourceopen'); }
    else if (op[0] === 'add') sb = ms.addSourceBuffer(op[1]);
    else if (op[0] === 'append') {
      var buffer = await (await fetch(op[1])).arrayBuffer();
      if (op[3] !== undefined && op[3] !== null) sb.timestampOffset = op[3];
      var size = op[2] || buffer.byteLength;
      for (var at = 0; at < buffer.byteLength; at += size) {
        sb.appendBuffer(buffer.slice(at, at + size));
        await wait(sb, 'updateend');
      }
    }
    else if (op[0] === 'remove') { sb.remove(op[1], op[2]); await wait(sb, 'updateend'); }
    else if (op[0] === 'eos') ms.endOfStream();
    else if (op[0] === 'buffered') { result.buffered = ranges(media.buffered); result.duration = media.duration; }
    else if (op[0] === 'play') { try { await media.play(); result.log.push('play resolved'); } catch (e) { result.log.push('play rejected ' + e.name); send(); return; } }
    else if (op[0] === 'at') { while (media.currentTime < op[1] && !media.ended) await sleep(5); result.log.push('at ' + media.currentTime.toFixed(3)); }
    else if (op[0] === 'seek') { var done = wait(media, 'seeked'); media.currentTime = op[1]; await done; result.log.push('seeked ' + media.currentTime.toFixed(3)); }
    else if (op[0] === 'ended') { if (!media.ended) await wait(media, 'ended'); }
    else if (op[0] === 'types') {
      result.types = [];
      for (var k = 0; k < op[1].length; k++) {
        var type = op[1][k];
        var info = [type, media.canPlayType(type), window.MediaSource ? MediaSource.isTypeSupported(type) : null];
        var what = type.indexOf('video') === 0 ? { video: { contentType: type, width: 640, height: 360, bitrate: 1000000, framerate: 30 } } : { audio: { contentType: type } };
        var uses = ['file', 'media-source'];
        for (var u = 0; u < uses.length; u++) {
          what.type = uses[u];
          try { info.push((await navigator.mediaCapabilities.decodingInfo(what)).supported); } catch (e) { info.push(e.name); }
        }
        result.types.push(info);
      }
    }
  }
  result.currentTime = media.currentTime;
  result.ended = media.ended;
  if (result.duration === undefined) result.duration = media.duration;
  result.finalDuration = media.duration;
  send();
}
run().catch(function (e) { result.log.push('exception ' + e.name + ' ' + e.message); send(); });
</script>
"""


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, media, pages):
        super().__init__(("127.0.0.1", 0), Handler)
        self.media = media
        self.pages = pages
        self.reports = []
        self.got = threading.Event()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *arguments):
        pass

    def do_GET(self):
        path = self.path.split("?", 1)[0].lstrip("/")
        base = self.server.pages if path.endswith(".html") else self.server.media
        target = os.path.join(base, os.path.basename(path))
        if not os.path.isfile(target):
            self.send_error(404)
            return
        with open(target, "rb") as stream:
            body = stream.read()
        status = 200
        start = 0
        end = len(body) - 1
        asked = self.headers.get("Range")
        if asked and asked.startswith("bytes="):
            first, last = asked[6:].split("-", 1)
            start = int(first) if first else max(0, len(body) - int(last))
            end = int(last) if first and last else len(body) - 1
            end = min(end, len(body) - 1)
            status = 206
        self.send_response(status)
        kind = "text/html; charset=utf-8" if path.endswith(".html") else "application/octet-stream"
        self.send_header("Content-Type", kind)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(end - start + 1))
        if status == 206:
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, len(body)))
        self.end_headers()
        self.wfile.write(body[start:end + 1])

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.reports.append(json.loads(body.decode()))
        self.server.got.set()
        self.send_response(200)
        self.send_header("Content-Length", "0")
        self.end_headers()


def end(process):
    """Ends a process started here, with the ones in its group, whatever its state."""
    if process.poll() is None:
        os.killpg(process.pid, signal.SIGTERM)
        try:
            process.wait(10)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait(10)


class Browser:
    def __init__(self, program, media, work):
        self.program = program
        self.work = work
        self.pages = os.path.join(work, "pages")
        os.makedirs(self.pages, exist_ok=True)
        self.server = Server(media, self.pages)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.runtime = os.path.join(work, "xdg")
        os.makedirs(self.runtime, mode=0o700, exist_ok=True)
        os.chmod(self.runtime, 0o700)
        self.socket = "wl-opus-%d" % os.getpid()
        env = dict(os.environ, XDG_RUNTIME_DIR=self.runtime)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        self.log = open(os.path.join(work, "weston.log"), "w")
        self.weston = subprocess.Popen(["weston", "--backend=headless", "--socket=" + self.socket, "--no-config",
                                        "--idle-time=0"], env=env, stdout=self.log, stderr=subprocess.STDOUT,
                                       start_new_session=True)
        for _ in range(100):
            if os.path.exists(os.path.join(self.runtime, self.socket)):
                return
            time.sleep(0.1)
        end(self.weston)
        raise RuntimeError("weston did not start")

    def stop(self):
        end(self.weston)
        self.server.shutdown()

    def page(self, name, config):
        """Runs one page; gives (its report or None, the sound written as frames)."""
        with open(os.path.join(self.pages, name + ".html"), "w") as stream:
            stream.write(PAGE % json.dumps(config))
        sound = os.path.join(self.work, "wav", name)
        home = os.path.join(self.work, "home", name)
        os.makedirs(sound, exist_ok=True)
        os.makedirs(home, exist_ok=True)
        for old in glob.glob(os.path.join(sound, "*.wav")):
            os.replace(old, old + ".old")
        env = dict(os.environ, XDG_RUNTIME_DIR=self.runtime, WAYLAND_DISPLAY=self.socket, KEILAND_AUDIO="wav:" + sound,
                   HOME=home)
        env.pop("DISPLAY", None)
        self.server.reports = []
        self.server.got.clear()
        url = "http://127.0.0.1:%d/%s.html" % (self.server.server_address[1], name)
        with open(os.path.join(sound, "browser.log"), "w") as log:
            process = subprocess.Popen([self.program, "--no-gpu", url], env=env, stdout=log, stderr=subprocess.STDOUT,
                                       start_new_session=True)
            try:
                deadline = time.time() + 40
                while time.time() < deadline and process.poll() is None and not self.server.got.wait(0.1):
                    pass
                time.sleep(1.5)
                code = process.poll()
            finally:
                end(process)
        report = self.server.reports[0] if self.server.reports else None
        check("page %s ran" % name, report is not None and code is None, "rc=%s" % code)
        files = sorted(glob.glob(os.path.join(sound, "*.wav")))
        frames = np.concatenate([om.read_wav(f) for f in files]) if files else np.zeros((0, 2))
        return report or {}, frames


def heard(frames, source, places=None):
    """Where the clicks are in the WAV against the source: the shift of the one at 0.5 s, and each other's against it."""
    moved = om.clicks_at(frames, source, places or om.CLICKS)
    found = [m for m in moved if m is not None]
    if not found:
        return None, moved
    shift = found[min(1, len(found) - 1)]
    return shift, [None if m is None else m - shift for m in moved]


def whole(moved, slack=2):
    """Whether every click is there and in place, the one at 5 ms of the sound among them."""
    return all(m is not None and abs(m) <= slack for m in moved)


def page_tests(browser, wanted):
    src = om.source(2)

    if wanted("types"):
        types = ['audio/ogg; codecs="opus"', 'audio/webm; codecs="opus"', 'audio/mp4; codecs="opus"',
                 'video/webm; codecs="opus"', 'video/webm; codecs="opus,vp9"', 'video/webm; codecs="vp9"',
                 'video/mp4; codecs="avc1.64001F,opus"', 'audio/ogg', 'audio/webm', 'video/webm', 'audio/ogg; codecs="vorbis"']
        # decodingInfo takes one codec only (TypeError else), and a video configuration needs a video codec.
        refused = ("TypeError", "TypeError")
        expect = [("probably", False, True, False), ("probably", True, True, True), ("probably", False, True, False),
                  ("probably", True, False, False), ("", False) + refused, ("", False, False, False),
                  ("probably", False) + refused, ("maybe", False) + refused, ("maybe", False) + refused,
                  ("", False) + refused, ("", False, False, False)]
        report, _ = browser.page("types", {"ops": [["types", types]]})
        for got, want in zip(report.get("types", []), expect):
            row("type " + got[0], canPlayType=repr(got[1]), isTypeSupported=got[2], file=got[3], mediaSource=got[4])
            check("type %s" % got[0], tuple(got[1:]) == want, "%s want %s" % (got[1:], want))
        check("types all answered", len(report.get("types", [])) == len(expect))

    if wanted("element"):
        for name, tag in (("src.wav", "audio"), ("aac.mp4", "audio"), ("opus.ogg", "audio"), ("opus.webm", "audio"),
                          ("opus.mp4", "audio"), ("av.mp4", "video"), ("av.mkv", "video"), ("opus.webm", "video")):
            report, y = browser.page("el-%s-%s" % (tag, name), {"tag": tag, "ops": [["src", "/" + name], ["play"], ["ended"]]})
            shift, moved = heard(y, src)
            loud = np.nonzero(np.abs(y).max(1) > 0.01)[0]
            lost = None if shift is None else 960 - shift
            row("element %s %s" % (tag, name), duration=report.get("duration"), currentTime=report.get("currentTime"),
                ended=report.get("ended"), error=report.get("error"), wav_shift=shift, clicks=moved,
                sound_frames=int(loud[-1] - loud[0]) if len(loud) else 0, head_lost=lost)
            check("element %s %s ended" % (tag, name), bool(report.get("ended")), str(report.get("events")))
            duration = report.get("duration") or 0
            check("element %s %s duration" % (tag, name), abs(duration - 3.0) <= 0.05, str(duration))
            check("element %s %s currentTime" % (tag, name), abs((report.get("currentTime") or 0) - duration) <= 0.05,
                  str(report.get("currentTime")))
            # Nothing is lost while the sound output opens: the click at 5 ms is there too.
            check("element %s %s clicks spaced" % (tag, name), whole(moved), str(moved))
            check("element %s %s head whole" % (tag, name), lost is not None and lost <= 2, "%s samples lost" % lost)

    if wanted("page-six"):
        report, y = browser.page("six", {"ops": [["src", "/six.webm"], ["play"], ["ended"]]})
        row("element 6 channels", error=report.get("error"), message=repr(report.get("message")), events=report.get("events"),
            log=report.get("log"), sound_peak=om.peak(y))
        check("six channels no error", report.get("error") is None, str(report))
        check("six channels ended", bool(report.get("ended")), str(report.get("events")))
        check("six channels heard", len(y) > 0 and om.peak(y) > 0.1, str(om.peak(y) if len(y) else None))

    if wanted("page-mse"):
        webm = 'audio/webm; codecs="opus"'
        start = [["mse"], ["add", webm]]
        finish = [["eos"], ["buffered"], ["play"], ["ended"]]
        cases = (
            ("whole", [["append", "/opus.webm"]]),
            ("pieces", [["append", "/opus.webm", 4096]]),
            ("two-inits", [["append", "/part-a.webm"], ["append", "/part-b.webm"]]),
            ("offset-append", [["append", "/part-a.webm"], ["append", "/tail.webm", 0, 1.5]]),
            ("remove-append", [["append", "/opus.webm"], ["remove", 1, 2], ["buffered"], ["append", "/opus.webm"]]),
        )
        for name, steps in cases:
            report, y = browser.page("mse-" + name, {"ops": start + steps + finish})
            shift, moved = heard(y, src)
            row("page mse " + name, buffered=report.get("buffered"), ended=report.get("ended"), duration=report.get("finalDuration"),
                error=report.get("error"), wav_shift=shift, clicks=moved, waiting=sum(1 for e in report.get("events", []) if e.startswith("waiting")))
            check("page mse %s ended" % name, bool(report.get("ended")), str(report.get("events")) + str(report.get("log")))
            check("page mse %s clicks" % name, whole(moved), str(moved))
        report, y = browser.page("mse-offset-only", {"ops": start + [["append", "/opus.webm", 0, 1.5], ["eos"], ["buffered"],
                                                               ["seek", 1.5], ["play"], ["ended"]]})
        shift, moved = heard(y, src)
        row("page mse timestampOffset 1.5", buffered=report.get("buffered"), ended=report.get("ended"), clicks=moved, wav_shift=shift)
        check("page mse offset", bool(report.get("ended")) and whole(moved), str(report))

    if wanted("page-seek"):
        for name in ("opus.ogg", "opus.webm", "opus.mp4", "aac.mp4"):
            for label, ops, target in (
                    ("forward", [["play"], ["at", 0.3], ["seek", 2.0], ["ended"]], 2.0),
                    ("backward", [["play"], ["at", 1.6], ["seek", 0.7], ["ended"]], 0.7),
                    ("near-end", [["play"], ["at", 0.3], ["seek", 2.9], ["ended"]], 2.9)):
                report, y = browser.page("seek-%s-%s" % (name, label), {"ops": [["src", "/" + name]] + ops})
                start = int(round(target * RATE))
                length = min(4800, len(src) - start)
                at, alike = om.find(y[:, 0], src[start:start + length, 0])
                quality = om.snr(y[at:at + length], src[start:start + length]) if at >= 0 else -200
                seeked = [e for e in report.get("log", []) if e.startswith("seeked")]
                row("page seek %s %s" % (name, label), seeked=seeked, currentTime=report.get("currentTime"),
                    ended=report.get("ended"), found=alike, snr100=quality)
                check("page seek %s %s ended" % (name, label), bool(report.get("ended")), str(report))
                check("page seek %s %s position" % (name, label), alike > 0.8, "alike=%.2f snr=%.1f" % (alike, quality))

    if wanted("page-loss"):
        for name in ("drop200ms.ogg", "drop200ms.webm", "drop200ms.mp4", "drop3.webm", "random.webm"):
            report, y = browser.page("loss-" + name, {"ops": [["src", "/" + name], ["play"], ["ended"]]})
            shift, moved = heard(y, src)
            row("page loss " + name, ended=report.get("ended"), duration=report.get("duration"), clicks=moved, peak=om.peak(y))
            check("page loss %s" % name, bool(report.get("ended")) and whole(moved, 48), str(moved))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", default=os.path.join(ROOT, "build/tmp/browser-opus"))
    parser.add_argument("--program", default=os.path.join(ROOT, "build/opus-linux/bin/browser"))
    parser.add_argument("--record", default=os.path.join(ROOT, "build/tmp/opus-record/browser-opus-record"))
    parser.add_argument("--only", choices=("engine", "page"))
    parser.add_argument("--filter", help="comma separated groups to run")
    args = parser.parse_args()
    # A signal ends the run through the finally clauses, so that no process started here is left.
    signal.signal(signal.SIGTERM, lambda number, frame: sys.exit(1))
    out = os.path.abspath(args.out)
    media = os.path.join(out, "media")
    work = os.path.join(out, "work")
    os.makedirs(work, exist_ok=True)
    groups = args.filter.split(",") if args.filter else None
    wanted = lambda name: groups is None or name in groups
    variants = make_files(media)
    if args.only != "page":
        engine_tests(Engine(args.record, media, work), media, variants, wanted)
    if args.only != "engine":
        browser = Browser(args.program, media, work)
        try:
            page_tests(browser, wanted)
        finally:
            browser.stop()
    if failures:
        print("browser-opus-host-test: FAIL (%d of %d checks)" % (len(failures), checks))
        return 1
    print("browser-opus-host-test: PASS (%d checks)" % checks)
    return 0


sys.exit(main())
