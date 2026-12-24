#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Tests of libbrotli's decoder with whole streams.

  libbrotli-streams-host-test.py PROGRAM

PROGRAM is tests/libbrotli-unit-host-test.c built; tests/libbrotli-host-test.sh
builds it and runs this.  The streams are written here from the text of
RFC 7932, with the expected output worked out here too, and also checked
against the brotli module of the host's Python, which is used only to compress
and decompress.  Without that module the groups that need it are not run.
"""

import importlib.util
import os
import random
import struct
import subprocess
import sys
import time
import zlib

sys.dont_write_bytecode = True

try:
    import brotli
except ImportError:
    brotli = None

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
LIB = os.path.join(TOP, "userland", "desktop", "libbrotli")
RFC = os.path.join(TOP, "build", "browser-lists", "rfc7932.txt")
EINVAL = 22
ENOMEM = 12


def load_generator():
    """The generator, for its readers of the RFC's Appendices A and B."""
    spec = importlib.util.spec_from_file_location("genbrotli", os.path.join(LIB, "tools", "gen-brotli-dict.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


GEN = load_generator()
with open(RFC, encoding="latin-1") as stream:
    RFC_LINES = stream.read().split("\n")
DICTIONARY = GEN.read_dictionary(RFC_LINES)
NDBITS = GEN.read_ndbits(RFC_LINES)
TRANSFORMS = GEN.read_transforms(RFC_LINES)


def read_luts():
    """Lut0, Lut1 and Lut2 of Section 7.1, as the RFC writes them."""
    luts = []
    for which in range(3):
        index = next(i for i, line in enumerate(RFC_LINES) if line.strip() == "Lut%d :=" % which)
        values = []
        while len(values) < 256:
            index += 1
            line = RFC_LINES[index]
            stripped = line.replace(",", " ").split()
            if stripped and all(word.isdigit() for word in stripped):
                values += [int(word) for word in stripped]
        luts.append(values)
    return luts


LUTS = read_luts()

# Tables of RFC 7932 sections 5 and 6.
INSERT_EXTRA = [0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 12, 14, 24]
INSERT_BASE = [0, 1, 2, 3, 4, 5, 6, 8, 10, 14, 18, 26, 34, 50, 66, 98, 130, 194, 322, 578, 1090, 2114, 6210, 22594]
COPY_EXTRA = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 24]
COPY_BASE = [2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 14, 18, 22, 30, 38, 54, 70, 102, 134, 198, 326, 582, 1094, 2118]
COUNT_EXTRA = [2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 7, 8, 9, 10, 11, 12, 13, 24]
COUNT_BASE = [1, 5, 9, 13, 17, 25, 33, 41, 49, 65, 81, 97, 113, 145, 177, 209, 241, 305, 369, 497, 753, 1265, 2289,
              4337, 8433, 16625]
CELLS = {(0, 0): 128, (0, 1): 192, (0, 2): 384, (1, 0): 256, (1, 1): 320, (1, 2): 512, (2, 0): 448, (2, 1): 576,
         (2, 2): 640}
ORDER = [1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15]

FAILURES = []


def check(good, what):
    if not good:
        FAILURES.append(what)
        if len(FAILURES) <= 30:
            print("FAIL: %s" % what)


class Writer:
    """Bits, the least significant of each byte first."""

    def __init__(self):
        self.data = bytearray()
        self.acc = 0
        self.count = 0

    def put(self, count, value):
        self.acc |= (value & ((1 << count) - 1)) << self.count
        self.count += count
        while self.count >= 8:
            self.data.append(self.acc & 255)
            self.acc >>= 8
            self.count -= 8

    def bits(self):
        return len(self.data) * 8 + self.count

    def align(self):
        if self.count:
            self.put(8 - self.count, 0)

    def raw(self, data):
        assert self.count == 0
        self.data += data

    def code(self, word):
        """A prefix code word, most significant bit first."""
        value, length = word
        for i in range(length - 1, -1, -1):
            self.put(1, value >> i)

    def finish(self):
        out = bytes(self.data)
        if self.count:
            out += bytes([self.acc])
        return out


def canon(lengths):
    """The code words of RFC 3.2 for lengths (0 is absent); one symbol takes no bits."""
    used = [(length, symbol) for symbol, length in enumerate(lengths) if length]
    if len(used) == 1:
        return {used[0][1]: (0, 0)}
    codes = {}
    value = 0
    previous = 0
    for length, symbol in sorted(used):
        value <<= length - previous
        previous = length
        codes[symbol] = (value, length)
        value += 1
    return codes


def balanced(count):
    """A complete code over count symbols with two lengths next to each other."""
    deep = (count - 1).bit_length()
    short = (1 << deep) - count
    return [deep - 1] * short + [deep] * (count - short)


def random_lengths(rng, alphabet, used, longest):
    """A random complete code of used symbols with lengths up to longest."""
    depths = [0]
    deep = rng.random() < 0.5
    while len(depths) < used:
        open_leaves = [i for i, d in enumerate(depths) if d < longest]
        if deep and rng.random() < 0.5:
            chosen = max(open_leaves, key=lambda i: depths[i])
        else:
            chosen = rng.choice(open_leaves)
        depths[chosen] += 1
        depths.append(depths[chosen])
    lengths = [0] * alphabet
    for symbol, depth in zip(rng.sample(range(alphabet), used), depths):
        lengths[symbol] = depth
    return lengths


def write_simple(w, symbols, alphabet, select=0):
    """A simple prefix code (RFC 3.4); returns the lengths it stands for."""
    w.put(2, 1)
    w.put(2, len(symbols) - 1)
    for symbol in symbols:
        w.put((alphabet - 1).bit_length(), symbol)
    if len(symbols) == 4:
        w.put(1, select)
    shape = {1: [1], 2: [1, 1], 3: [1, 2, 2], 4: [[2, 2, 2, 2], [1, 2, 3, 3]][select]}[len(symbols)]
    lengths = [0] * alphabet
    for symbol, length in zip(symbols, shape):
        lengths[symbol] = length
    return lengths


def write_lengths_code(w, cl_lengths, skip):
    """The lengths of the code length codes, from position skip of the order."""
    depth_code = canon([2, 4, 3, 2, 2, 4])
    w.put(2, skip)
    space = 0
    for symbol in ORDER[skip:]:
        length = cl_lengths[symbol]
        w.code(depth_code[length])
        if length:
            space += 32 >> length
        if space >= 32:
            break


def write_complex(w, lengths, rng):
    """A complex prefix code (RFC 3.5) writing every length on its own."""
    last = max(i for i, length in enumerate(lengths) if length)
    sequence = lengths[:last + 1]
    values = sorted(set(sequence))
    cl_lengths = [0] * 18
    if len(values) == 1:
        cl_lengths[values[0]] = 1 + rng.randrange(5)
    else:
        for value, length in zip(values, balanced(len(values))):
            cl_lengths[value] = length
    skips = [0]
    if not cl_lengths[1] and not cl_lengths[2]:
        skips.append(2)
        if not cl_lengths[3]:
            skips.append(3)
    write_lengths_code(w, cl_lengths, rng.choice(skips))
    cl = canon(cl_lengths)
    for length in sequence:
        w.code(cl[length])


def write_code(w, lengths, rng):
    """Writes lengths as a simple code where one has the shape, and as a complex one otherwise."""
    used = [s for s, length in enumerate(lengths) if length]
    alphabet = len(lengths)
    if len(used) == 1:
        write_simple(w, used, alphabet)
    elif len(used) == 2 and all(lengths[s] == 1 for s in used) and rng.random() < 0.5:
        write_simple(w, rng.sample(used, 2), alphabet)
    else:
        write_complex(w, lengths, rng)


def write_number(w, value):
    """The variable-length code of the numbers 1 to 256 (RFC 9.2)."""
    if value == 1:
        w.put(1, 0)
        return
    w.put(1, 1)
    if value == 2:
        w.put(3, 0)
        return
    width = (value - 1).bit_length() - 1
    w.put(3, width)
    w.put(width, value - 1 - (1 << width))


def write_window(w, lgwin):
    if lgwin == 16:
        w.put(1, 0)
    elif lgwin == 17:
        w.put(1, 1)
        w.put(3, 0)
        w.put(3, 0)
    elif lgwin > 17:
        w.put(1, 1)
        w.put(3, lgwin - 17)
    else:
        w.put(1, 1)
        w.put(3, 0)
        w.put(3, lgwin - 8)


def apply_transform(word, transform_id):
    prefix, kind, suffix = TRANSFORMS[transform_id]
    body = bytearray(word)
    if kind == 1 or kind == 2:
        capitalize(body, kind == 2)
    elif 3 <= kind <= 11:
        k = kind - 2
        body = body[k:] if k <= len(body) else bytearray()
    elif kind >= 12:
        k = kind - 11
        body = body[:len(body) - k] if k <= len(body) else bytearray()
    return prefix + bytes(body) + suffix


def capitalize(word, every):
    at = 0
    while at < len(word):
        first = word[at]
        if first < 0xC0:
            width = 1
            flip = 0x20 if 0x61 <= first <= 0x7A else 0
        elif first < 0xE0:
            width = 2
            flip = 0x20
        else:
            width = 3
            flip = 0x05
        if width <= len(word) - at:
            word[at + width - 1] ^= flip
        at += width
        if not every:
            break


def word_offset(length, index):
    return sum(l << NDBITS[l] for l in range(4, length)) + index * length


def dictionary_word(transform_id, length, index):
    offset = word_offset(length, index)
    return apply_transform(DICTIONARY[offset:offset + length], transform_id)


def range_code(base, extra, value):
    for code in range(len(base) - 1, -1, -1):
        if base[code] <= value < base[code] + (1 << extra[code]):
            return code
    raise ValueError(value)


def forward_recency(values, trees):
    order = list(range(trees))
    out = []
    for value in values:
        index = order.index(value)
        out.append(index)
        order.pop(index)
        order.insert(0, value)
    return out


def inverse_recency(positions, trees):
    order = list(range(trees))
    out = []
    for position in positions:
        value = order.pop(position)
        order.insert(0, value)
        out.append(value)
    return out


def write_map(w, rng, stored, trees, recency, runmax):
    """The context map of the stored numbers (RFC 7.3) with runmax run symbols."""
    if runmax == 0:
        w.put(1, 0)
    else:
        w.put(1, 1)
        w.put(4, runmax - 1)
    lengths = balanced(trees + runmax)
    write_code(w, lengths, rng)
    codes = canon(lengths)
    index = 0
    while index < len(stored):
        if stored[index] != 0:
            w.code(codes[stored[index] + runmax])
            index += 1
            continue
        zeros = 1
        while index + zeros < len(stored) and stored[index + zeros] == 0:
            zeros += 1
        index += zeros
        while zeros:
            if zeros == 1 or runmax == 0 or rng.random() < 0.1:
                w.code(codes[0])
                zeros -= 1
                continue
            symbol = min(runmax, zeros.bit_length() - 1)
            extra = min(zeros - (1 << symbol), (1 << symbol) - 1)
            w.code(codes[symbol])
            w.put(symbol, extra)
            zeros -= (1 << symbol) + extra
    w.put(1, recency)


def random_map(rng, size, trees):
    """A map and its stored numbers: (map, stored, recency)."""
    recency = rng.randrange(2)
    stored = []
    zero_share = rng.choice([0.0, 0.5, 0.95, 1.0])
    for _ in range(size):
        if rng.random() < zero_share:
            stored.append(0)
        else:
            stored.append(rng.randrange(trees))
    if recency:
        return inverse_recency(stored, trees), stored, 1
    return list(stored), stored, 0


class Blocks:
    """The block switches of one category, written as their elements are."""

    def __init__(self, w, rng, types):
        self.w = w
        self.rng = rng
        self.types = types
        self.type = 0
        self.previous = 1
        self.remaining = 0
        self.type_codes = None
        self.count_codes = None

    def header(self):
        write_number(self.w, self.types)
        if self.types < 2:
            return
        type_lengths = balanced(self.types + 2)
        count_lengths = balanced(26)
        write_code(self.w, type_lengths, self.rng)
        write_code(self.w, count_lengths, self.rng)
        self.type_codes = canon(type_lengths)
        self.count_codes = canon(count_lengths)
        self.write_count()

    def write_count(self):
        code = self.rng.choice([0, 0, 1, 2, 3, 4, 5, 8, 12])
        extra = self.rng.randrange(1 << COUNT_EXTRA[code])
        self.w.code(self.count_codes[code])
        self.w.put(COUNT_EXTRA[code], extra)
        self.remaining = COUNT_BASE[code] + extra

    def element(self):
        if self.types < 2:
            return 0
        if self.remaining == 0:
            target = self.rng.randrange(self.types)
            symbols = [target + 2]
            if target == self.previous:
                symbols.append(0)
            if target == (self.type + 1) % self.types:
                symbols.append(1)
            self.w.code(self.type_codes[self.rng.choice(symbols)])
            self.previous = self.type
            self.type = target
            self.write_count()
        self.remaining -= 1
        return self.type


class Stream:
    """A stream being written, with the output it must give."""

    def __init__(self, rng, lgwin=22):
        self.rng = rng
        self.w = Writer()
        self.out = bytearray()
        self.ring = [4, 11, 15, 16]
        self.window = (1 << lgwin) - 16
        write_window(self.w, lgwin)

    def start(self, mlen, last):
        self.w.put(1, last)
        if last:
            self.w.put(1, 0)
        nibbles = max(4, (mlen - 1).bit_length() + 3 >> 2)
        self.w.put(2, nibbles - 4)
        self.w.put(4 * nibbles, mlen - 1)

    def metadata(self, data):
        self.w.put(1, 0)
        self.w.put(2, 3)
        self.w.put(1, 0)
        width = 0 if not data else max(1, (len(data) - 1).bit_length() + 7 >> 3)
        self.w.put(2, width)
        if width:
            self.w.put(8 * width, len(data) - 1)
        self.w.align()
        self.w.raw(data)

    def uncompressed(self, data):
        self.start(len(data), 0)
        self.w.put(1, 1)
        self.w.align()
        self.w.raw(data)
        self.out += data

    def end(self):
        """The empty last meta-block; returns the bytes of the stream."""
        self.w.put(1, 1)
        self.w.put(1, 1)
        return self.w.finish()

    def compressed(self, commands, last=False, types=(1, 1, 1), npostfix=0, ndirect=0, modes=None, literal_trees=1,
                   distance_trees=1, literal_lengths=None, literal_map=None, distance_map=None, runmax=None,
                   insert_lengths=None, distance_lengths=None, mlen=None):
        """
        One compressed meta-block.  commands are (literals, copy length, distance),
        where distance is None (the literals end the meta-block), "implicit",
        ("sym", symbol), ("dist", distance) or ("word", transform, index).
        """
        rng = self.rng
        w = self.w
        modes = modes or [0] * types[0]
        if mlen is None:
            total = 0
            for literals, copy, distance in commands:
                total += len(literals)
                if distance is None:
                    continue
                if distance != "implicit" and distance[0] == "word":
                    total += len(dictionary_word(distance[1], copy, distance[2]))
                else:
                    total += copy
            mlen = total
        self.start(mlen, last)
        if not last:
            w.put(1, 0)
        blocks = [Blocks(w, rng, t) for t in types]
        for block in blocks:
            block.header()
        w.put(2, npostfix)
        w.put(4, ndirect >> npostfix)
        for mode in modes:
            w.put(2, mode)

        maps = []
        for trees, size, given in ((literal_trees, 64 * types[0], literal_map),
                                   (distance_trees, 4 * types[2], distance_map)):
            write_number(w, trees)
            if trees < 2:
                maps.append([0] * size)
                continue
            if given is None:
                map_values, stored, recency = random_map(rng, size, trees)
            else:
                recency = rng.randrange(2)
                map_values = given
                stored = forward_recency(given, trees) if recency else list(given)
            limit = rng.randrange(17) if runmax is None else runmax
            write_map(w, rng, stored, trees, recency, limit)
            maps.append(map_values)

        distance_alphabet = 16 + ndirect + (48 << npostfix)
        literal_lengths = literal_lengths or [random_lengths(rng, 256, 256, 15) for _ in range(literal_trees)]
        insert_lengths = insert_lengths or [balanced(704) for _ in range(types[1])]
        distance_lengths = distance_lengths or [balanced(distance_alphabet) for _ in range(distance_trees)]
        codes = []
        for group in (literal_lengths, insert_lengths, distance_lengths):
            for lengths in group:
                write_code(w, lengths, rng)
            codes.append([canon(lengths) for lengths in group])
        literal_codes, insert_codes, distance_codes = codes

        end = len(self.out) + mlen
        for literals, copy, distance in commands:
            insert_type = blocks[1].element()
            insert_code = range_code(INSERT_BASE, INSERT_EXTRA, len(literals))
            copy_code = range_code(COPY_BASE, COPY_EXTRA, copy)
            implicit = distance == "implicit" and insert_code < 8 and copy_code < 16
            if implicit:
                cell = 0 if copy_code < 8 else 64
            else:
                cell = CELLS[(insert_code >> 3, copy_code >> 3)]
            symbol = cell + ((insert_code & 7) << 3) + (copy_code & 7)
            w.code(insert_codes[insert_type][symbol])
            w.put(INSERT_EXTRA[insert_code], len(literals) - INSERT_BASE[insert_code])
            w.put(COPY_EXTRA[copy_code], copy - COPY_BASE[copy_code])

            for byte in literals:
                block_type = blocks[0].element()
                p1 = self.out[-1] if len(self.out) > 0 else 0
                p2 = self.out[-2] if len(self.out) > 1 else 0
                mode = modes[block_type]
                if mode == 0:
                    context = p1 & 63
                elif mode == 1:
                    context = p1 >> 2
                elif mode == 2:
                    context = LUTS[0][p1] | LUTS[1][p2]
                else:
                    context = (LUTS[2][p1] << 3) | LUTS[2][p2]
                tree = maps[0][64 * block_type + context]
                w.code(literal_codes[tree][byte])
                self.out.append(byte)

            if len(self.out) >= end or distance is None:
                continue

            push = True
            if implicit:
                value = self.ring[0]
                push = False
            else:
                block_type = blocks[2].element()
                context = min(copy, 5) - 2
                tree = maps[1][4 * block_type + context]
                reach = min(self.window, len(self.out))
                if distance == "implicit":
                    distance = ("sym", 0)
                if distance[0] == "sym":
                    symbol = distance[1]
                    value = self.short_distance(symbol)
                    extra, width = 0, 0
                    push = symbol != 0
                else:
                    if distance[0] == "word":
                        transform_id, index = distance[1], distance[2]
                        value = reach + 1 + (transform_id << NDBITS[copy]) + index
                    else:
                        value = distance[1]
                    symbol, width, extra = self.encode_distance(value, npostfix, ndirect)
                w.code(distance_codes[tree][symbol])
                w.put(width, extra)

            reach = min(self.window, len(self.out))
            if value <= 0:
                continue
            if value <= reach:
                for _ in range(copy):
                    self.out.append(self.out[-value])
            else:
                push = False
                word_id = value - reach - 1
                bits = NDBITS[copy] if copy <= 24 else 0
                transform_id = word_id >> bits
                if 4 <= copy <= 24 and transform_id < 121:
                    self.out += dictionary_word(transform_id, copy, word_id & ((1 << bits) - 1))
            if push:
                self.ring = [value] + self.ring[:3]
        return self

    def short_distance(self, symbol):
        if symbol < 4:
            return self.ring[symbol]
        if symbol < 10:
            base, step = self.ring[0], symbol - 4
        else:
            base, step = self.ring[1], symbol - 10
        delta = step // 2 + 1
        return base - delta if step % 2 == 0 else base + delta

    def encode_distance(self, value, npostfix, ndirect):
        if value <= ndirect:
            return 15 + value, 0, 0
        rest = value - ndirect - 1
        low = rest & ((1 << npostfix) - 1)
        high = rest >> npostfix
        for hcode in range(0, 48):
            width = 1 + (hcode >> 1)
            offset = ((2 + (hcode & 1)) << width) - 4
            if offset <= high < offset + (1 << width):
                return 16 + ndirect + (hcode << npostfix) + low, width, high - offset
        raise ValueError(value)


class Batch:
    """The batch program, once for all the cases collected."""

    def __init__(self, program):
        self.program = program

    def run(self, cases):
        request = bytearray()
        for data, out_size in cases:
            request += struct.pack("<II", len(data), out_size)
            request += data
        result = subprocess.run([self.program, "batch"], input=bytes(request), capture_output=True, timeout=280)
        if result.returncode != 0 or result.stderr:
            sys.stdout.write(result.stderr.decode("latin-1")[-4000:])
            raise SystemExit("batch failed with %d" % result.returncode)
        reply = result.stdout
        at = 0
        answers = []
        for _ in cases:
            error, length, used = struct.unpack_from("<III", reply, at)
            at += 12
            answers.append((error, reply[at:at + length], used))
            at += length
        assert at == len(reply)
        return answers


def module_decode(data):
    try:
        return brotli.decompress(bytes(data))
    except brotli.error:
        return None


def compare(batch, inputs, label, out_size=None):
    """
    Each input must decode as the module decodes it: accepted by the module
    with all of it used, the same output; refused, EINVAL or less used.
    """
    expected = [module_decode(data) for data in inputs]
    cases = []
    for data, output in zip(inputs, expected):
        if out_size is not None:
            size = out_size
        elif output is None:
            size = 1 << 16
        else:
            size = max(len(output), 1 << 16)
        cases.append((data, size))
    answers = batch.run(cases)
    differences = []
    partial = []
    for data, output, (_, size), (error, got, used) in zip(inputs, expected, cases, answers):
        if error not in (0, EINVAL):
            differences.append((data, "error %d" % error))
        elif output is not None and len(output) <= size:
            if error != 0 or got != output or used != len(data):
                differences.append((data, "module accepts, we give %d used %d" % (error, used)))
        elif output is not None:
            if error != EINVAL:
                differences.append((data, "output over the room accepted"))
        elif error == 0:
            if used >= len(data):
                differences.append((data, "module refuses, we accept all of it"))
            else:
                partial.append((data[:used], got))
    for head, got in partial:
        if module_decode(head) != got:
            differences.append((head, "partial input decodes differently"))
    for data, why in differences[:10]:
        check(False, "%s: %s: %s" % (label, why, data.hex()[:400]))
    check(not differences, "%s: %d differences" % (label, len(differences)))
    return len(inputs)


def module_agrees(data, expected):
    """Whether the module decodes data to expected (None: refuses it); true without the module."""
    return brotli is None or module_decode(data) == expected


def valid(batch, streams, label):
    """Streams with a known output: ours and the module's must both give it."""
    cases = [(data, len(output)) for data, output in streams]
    answers = batch.run(cases)
    for number, ((data, output), (error, got, used)) in enumerate(zip(streams, answers)):
        check(module_agrees(data, output), "%s %d: the module disagrees with the writer" % (label, number))
        check(error == 0 and got == output and used == len(data),
              "%s %d: error %d, %d of %d bytes, used %d of %d" % (label, number, error, len(got), len(output), used, len(data)))
    return len(streams)


def refused(batch, streams, label, out_size=1 << 16, module=True):
    """Streams that must be refused with EINVAL."""
    answers = batch.run([(data, out_size) for data in streams])
    for number, (data, (error, _, _)) in enumerate(zip(streams, answers)):
        check(error == EINVAL, "%s %d: error %d, not EINVAL" % (label, number, error))
        if module:
            check(module_agrees(data, None), "%s %d: the module accepts it" % (label, number))
    return len(streams)


def literals(rng, count):
    pools = [bytes(range(256)), b"abcdefghij ABC.,;'\"(=)\t\n", bytes(range(0x80, 0x100)), b"\x00\x01\xff\x7f\x80\x40\x10"]
    pool = rng.choice(pools)
    return bytes(rng.choice(pool) for _ in range(count))


def random_stream(rng):
    """A valid stream of random meta-blocks of every kind."""
    stream = Stream(rng, rng.randrange(10, 25))
    for _ in range(rng.randrange(1, 5)):
        kind = rng.random()
        if kind < 0.1:
            stream.metadata(bytes(rng.randrange(256) for _ in range(rng.choice([0, 1, 17, 300]))))
        elif kind < 0.2:
            stream.uncompressed(literals(rng, rng.randrange(1, 200)))
        else:
            random_compressed(rng, stream)
    return stream.end(), bytes(stream.out)


def random_compressed(rng, stream, types=None, npostfix=None, ndirect=None, count=None):
    types = types or [rng.choice([1, 1, 2, 3, 5]) for _ in range(3)]
    npostfix = rng.randrange(4) if npostfix is None else npostfix
    ndirect = (rng.choice([0, 1, 7, 15]) << npostfix) if ndirect is None else ndirect
    literal_trees = rng.choice([1, 2, 3, 6])
    distance_trees = rng.choice([1, 2, 4])
    commands = []
    ring = list(stream.ring)
    length = len(stream.out)
    for number in range(count or rng.randrange(1, 40)):
        lits = literals(rng, rng.choice([0, 0, 1, 2, 5, 9, 33, 130]))
        length += len(lits)
        reach = min(stream.window, length)
        choice = rng.random()
        copy = rng.choice([2, 3, 4, 5, 6, 9, 13, 24, 40, 100])
        if choice < 0.2 or reach == 0:
            copy = rng.randrange(4, 25)
            transform = rng.randrange(121)
            index = rng.randrange(1 << NDBITS[copy])
            distance = ("word", transform, index)
            produced = len(dictionary_word(transform, copy, index))
        elif choice < 0.45:
            usable = []
            for symbol in range(16):
                value = probe(ring, symbol)
                if 0 < value <= reach:
                    usable.append(symbol)
            if not usable:
                distance = ("dist", 1 + rng.randrange(reach))
                ring = [distance[1]] + ring[:3]
            else:
                symbol = rng.choice(usable)
                distance = ("sym", symbol)
                if symbol != 0:
                    ring = [probe(ring, symbol)] + ring[:3]
            produced = copy
        elif choice < 0.55 and 0 < ring[0] <= reach:
            distance = "implicit"
            produced = copy
        else:
            value = 1 + rng.randrange(min(reach, rng.choice([4, 20, 200, 70000])))
            distance = ("dist", value)
            ring = [value] + ring[:3]
            produced = copy
        length += produced
        commands.append((lits, copy, distance))
    # A last command that makes nothing would not be read: the meta-block has ended.
    if length == len(stream.out) or produced == 0:
        commands.append((b"x", 2, None))
    elif rng.random() < 0.3:
        commands.append((b"z", 2, None))
    stream.compressed(commands, types=types, npostfix=npostfix, ndirect=ndirect,
                      modes=[rng.randrange(4) for _ in range(types[0])], literal_trees=literal_trees,
                      distance_trees=distance_trees)


def probe(ring, symbol):
    if symbol < 4:
        return ring[symbol]
    base = ring[0] if symbol < 10 else ring[1]
    step = symbol - (4 if symbol < 10 else 10)
    delta = step // 2 + 1
    return base - delta if step % 2 == 0 else base + delta


def test_generated(program):
    """G: the word bits and the context tables."""
    tables = subprocess.run([program, "tables"], capture_output=True, check=True,
                            timeout=60).stdout.split()
    bits = list(bytes.fromhex(tables[3].decode()))
    check(bits == NDBITS, "G3: the word bits are not NDBITS")
    check(sum(l << bits[l] for l in range(4, 25)) == 122784, "G3: the sizes do not add up")
    for number, crc in enumerate((0x8E91EFB7, 0xD01A32F4, 0x0DD7A0D6)):
        data = bytes.fromhex(tables[number].decode())
        check(zlib.crc32(data) == crc, "G4: table %d has CRC-32 0x%08x" % (number, zlib.crc32(data)))
        check(list(data) == LUTS[number], "G4: table %d differs from the RFC's" % number)


def test_maps(program, batch):
    """D7: context maps read directly."""
    rng = random.Random(7)
    request = bytearray()
    expected = []
    for number in range(200):
        trees = rng.choice([2, 3, 16, 100, 255, 256])
        size = rng.choice([4, 64, 128, 1024, 16384]) if number > 2 else 16384
        if number == 0:
            trees = 256
        values, stored, recency = random_map(rng, size, trees)
        w = Writer()
        write_map(w, rng, stored, trees, recency, rng.randrange(17))
        data = w.finish()
        request += struct.pack("<III", trees, size, len(data)) + data
        expected.append((size, w.bits(), bytes(values)))
    result = subprocess.run([program, "maps"], input=bytes(request), capture_output=True, timeout=200)
    check(result.returncode == 0 and not result.stderr, "D7: unit maps failed %s" % result.stderr.decode()[-2000:])
    at = 0
    for number, (size, bits, values) in enumerate(expected):
        error, used = struct.unpack_from("<II", result.stdout, at)
        at += 8
        got = result.stdout[at:at + size]
        at += size
        check(error == 0 and used == bits and got == values, "D7 map %d: error %d" % (number, error))
    return len(expected)


def test_words(batch):
    """W2 and W3: every transformation on every length."""
    rng = random.Random(21)
    streams = []
    for transform in range(121):
        stream = Stream(rng, rng.choice([10, 16, 22]))
        commands = []
        for length in range(4, 25):
            count = 1 << NDBITS[length]
            for index in (0, count - 1, rng.randrange(count)):
                commands.append((b"", length, ("word", transform, index)))
        commands.append((b"", 4, ("word", 0, 0)))
        stream.compressed(commands)
        streams.append((stream.end(), bytes(stream.out)))
    number = valid(batch, streams, "W2")

    bad = []
    stream = Stream(rng)
    stream.compressed([(b"", 4, ("dist", 1 + (121 << NDBITS[4])))], mlen=20)
    bad.append(stream.end())
    for length in (3, 25):
        stream = Stream(rng)
        stream.compressed([(b"", length, ("dist", 1))], mlen=40)
        bad.append(stream.end())
    for transform, length in ((0, 4), (7, 9), (3, 12)):
        stream = Stream(rng)
        produced = len(dictionary_word(transform, length, 0))
        stream.compressed([(b"", length, ("word", transform, 0))], mlen=produced - 1)
        bad.append(stream.end())
    return number + refused(batch, bad, "W3")


def test_complex_streams(batch):
    """D: complex codes and maps with unused trees, in streams."""
    rng = random.Random(8)
    streams = []

    # Every literal 8 from the single code length symbol 16, and from the single symbol 8.
    for single in (16, 8):
        stream = Stream(rng)
        w = stream.w
        stream.start(256, 0)
        w.put(1, 0)
        for _ in range(3):
            write_number(w, 1)
        w.put(6, 0)
        w.put(2, 0)
        write_number(w, 1)
        write_number(w, 1)
        cl = [0] * 18
        cl[single] = 2
        write_lengths_code(w, cl, 0)
        if single == 16:
            for extra in (2, 2, 2, 1):
                w.put(2, extra)
        insert = [0] * 704
        insert_code = range_code(INSERT_BASE, INSERT_EXTRA, 256)
        symbol = CELLS[(insert_code >> 3, 0)] + ((insert_code & 7) << 3)
        write_simple(w, [symbol], 704)
        write_simple(w, [0], 16 + 48)
        w.put(INSERT_EXTRA[insert_code], 256 - INSERT_BASE[insert_code])
        for byte in range(256):
            w.code((byte, 8))
        stream.out += bytes(range(256))
        streams.append((stream.end(), bytes(stream.out)))

    # Trees that no map entry names.
    for trees in (3, 20):
        stream = Stream(rng)
        values = [rng.randrange(2) for _ in range(64)]
        stream.compressed([(literals(rng, 50), 2, None)], literal_trees=trees, literal_map=values,
                          literal_lengths=[random_lengths(rng, 256, 256, 15) for _ in range(trees)])
        streams.append((stream.end(), bytes(stream.out)))
    return valid(batch, streams, "D")


def test_custom(batch):
    """S4: meta-blocks of every kind, block types, distances and contexts."""
    rng = random.Random(4)
    streams = []

    stream = Stream(rng)
    stream.metadata(b"")
    stream.metadata(b"m")
    stream.metadata(b"x" * 257)
    stream.metadata(b"y" * 70000)
    stream.uncompressed(b"hello, hello")
    stream.compressed([(b"abc", 9, ("dist", 3))])
    stream.metadata(b"")
    stream.uncompressed(b"z" * 70000)
    stream.compressed([(b"", 30, ("dist", 1))])
    streams.append((stream.end(), bytes(stream.out)))

    # 256 block types of each category.
    for _ in range(3):
        stream = Stream(rng)
        random_compressed(rng, stream, types=[256, 256, 256], count=300)
        streams.append((stream.end(), bytes(stream.out)))

    # Every NPOSTFIX with the ends of NDIRECT, the small and the far distances.
    for npostfix in range(4):
        for ndirect in (0, 1 << npostfix, 15 << npostfix):
            stream = Stream(rng, 24)
            stream.uncompressed(literals(rng, 200000))
            commands = []
            for value in [1, 2, 3, 4, 5, 15, 16, 100, 1000, 30000, 199999] + list(range(17, 140, 7)):
                commands.append((b"", rng.randrange(2, 12), ("dist", value)))
            commands.append((b"", 4, ("dist", 1)))
            stream.compressed(commands, npostfix=npostfix, ndirect=ndirect)
            streams.append((stream.end(), bytes(stream.out)))

    # Each of the 16 symbols about the last distances.
    stream = Stream(rng)
    stream.uncompressed(literals(rng, 500))
    commands = [(b"", 3, ("dist", 40)), (b"", 3, ("dist", 30)), (b"", 3, ("dist", 20)), (b"", 3, ("dist", 10))]
    for symbol in range(16):
        commands.append((b"", 3, ("sym", symbol)))
        commands.append((b"", 3, ("dist", 40 + symbol)))
    stream.compressed(commands)
    streams.append((stream.end(), bytes(stream.out)))

    # Long inserts and copies with 24 extra bits, from single symbols.
    for length in (22594, 100000, 1 << 22):
        stream = Stream(rng, 24)
        stream.compressed([(b"a" * length, 2, None)],
                          literal_lengths=[[1 if s == ord("a") else 0 for s in range(256)]])
        streams.append((stream.end(), bytes(stream.out)))
        stream = Stream(rng, 24)
        stream.compressed([(b"ab", length if length > 2117 else 2118, ("dist", 2))])
        streams.append((stream.end(), bytes(stream.out)))

    # Every context mode, chosen by the block type.
    for _ in range(20):
        stream = Stream(rng)
        stream.compressed([(literals(rng, 400), 2, None)], types=(4, 1, 1), modes=[0, 1, 2, 3], literal_trees=8)
        streams.append((stream.end(), bytes(stream.out)))

    for _ in range(300):
        streams.append(random_stream(rng))
    number = valid(batch, streams, "S4")

    # A distance that comes to 0 or less, and one far beyond the dictionary.
    bad = []
    for first, symbol in ((1, 4), (2, 8), (3, 8)):
        stream = Stream(rng)
        stream.uncompressed(b"abcdefgh")
        stream.compressed([(b"", 3, ("dist", first)), (b"", 3, ("sym", symbol))], mlen=6)
        bad.append(stream.end())
    for first, symbol in ((1, 10), (2, 12)):
        stream = Stream(rng)
        stream.uncompressed(b"abcdefgh")
        stream.compressed([(b"", 3, ("dist", 7)), (b"", 3, ("dist", first)), (b"", 3, ("dist", 5)),
                           (b"", 3, ("sym", symbol))], mlen=12)
        bad.append(stream.end())
    for hcode in (44, 47):
        stream = Stream(rng)
        nbits = 1 + (hcode >> 1)
        stream.compressed([(b"", 4, ("dist", (((2 + (hcode & 1)) << nbits) - 4) + 1 + (1 << 23)))], mlen=4)
        bad.append(stream.end())
    return number + refused(batch, bad, "S4 bad")


def test_compressed(batch):
    """S1, S2 and S3: streams of the module's compressor."""
    rng = random.Random(2)
    empty = [(bytes([6]), b""), (bytes([6]) + b"tail", None)]
    answers = batch.run([(data, 0) for data, _ in empty])
    for (data, _), (error, got, used) in zip(empty, answers):
        check(error == 0 and got == b"" and used == 1, "S1: %s" % data.hex())

    files = [RFC, os.path.join(HERE, "libbrotli-unit-host-test.c"), os.path.join(LIB, "brotli.c"),
             os.path.join(LIB, "decode.c"), os.path.join(LIB, "tools", "gen-brotli-dict.py"),
             os.path.join(LIB, "dictionary.c")]
    contents = [open(path, "rb").read() for path in files]
    japanese = ("\u65e5\u672c\u8a9e\u306e\u6587\u7ae0\u3067\u3059\u3002\u5727\u7e2e\u306e\u8a66\u9a13\u3002" * 500).encode()
    russian = ("\u041f\u0440\u0438\u0432\u0435\u0442, \u043c\u0438\u0440! \u042d\u0442\u043e \u043f\u0440\u043e\u0432\u0435\u0440\u043a\u0430. " * 500).encode()
    signed = b"".join(struct.pack("<h", int(3000 * ((i % 97) - 48) / 48) + rng.randrange(-20, 20)) for i in range(20000))
    small = [b"", b"x", b"abcabcabcabc" * 3, japanese, russian, signed, bytes(rng.randrange(256) for _ in range(65536))]

    made = []
    for data in small + contents[1:4]:
        for quality in range(12):
            for mode in (0, 1, 2):
                made.append((brotli.compress(data, mode=mode, quality=quality, lgwin=22), data))
        for lgwin in range(10, 25):
            for quality in (1, 5, 11):
                made.append((brotli.compress(data, quality=quality, lgwin=lgwin), data))
    for data in [b"a" * (1 << 20), contents[0], contents[5]]:
        for quality, lgwin, mode in ((1, 22, 0), (5, 18, 1), (9, 22, 2), (11, 22, 0), (11, 10, 1)):
            made.append((brotli.compress(data, mode=mode, quality=quality, lgwin=lgwin), data))
    number = valid(batch, made, "S2")

    exact = [(brotli.compress(data, quality=q), data) for data in small[2:5] + contents[2:4] for q in (1, 11)]
    exact += [random_stream(rng) for _ in range(100)]
    exact = [item for item in exact if item[1]]
    answers = batch.run([(data, len(output)) for data, output in exact])
    for (data, output), (error, got, _) in zip(exact, answers):
        check(error == 0 and got == output, "S3: the exact room fails")
    answers = batch.run([(data, len(output) - 1) for data, output in exact])
    for (data, output), (error, got, _) in zip(exact, answers):
        check(error == EINVAL, "S3: a byte less gives %d" % error)
    return number + 2 * len(exact) + 2


def small_streams(rng):
    streams = []
    words = [b"", b"a", b"hello hello hello", b"the quick brown fox jumps over the lazy dog",
             b"<html><head></head><body></body></html>", "\u65e5\u672c".encode(), b"\x00" * 100, bytes(range(40))]
    for data in words:
        for quality in (0, 1, 5, 11):
            streams.append(brotli.compress(data, quality=quality, lgwin=16))
    while len(streams) < 200:
        streams.append(small_built(rng))
    return streams


def small_built(rng):
    """A short stream with block switches, context maps, words and every kind of meta-block."""
    stream = Stream(rng, rng.choice([10, 16, 22]))
    if rng.random() < 0.3:
        stream.metadata(b"note"[:rng.randrange(5)])
    if rng.random() < 0.3:
        stream.uncompressed(b"abab"[:rng.randrange(1, 5)])
    types = [rng.choice([1, 2]) for _ in range(3)]
    trees = rng.choice([1, 2])
    insert = [0] * 704
    insert[19] = 1
    insert[147] = 1
    commands = []
    for number in range(rng.randrange(1, 4)):
        length = len(stream.out) + sum(len(c[0]) + 5 for c in commands) + 2
        if number > 0 and rng.random() < 0.5:
            distance = "implicit" if commands[0][2][0] == "dist" else ("word", 0, rng.randrange(1024))
        elif rng.random() < 0.4:
            distance = ("word", rng.choice([0, 1, 2, 9]), rng.randrange(1024))
        else:
            distance = ("dist", rng.randrange(1, min(length, 9) + 1))
        commands.append((bytes(rng.choice(b"ab") for _ in range(2)), 5, distance))
    if commands[0][2][0] != "dist":
        commands = [(c[0], c[1], ("word", 0, 7) if c[2] == "implicit" else c[2]) for c in commands]
    distance_trees = rng.choice([1, 2])
    stream.compressed(commands, types=types, literal_trees=trees, distance_trees=distance_trees,
                      literal_lengths=[[1 if s in (97, 98) else 0 for s in range(256)]] * trees,
                      insert_lengths=[insert] * types[1], distance_lengths=[[6] * 64] * distance_trees)
    return stream.end()


def test_damaged(batch):
    """S5: small streams cut, flipped and changed."""
    rng = random.Random(5)
    number = 0
    group = []
    streams = small_streams(rng)
    refusals = sum(module_decode(data) is None for data in streams)
    check(refusals == 0, "S5: %d of the undamaged streams are refused" % refusals)
    print("S5: %d streams of %d bytes on average" % (len(streams), sum(map(len, streams)) // len(streams)))
    for data in streams:
        for cut in range(len(data)):
            group.append(data[:cut])
        for bit in range(8 * len(data)):
            changed = bytearray(data)
            changed[bit >> 3] ^= 1 << (bit & 7)
            group.append(bytes(changed))
        for _ in range(60):
            changed = bytearray(data)
            for _ in range(rng.randrange(1, 5)):
                changed[rng.randrange(len(changed))] = rng.randrange(256)
            group.append(bytes(changed))
        if len(group) > 20000:
            number += compare(batch, group, "S5")
            group = []
    return number + compare(batch, group, "S5")


def test_random(batch):
    """S6: random bytes, half of them after a stream header."""
    rng = random.Random(6)
    number = 0
    for round_number in range(20):
        group = []
        for i in range(10000):
            length = rng.choice([1, 2, 4, 8, 16, 32, 64, 200])
            body = rng.getrandbits(8 * length).to_bytes(length, "little")
            if i % 2:
                w = Writer()
                write_window(w, rng.randrange(10, 25))
                w.put(1, rng.randrange(2))
                w.put(1, 0)
                w.put(2, rng.randrange(3))
                w.put(16, rng.randrange(2000))
                for byte in body:
                    w.put(8, byte)
                body = w.finish()
            group.append(body)
        number += compare(batch, group, "S6", out_size=1 << 16)
    return number


def test_long(batch):
    """S7: codes of no bits for 16 MiB, and many meta-blocks of 256 codes."""
    rng = random.Random(9)
    stream = Stream(rng, 24)
    # Commands of 5 literals and a copy of 2; the last one ends the meta-block with its literals.
    mlen = 7 * (((1 << 24) - 5) // 7) + 5
    w = stream.w
    stream.start(mlen, 0)
    w.put(1, 0)
    for _ in range(3):
        write_number(w, 1)
    w.put(6, 0)
    w.put(2, 0)
    write_number(w, 1)
    write_number(w, 1)
    write_simple(w, [ord("q")], 256)
    insert = range_code(INSERT_BASE, INSERT_EXTRA, 5)
    write_simple(w, [((insert & 7) << 3)], 704)
    write_simple(w, [0], 64)
    # Every copy is from the last distance, 4, which the first 5 literals reach.
    stream.out += b"q" * mlen
    data = stream.end()
    start = time.time()
    answers = batch.run([(data, mlen)])
    spent = time.time() - start
    check(answers[0][0] == 0 and answers[0][1] == bytes(stream.out), "S7: bitless commands give %d" % answers[0][0])
    check(module_agrees(data, bytes(stream.out)), "S7: the module disagrees")
    print("S7: 16 MiB from codes of no bits in %.2f s" % spent)

    stream = Stream(rng)
    count = 0
    flat = [8] * 256
    insert = [0] * 704
    insert[0] = 1
    insert[136] = 1
    while stream.w.bits() < 8 * (1 << 20):
        stream.compressed([(b"a", 2, None)], types=(1, 256, 1), literal_trees=256, distance_trees=256,
                          literal_lengths=[flat] * 256, insert_lengths=[insert] * 256,
                          distance_lengths=[[1, 1] + [0] * 62] * 256, runmax=0,
                          literal_map=list(range(64)), distance_map=list(range(4)))
        count += 1
    data = stream.end()
    start = time.time()
    answers = batch.run([(data, len(stream.out))])
    spent = time.time() - start
    check(answers[0][0] == 0 and answers[0][1] == bytes(stream.out), "S7: many codes give %d" % answers[0][0])
    check(module_agrees(data, bytes(stream.out)), "S7: the module disagrees on many codes")
    print("S7: %d meta-blocks of 256 literal, insert and distance codes (%d bytes) in %.2f s" % (count, len(data), spent))
    return 2


def test_memory(program):
    """S8: every allocation failing in turn."""
    rng = random.Random(10)
    stream = Stream(rng)
    for _ in range(4):
        random_compressed(rng, stream)
    data = stream.end()
    result = subprocess.run([program, "alloc", str(len(stream.out))], input=data,
                            capture_output=True, timeout=60)
    print(result.stdout.decode().strip())
    check(result.returncode == 0 and not result.stderr, "S8: %s" % result.stderr.decode()[-2000:])
    return 1


def main():
    program = sys.argv[1]
    batch = Batch(program)
    groups = [("G", lambda: test_generated(program)), ("D7", lambda: test_maps(program, batch)),
              ("D", lambda: test_complex_streams(batch)), ("W", lambda: test_words(batch)),
              ("S1-S3", lambda: test_compressed(batch)), ("S4", lambda: test_custom(batch)),
              ("S5", lambda: test_damaged(batch)), ("S6", lambda: test_random(batch)),
              ("S7", lambda: test_long(batch)), ("S8", lambda: test_memory(program))]
    for name, group in groups:
        # These compare against the module's compressor or decoder.
        if brotli is None and name in ("S1-S3", "S5", "S6"):
            print("%s: not run (python has no brotli module)" % name)
            continue
        before = len(FAILURES)
        start = time.time()
        number = group()
        print("%s: %s cases, %d failures, %.1f s" % (name, number if number is not None else "-", len(FAILURES) - before,
                                                    time.time() - start))
    if FAILURES:
        print("libbrotli-streams-host-test: FAIL (%d)" % len(FAILURES))
        return 1
    print("libbrotli-streams-host-test: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
