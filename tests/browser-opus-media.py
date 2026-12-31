# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""The sound files of the Opus tests and the measures of what was played.

The source sound is made here (a sweep in each channel and short clicks at known places), so that where each
part of the played sound belongs is known by hand.  ffmpeg encodes it; the Ogg packets ffmpeg wrote are read
back, and Ogg and WebM streams are written here from them, with packets left out or damaged and with other
pre-skips.
"""

import struct
import subprocess
import wave

import numpy as np
from scipy.signal import fftconvolve

RATE = 48000
SECONDS = 3
LENGTH = RATE * SECONDS
DELAY = 312                                             # libopus's encoder delay at 48 kHz (its pre-skip)
CLICKS = [int(RATE * t) for t in (0.005, 0.5, 1.0, 1.5, 2.0, 2.5)]


def source(channels=2, seconds=SECONDS):
    """The source sound: a sweep (another one on the right) with a click of 2 ms at each place of CLICKS."""
    count = int(RATE * seconds)
    t = np.arange(count) / RATE
    left = 0.25 * np.sin(2 * np.pi * (300 * t + (3000 - 300) / (2 * seconds) * t * t))
    right = 0.25 * np.sin(2 * np.pi * (500 * t + (2000 - 500) / (2 * seconds) * t * t))
    size = 96
    burst = 0.6 * np.hanning(size) * np.sin(2 * np.pi * 2500 * np.arange(size) / RATE)
    for at in CLICKS:
        if at + size <= count:
            left[at:at + size] += burst
            right[at:at + size] += burst
    if channels == 1:
        return left.reshape(-1, 1)
    sound = np.stack([left, right], 1)
    if channels > 2:
        sound = np.stack([left] * channels, 1)
    return sound


def write_wav(path, sound):
    with wave.open(path, "wb") as out:
        out.setnchannels(sound.shape[1])
        out.setsampwidth(2)
        out.setframerate(RATE)
        out.writeframes((np.clip(sound, -1, 1) * 32767).astype("<i2").tobytes())


def read_wav(path):
    with wave.open(path, "rb") as stream:
        data = stream.readframes(stream.getnframes())
        channels = stream.getnchannels()
    return np.frombuffer(data, "<i2").reshape(-1, channels).astype(float) / 32768


def read_raw(path):
    return np.fromfile(path, "<i2").reshape(-1, 2).astype(float) / 32768


def ffmpeg(*arguments):
    subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-y"] + list(arguments), check=True)


# ---- Opus packets and the containers that carry them. ----

def packet_samples(packet):
    """The samples at 48 kHz a packet holds, from its first bytes (RFC 6716 3.1)."""
    toc = packet[0]
    config = toc >> 3
    if config < 12:
        size = (480, 960, 1920, 2880)[config & 3]
    elif config < 16:
        size = (480, 960)[config & 1]
    else:
        size = (120, 240, 480, 960)[config & 3]
    code = toc & 3
    if code == 0:
        return size
    if code in (1, 2):
        return size * 2
    return size * (packet[1] & 0x3F)


def packet_mode(packet):
    config = packet[0] >> 3
    return "silk" if config < 12 else "hybrid" if config < 16 else "celt"


def ogg_crc(data):
    crc = 0
    for byte in data:
        crc ^= byte << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if crc & 0x80000000 else (crc << 1) & 0xFFFFFFFF
    return crc


def ogg_read(path):
    """The packets of an Ogg file of one stream, and the granule position its last page gives."""
    with open(path, "rb") as stream:
        data = stream.read()
    at = 0
    packets = []
    partial = b""
    granule = 0
    while at < len(data):
        assert data[at:at + 4] == b"OggS"
        granule = struct.unpack_from("<q", data, at + 6)[0]
        count = data[at + 26]
        table = data[at + 27:at + 27 + count]
        body = at + 27 + count
        for length in table:
            partial += data[body:body + length]
            body += length
            if length < 255:
                packets.append(partial)
                partial = b""
        at = body
    return packets, granule


def ogg_page(flags, granule, serial, sequence, packet):
    segments = [255] * (len(packet) // 255) + [len(packet) % 255]
    page = bytearray(b"OggS\0")
    page += struct.pack("<BqIII", flags, granule, serial, sequence, 0)
    page += bytes([len(segments)]) + bytes(segments) + packet
    struct.pack_into("<I", page, 22, ogg_crc(page))
    return bytes(page)


class Stream:
    """One Opus stream: its header, and its audio packets each at its place (in samples from the first)."""

    def __init__(self, path):
        packets, granule = ogg_read(path)
        self.head = packets[0]
        self.tags = packets[1]
        self.packets = []
        at = 0
        for packet in packets[2:]:
            self.packets.append((at, packet))
            at += packet_samples(packet)
        self.total = at
        self.granule = granule

    def pre_skip(self):
        return struct.unpack_from("<H", self.head, 10)[0]

    def channels(self):
        return self.head[9]

    def set_pre_skip(self, value):
        head = bytearray(self.head)
        struct.pack_into("<H", head, 10, value)
        self.head = bytes(head)

    def modes(self):
        return sorted(set(packet_mode(packet) for _, packet in self.packets))

    def write_ogg(self, path, lost=(), renumber=False):
        """One packet a page; each page's granule position is where its packet ends.  Pages of the packets in lost
        are left out, so that the page sequence shows the loss, or, with renumber, only the granule positions do."""
        out = ogg_page(2, 0, 7, 0, self.head) + ogg_page(0, 0, 7, 1, self.tags)
        for index, (at, packet) in enumerate(self.packets):
            if index in lost:
                continue
            last = index == len(self.packets) - 1
            end = at + packet_samples(packet)
            if last:
                end = self.granule
            left_out = sum(1 for number in lost if number < index) if renumber else 0
            out += ogg_page(4 if last else 0, end, 7, index + 2 - left_out, packet)
        with open(path, "wb") as stream:
            stream.write(out)

    def write_webm(self, path, cluster_ms=1000, start=0, stop=None):
        """A WebM of the packets [start, stop), with the CodecDelay of the pre-skip, ffmpeg's way."""
        chosen = self.packets[start:stop]
        delay_ns = self.pre_skip() * 1000000000 // RATE
        end_ms = (chosen[-1][0] + packet_samples(chosen[-1][1])) // 48
        header = element(0x1A45DFA3, uint_element(0x4286, 1) + uint_element(0x42F7, 1) + uint_element(0x42F2, 4)
                         + uint_element(0x42F3, 8) + element(0x4282, b"webm") + uint_element(0x4287, 4)
                         + uint_element(0x4285, 2))
        info = element(0x1549A966, uint_element(0x2AD7B1, 1000000) + float_element(0x4489, float(end_ms))
                       + element(0x4D80, b"test") + element(0x5741, b"test"))
        track = element(0xAE, uint_element(0xD7, 1) + uint_element(0x73C5, 1) + uint_element(0x83, 2)
                        + element(0x86, b"A_OPUS") + element(0x63A2, self.head) + uint_element(0x56AA, delay_ns)
                        + uint_element(0x56BB, 80000000)
                        + element(0xE1, float_element(0xB5, 48000.0) + uint_element(0x9F, self.channels())))
        clusters = b""
        body = b""
        base = None
        last = len(chosen) - 1
        for index, (at, packet) in enumerate(chosen):
            time_ms = at // 48
            if base is None or time_ms - base >= cluster_ms:
                if base is not None:
                    clusters += element(0x1F43B675, uint_element(0xE7, base) + body)
                base = time_ms
                body = b""
            block = bytes([0x81]) + struct.pack(">h", time_ms - base)
            padding = self.total - self.granule
            if index == last and stop is None and padding > 0:
                body += element(0xA0, element(0xA1, block + b"\x00" + packet)
                                + uint_element(0x75A2, padding * 1000000000 // RATE))
            else:
                body += element(0xA3, block + b"\x80" + packet)
        clusters += element(0x1F43B675, uint_element(0xE7, base) + body)
        with open(path, "wb") as stream:
            stream.write(header + element(0x18538067, info + element(0x1654AE6B, track) + clusters))


def element(identifier, payload):
    name = identifier.to_bytes((identifier.bit_length() + 7) // 8, "big")
    return name + b"\x01" + len(payload).to_bytes(7, "big") + payload


def uint_element(identifier, value):
    return element(identifier, value.to_bytes(max(1, (value.bit_length() + 7) // 8), "big"))


def float_element(identifier, value):
    return element(identifier, struct.pack(">d", value))


def webm_split(data):
    """A WebM's initialization segment and the rest (its clusters)."""
    at = data.find(b"\x1f\x43\xb6\x75")
    return data[:at], data[at:]


def mp4_set_edit(path, out, pre_skip, total):
    """Writes a copy of ffmpeg's MP4 whose one edit starts pre_skip samples in (version 0 elst, 1000 ticks a second)."""
    with open(path, "rb") as stream:
        data = bytearray(stream.read())
    at = data.find(b"elst")
    assert at > 0 and data[at + 4] == 0
    struct.pack_into(">I", data, at + 12, (total - pre_skip) * 1000 // RATE)
    struct.pack_into(">I", data, at + 16, pre_skip)
    at = data.find(b"dOps")
    struct.pack_into(">H", data, at + 6, pre_skip)
    with open(out, "wb") as stream:
        stream.write(data)


# ---- Measures. ----

def snr(played, expected):
    """The level of the expected sound over the difference, in dB (200 when there is none)."""
    count = min(len(played), len(expected))
    if count == 0:
        return -200.0
    error = ((played[:count] - expected[:count]) ** 2).sum()
    level = (expected[:count] ** 2).sum()
    if error <= 1e-12 * level:
        return 200.0
    return float(10 * np.log10(max(level, 1e-12) / error))


def find(played, piece, around=None, span=None):
    """Where piece is best in played (both one channel): the offset, and how alike they are (0 to 1)."""
    low = 0
    high = len(played)
    if around is not None:
        low = max(0, around - span)
        high = min(len(played), around + len(piece) + span)
    part = played[low:high]
    if len(part) < len(piece):
        return -1, 0.0
    score = fftconvolve(part, piece[::-1], mode="valid")
    energy = fftconvolve(part ** 2, np.ones(len(piece)), mode="valid")
    scale = np.sqrt(np.maximum(energy, 1e-9) * (piece ** 2).sum())
    alike = score / scale
    best = int(np.argmax(alike))
    return low + best, float(alike[best])


def clicks_at(played, expected, places, span=12000):
    """For each place of expected (a sound), how far from it the played sound has that part, in samples."""
    moved = []
    for place in places:
        start = max(0, place - 200)
        piece = expected[start:place + 300, 0]
        if len(piece) < 500:
            moved.append(None)
            continue
        at, alike = find(played[:, 0], piece, start, span)
        moved.append(at - start if alike > 0.5 else None)
    return moved


def best_shift(played, expected, start, span=5000, length=4800):
    """The shift d with played[k] nearest expected[start + d + k] over the first length frames (least squares)."""
    piece = played[:length, 0]
    low = max(0, start - span)
    part = expected[low:start + span + len(piece), 0]
    if len(piece) < 480 or len(part) < len(piece):
        return None
    score = 2 * fftconvolve(part, piece[::-1], mode="valid") - fftconvolve(part ** 2, np.ones(len(piece)), mode="valid")
    return low + int(np.argmax(score)) - start


def peak(sound):
    return float(np.abs(sound).max()) if len(sound) else 0.0
