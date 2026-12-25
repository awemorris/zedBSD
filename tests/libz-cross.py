#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Round trips between the built libz and the host's zlib module.

Usage: /usr/bin/python3 -I tests/libz-cross.py build/so/libz.so

Only the module's inputs and outputs are used.  Data is compressed by each side
and read back by the other, gzip-framed raw streams are read through the
library's raw inflate, and the acceptance of broken and mutated streams is
compared.  A difference the library's contract does not allow is printed with
the stream in hex and makes the run fail.
"""

import binascii
import ctypes
import random
import sys
import zlib

Z_OK = 0
Z_STREAM_END = 1
Z_DATA_ERROR = -3
Z_BUF_ERROR = -5
Z_NO_FLUSH = 0
Z_SYNC_FLUSH = 2
Z_FULL_FLUSH = 3
Z_FINISH = 4
OUTPUT_LIMIT = 1 << 20

# Broken streams written from RFC 1950 and RFC 1951, with their wrapper size.
TABLE = [
    (15, '7802'), (15, '1f8b'), (15, '7709'), (15, '881c'), (15, '7820'), (-15, '07'), (-15, '06'),
    (-15, '0101000000'), (-15, 'f50000'), (-15, 'fd0000'), (-15, '05000000'), (-15, '1b03'),
    (-15, '033e'), (-15, '0302'), (15, '789c030000000002'), (15, '789c030000000001'),
]


class Stream(ctypes.Structure):
    _fields_ = [
        ('next_in', ctypes.c_void_p), ('avail_in', ctypes.c_uint), ('total_in', ctypes.c_ulong),
        ('next_out', ctypes.c_void_p), ('avail_out', ctypes.c_uint), ('total_out', ctypes.c_ulong),
        ('msg', ctypes.c_char_p), ('state', ctypes.c_void_p), ('zalloc', ctypes.c_void_p),
        ('zfree', ctypes.c_void_p), ('opaque', ctypes.c_void_p), ('data_type', ctypes.c_int),
        ('adler', ctypes.c_ulong), ('reserved', ctypes.c_ulong),
    ]


class Library:
    def __init__(self, path):
        self.lib = ctypes.CDLL(path)
        self.size = ctypes.sizeof(Stream)

    def run(self, init, step_fn, end, data, in_step, out_step, flushes):
        """Feeds data to an initialised stream; returns (result, output, unread)."""
        stream = Stream()
        result = init(ctypes.byref(stream))
        assert result == Z_OK, result
        source = ctypes.create_string_buffer(bytes(data), len(data) + 1)
        room = ctypes.create_string_buffer(out_step)
        base = ctypes.addressof(source)
        out = bytearray()
        given = 0
        flush_points = sorted(flushes)
        while True:
            if stream.avail_in == 0 and given < len(data):
                piece = min(in_step, len(data) - given)
                flush_at = next((p for p, _ in flush_points if p > given), None)
                if flush_at is not None:
                    piece = min(piece, flush_at - given)
                stream.next_in = base + given
                stream.avail_in = piece
                given += piece
            stream.next_out = ctypes.addressof(room)
            stream.avail_out = out_step
            flush = step_fn[1]
            if step_fn[2]:
                if given == len(data):
                    flush = Z_FINISH
                for p, kind in flush_points:
                    if p == given:
                        flush = kind
            result = step_fn[0](ctypes.byref(stream), flush)
            out += room.raw[:out_step - stream.avail_out]
            if result != Z_OK or len(out) > OUTPUT_LIMIT * 4:
                break
            if step_fn[2] and stream.avail_in == 0 and stream.avail_out != 0 and flush_points:
                for p, kind in list(flush_points):
                    if p == given:
                        flush_points.remove((p, kind))
        unread = bytes(data[given - stream.avail_in:])
        end(ctypes.byref(stream))
        return result, bytes(out), unread

    def inflate(self, data, window_bits, in_step, out_step):
        init = lambda s: self.lib.inflateInit2_(s, window_bits, b'1.3.2', self.size)
        return self.run(init, (self.lib.inflate, Z_NO_FLUSH, False), self.lib.inflateEnd, data, in_step, out_step, [])

    def deflate(self, data, window_bits, level, in_step, out_step, flushes):
        init = lambda s: self.lib.deflateInit2_(s, level, 8, window_bits, 8, 0, b'1.3.2', self.size)
        return self.run(init, (self.lib.deflate, Z_NO_FLUSH, True), self.lib.deflateEnd, data, in_step, out_step, flushes)

    def uncompress(self, data, room):
        out = ctypes.create_string_buffer(room + 1)
        length = ctypes.c_ulong(room)
        result = self.lib.uncompress(out, ctypes.byref(length), bytes(data), ctypes.c_ulong(len(data)))
        return result, out.raw[:length.value]


def make_data(rnd, kind, size):
    if kind == 0:
        return b''
    if kind == 1:
        return rnd.randbytes(size)
    if kind == 2:
        words = [b'alpha ', b'beta ', b'gamma ', b'delta ', b'\n', b'the ', b'of ', b'window ']
        return b''.join(rnd.choice(words) for _ in range(size // 5 + 1))[:size]
    if kind == 3:
        return bytes(size)
    block = rnd.randbytes(rnd.choice([3, 30, 700, 5000]))
    return (block * (size // len(block) + 1))[:size]


def module_compresses(library, rnd, failures):
    count = 0
    for level in range(10):
        for window_bits in (15, -15, 9):
            for strategy in range(5):
                data = make_data(rnd, rnd.randrange(5), rnd.randrange(1, 120000))
                packer = zlib.compressobj(level, zlib.DEFLATED, window_bits, 8, strategy)
                cut = len(data) // 3
                packed = packer.compress(data[:cut]) + packer.flush(zlib.Z_SYNC_FLUSH)
                packed += packer.compress(data[cut:2 * cut]) + packer.flush(zlib.Z_FULL_FLUSH)
                packed += packer.compress(data[2 * cut:]) + packer.flush()
                ours = -15 if window_bits < 0 else 15
                for in_step, out_step in ((len(packed), 1 << 20), (7, 4096), (rnd.randrange(1, 3000), rnd.randrange(1, 3000))):
                    result, out, unread = library.inflate(packed, ours, in_step, out_step)
                    count += 1
                    if result != Z_STREAM_END or out != data or unread:
                        failures.append('module level %d wbits %d strategy %d: %d' % (level, window_bits, strategy, result))
                if ours == 15:
                    result, out = library.uncompress(packed, len(data) + 10)
                    count += 1
                    if result != Z_OK or out != data:
                        failures.append('uncompress level %d wbits %d: %d' % (level, window_bits, result))
    return count


def library_compresses(library, rnd, failures):
    count = 0
    for level in range(10):
        for window_bits in (15, -15):
            for trial in range(8):
                data = make_data(rnd, trial % 5, rnd.randrange(0, 200000))
                in_step = rnd.choice([len(data) + 1, 1, 100, 65536])
                if in_step == 1:
                    data = data[:5000]
                out_step = rnd.choice([3, 1000, 1 << 20])
                flushes = []
                if trial % 2 and len(data) > 10:
                    a, b = sorted(rnd.sample(range(1, len(data)), 2))
                    flushes = [(a, rnd.choice([1, Z_SYNC_FLUSH, Z_FULL_FLUSH, 5, 6])), (b, Z_FULL_FLUSH)]
                result, packed, unread = library.deflate(data, window_bits, level, in_step, out_step, flushes)
                count += 1
                reader = zlib.decompressobj(window_bits)
                try:
                    out = reader.decompress(packed)
                except zlib.error as error:
                    failures.append('library level %d wbits %d: module says %s' % (level, window_bits, error))
                    continue
                if result != Z_STREAM_END or out != data or not reader.eof or reader.unused_data:
                    failures.append('library level %d wbits %d trial %d: %d eof %s' % (level, window_bits, trial, result, reader.eof))
    return count


def gzip_framed(library, rnd, failures):
    count = 0
    for trial in range(50):
        data = make_data(rnd, trial % 5, rnd.randrange(0, 50000))
        packer = zlib.compressobj(rnd.randrange(10), zlib.DEFLATED, 31)
        framed = packer.compress(data) + packer.flush()
        assert framed[:2] == b'\x1f\x8b' and framed[3] == 0
        body = framed[10:] + b'next member'
        result, out, unread = library.inflate(body, -15, rnd.choice([1, 9, len(body)]), 1 << 20)
        trailer = unread[:8]
        expected = binascii.crc32(data).to_bytes(4, 'little') + (len(data) & 0xffffffff).to_bytes(4, 'little')
        count += 1
        if result != Z_STREAM_END or out != data or trailer != expected:
            failures.append('gzip trial %d: %d' % (trial, result))
    return count


def module_verdict(data, window_bits):
    reader = zlib.decompressobj(window_bits)
    try:
        out = reader.decompress(data, OUTPUT_LIMIT)
    except zlib.error as error:
        return 'refuse', b'', str(error)
    if reader.eof:
        return 'accept', out, ''
    return 'more', b'', ''


def library_verdict(library, data, window_bits):
    result, out, _ = library.inflate(data, window_bits, len(data), OUTPUT_LIMIT)
    if result == Z_STREAM_END:
        return 'accept', out
    if result == Z_DATA_ERROR:
        return 'refuse', b''
    return 'more', b''


def allowed(window_bits, data, ours, theirs, message):
    """The differences the contract states: 31 or 32 distance codes, FDICT, CINFO."""
    if ours != 'refuse' and 'too many length or distance symbols' in message:
        return 'distance codes 31 or 32'
    if window_bits > 0 and len(data) > 1 and data[1] & 0x20:
        return 'preset dictionary'
    if window_bits > 0 and data[0] >> 4 < 7 and 'invalid distance too far back' in message:
        return 'CINFO'
    return None


def compare_acceptance(library, rnd, failures):
    cases = []
    for window_bits, text in TABLE:
        cases.append((window_bits, bytes.fromhex(text)))
    bases = []
    for level in (0, 1, 6, 9):
        for size in (10, 100, 600, 3000):
            data = make_data(rnd, rnd.randrange(1, 5), size)
            packer = zlib.compressobj(level)
            bases.append(packer.compress(data) + packer.flush())
            result, packed, _ = library.deflate(data, 15, level, len(data) + 1, 1 << 16, [])
            assert result == Z_STREAM_END
            bases.append(packed)
    for _ in range(20000):
        stream = bytearray(rnd.choice(bases))
        window_bits = rnd.choice([15, -15])
        if window_bits < 0:
            stream = stream[2:-4]
        for _ in range(rnd.randrange(1, 5)):
            bit = rnd.randrange(len(stream) * 8)
            stream[bit // 8] ^= 1 << (bit % 8)
        cases.append((window_bits, bytes(stream)))
    counts = {}
    for window_bits, stream in cases:
        data = stream + bytes(64)
        theirs, their_out, message = module_verdict(data, window_bits)
        ours, our_out = library_verdict(library, data, window_bits)
        if theirs == ours and their_out == our_out:
            counts[ours] = counts.get(ours, 0) + 1
            continue
        reason = allowed(window_bits, stream, ours, theirs, message)
        if reason is not None:
            counts[reason] = counts.get(reason, 0) + 1
            continue
        failures.append('differs: wbits %d module %s (%s) library %s: %s' % (window_bits, theirs, message, ours, stream.hex()))
    print('cross: acceptance', len(cases), 'streams', dict(sorted(counts.items())))
    return len(cases)


def main():
    library = Library(sys.argv[1])
    rnd = random.Random(20260101)
    failures = []
    total = module_compresses(library, rnd, failures)
    total += library_compresses(library, rnd, failures)
    total += gzip_framed(library, rnd, failures)
    total += compare_acceptance(library, rnd, failures)
    for line in failures[:30]:
        print('FAIL cross:', line)
    print('cross: %d checks, %d failures' % (total, len(failures)))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
