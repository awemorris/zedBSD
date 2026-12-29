#!/usr/bin/python3
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
"""Turns the table of words of the Japanese input method (ja.model) into text and back.

  ja-model.py TEXT OUT.model      builds the table from its text form
  ja-model.py --dump IN.model TEXT writes the text form of a table
  ja-model.py --check IN.model    fails unless the table's text form builds the same bytes

The text form has tab-parted lines, one record each; a line that starts with # is a comment:

  class ID KIND NAME          the classes, numbered from 0; KIND is edge, independent, prefix, suffix, dependent,
                              number, counter or symbol
  noun-end NUMBER             the classes from 4 up to but not including NUMBER are nouns; one such line, after
                              the classes; 5 to the number of classes, all of the kind independent
  lexeme ID CLASS COST WRITTEN   a word; numbers 0 to 15 are fixed and not listed; WRITTEN is "=" for the reading as
                              it is, "^" for the reading in katakana, else the writing itself
  pair READING LEXEME COST    a word that has the reading; COST is a multiple of 16
  connect default COST        the cost of every two classes that are not listed (before the other connect lines)
  connect LEFT RIGHT COST     the cost of one class after another
  bigram LEFT RIGHT COST      two words with a cost of their own; COST is a multiple of 16
  particle NUMBER             a particle word across which costs may be kept; before any across line, in increasing
                              order, at most 16, each once, an existing word
  across BEFORE PARTICLE AFTER COST
                              a word after a particle with a cost of its own after BEFORE; COST is a multiple of 16
                              (0 to 4080), PARTICLE is listed by particle, all three are existing words, BEFORE is
                              16 or more, and each triple appears once

The binary form is a header of 128 bytes and ten parts (version 1) or fourteen parts (version 2) that follow it, each
padded with zeros to a multiple of four bytes; every number is little endian.  Version 1 is written when there are no
particle or across lines; version 2 adds the particle numbers, the sorted (before, particle index) keys, their row
starts and the (after, cost) pairs, recording their counts and positions in header bytes 96 to 123 (bytes 124 to 127
are zero).  ja-model.c reads it and describes it.  The names of the classes are not kept in it, so a dump names them
c0, c1 and so on.  A control character (U+0000 to U+001F, U+007F to U+009F) in a field of the text form or in a
writing of a table is an error, as the input method takes no such writing.  An output file is written under the name
with ".new" added and then renamed over the old one.
"""
import collections
import os
import re
import struct
import sys
import zlib

MAGIC = b'ZJAMODEL'
VERSION = 1
VERSION_2 = 2
HEADER_SIZE = 128
CRC_AT = 88
NOUN_END_AT = 92
ACROSS_COUNTS_AT = 96
ACROSS_PARTS_AT = 108
PARTS = 10
ACROSS_PARTS = 4
PARTICLES_MAX = 16
STEP = 16
COST_MAX = 255 * STEP
FIXED = 16
WRITING_NONE = 0x200
WRITING_KATAKANA = 0x100
CLASS_MIN = 5
CLASS_MAX = 1024
# The first class of nouns, and the kind of an independent word.
NOUN = 4
KIND_INDEPENDENT = 1
COUNT_LIMIT = 1 << 24
FILE_MAX = 32 * 1024 * 1024
WRITING_BYTES = 159
# The names of the kinds of classes, in the order of their numbers 0 to 7.
KINDS = ('edge', 'independent', 'prefix', 'suffix', 'dependent', 'number', 'counter', 'symbol')
# The most (word, reading) pairs one reading may have; a lookup reads no further.
NODE_PAIRS_MAX = 256
KANA_BASE = 0x3040
LONG_MARK = '\u30fc'
LONG_MARK_LABEL = 0x57
# The characters no reading, writing or name may have; the input method takes no writing with one.
CONTROL = re.compile('[\x00-\x1f\x7f-\x9f]')


class TableError(Exception):
    """A text or a table that does not describe a table."""


class Table:
    """The words and costs of a table, as the text form writes them."""

    def __init__(self):
        self.classes = []            # (kind, name)
        self.noun_end = None         # the first class after the nouns
        self.lexemes = []            # (class, cost, written), from number FIXED on
        self.pairs = []              # (reading, lexeme, cost)
        self.connect_default = 0
        self.connect = {}            # (left class, right class) -> cost, where it differs from the default
        self.bigrams = []            # (left, right, cost)
        self.particles = []          # particle lexeme numbers, in increasing order
        self.across = []             # (before, particle, after, cost)


def label_of(character):
    if character == LONG_MARK:
        return LONG_MARK_LABEL
    code = ord(character)
    if not 0x3041 <= code <= 0x3096:
        raise TableError(f'a reading with the character U+{code:04X}')
    return code - KANA_BASE


def character_of(label):
    return LONG_MARK if label == LONG_MARK_LABEL else chr(KANA_BASE + label)


def parse_int(text, what):
    try:
        return int(text)
    except ValueError as error:
        raise TableError(f'{what} {text!r} is not an integer') from error


def number(text, limit, what):
    value = parse_int(text, what)
    if not 0 <= value <= limit:
        raise TableError(f'{what} {value} is out of range')
    return value


def check_controls(text, where):
    """Fails when text has a control character; where names the line or the word."""
    found = CONTROL.search(text)
    if found:
        raise TableError(f'{where}: a control character U+{ord(found.group()):04X}')


def step_cost(text, what):
    value = number(text, COST_MAX, what)
    if value % STEP:
        raise TableError(f'{what} {value} is not a multiple of {STEP}')
    return value


def read_text(path):
    table = Table()
    default = None
    # Only the newline ends a line, so that a carriage return in a field is seen.
    with open(path, encoding='utf-8', newline='\n') as source:
        for line_number, line in enumerate(source, 1):
            line = line.rstrip('\n')
            if not line or line.startswith('#'):
                continue
            field = line.split('\t')
            for value in field:
                check_controls(value, f'line {line_number}')
            kind = field[0]
            if kind == 'class' and len(field) == 4:
                if int(field[1]) != len(table.classes):
                    raise TableError('the classes are not numbered from 0 in order')
                if field[2] not in KINDS:
                    raise TableError(f'a kind {field[2]} that there is not')
                table.classes.append((KINDS.index(field[2]), field[3]))
            elif kind == 'noun-end' and len(field) == 2:
                if table.noun_end is not None:
                    raise TableError('two noun-end lines')
                table.noun_end = number(field[1], CLASS_MAX, 'noun-end')
            elif kind == 'lexeme' and len(field) == 5:
                if int(field[1]) != FIXED + len(table.lexemes):
                    raise TableError('the words are not numbered in order from 16')
                table.lexemes.append((number(field[2], CLASS_MAX, 'class'), number(field[3], 0xffff, 'cost'),
                                      field[4]))
            elif kind == 'pair' and len(field) == 4:
                table.pairs.append((field[1], int(field[2]), step_cost(field[3], 'a reading cost')))
            elif kind == 'connect' and len(field) == 3 and field[1] == 'default':
                default = number(field[2], 0xffff, 'cost')
            elif kind == 'connect' and len(field) == 4:
                table.connect[(int(field[1]), int(field[2]))] = number(field[3], 0xffff, 'cost')
            elif kind == 'bigram' and len(field) == 4:
                table.bigrams.append((int(field[1]), int(field[2]), step_cost(field[3], 'a pair of words cost')))
            elif kind == 'particle' and len(field) == 2:
                if table.across:
                    raise TableError('a particle line after across')
                lexeme = parse_int(field[1], 'particle')
                if lexeme < 0:
                    raise TableError(f'particle {lexeme} is out of range')
                if table.particles and lexeme <= table.particles[-1]:
                    raise TableError('the particles are not in increasing order')
                if len(table.particles) >= PARTICLES_MAX:
                    raise TableError(f'more than {PARTICLES_MAX} particles')
                table.particles.append(lexeme)
            elif kind == 'across' and len(field) == 5:
                table.across.append((parse_int(field[1], 'across before'),
                                     parse_int(field[2], 'across particle'),
                                     parse_int(field[3], 'across after'),
                                     step_cost(field[4], 'an across-particle cost')))
            else:
                raise TableError(f'a line the text form does not have: {kind}')
    if default is None:
        raise TableError('no connect default')
    if table.noun_end is None:
        raise TableError('no noun-end line')
    table.connect_default = default
    return table


def check_classes(table):
    """Fails unless the kinds of the classes and the range of the nouns are ones a table may have."""
    classes = len(table.classes)
    if not CLASS_MIN <= classes <= CLASS_MAX:
        raise TableError(f'{classes} classes')
    for kind, _ in table.classes:
        if kind >= len(KINDS):
            raise TableError(f'a kind {kind} that there is not')
    if not NOUN + 1 <= table.noun_end <= classes:
        raise TableError(f'noun-end {table.noun_end} of {classes} classes')
    if any(kind != KIND_INDEPENDENT for kind, _ in table.classes[NOUN:table.noun_end]):
        raise TableError('a class of nouns that is not independent')


def build_trie(readings):
    """(labels, children, node of each reading): the trie of the readings, numbered breadth first."""
    root = {}
    for reading in readings:
        node = root
        for character in reading:
            node = node.setdefault(label_of(character), {})
    order = [(0, root)]
    labels = []
    children = []
    ids = {}
    position = 0
    next_number = 1
    while position < len(order):
        label, node = order[position]
        labels.append(label)
        children.append(next_number)
        for child_label in sorted(node):
            order.append((child_label, node[child_label]))
            next_number += 1
        ids[id(node)] = position
        position += 1
    children.append(next_number)
    found = {}
    for reading in readings:
        node = root
        for character in reading:
            node = node[label_of(character)]
        found[reading] = ids[id(node)]
    return labels, children, found


def pad(data):
    return data + b'\0' * (-len(data) % 4)


def pack_words(values):
    return struct.pack(f'<{len(values)}I', *values)


def build(table):
    """The bytes of a table."""
    check_classes(table)
    classes = len(table.classes)
    lexeme_count = FIXED + len(table.lexemes)

    # The words: the fixed ones have no writing; the others' writings are kept once each.
    strings = bytearray()
    places = {}
    records = []
    for lexeme in range(FIXED):
        records.append((WRITING_NONE, lexeme if lexeme < 4 else 1, 0))
    for word_class, cost, written in table.lexemes:
        if word_class >= classes:
            raise TableError(f'a word of the class {word_class} that there is not')
        if written == '=':
            writing = 0
        elif written == '^':
            writing = WRITING_KATAKANA
        else:
            encoded = written.encode('utf-8')
            if not 0 < len(encoded) <= WRITING_BYTES:
                raise TableError(f'a writing of {len(encoded)} bytes')
            if encoded not in places:
                places[encoded] = len(strings)
                strings += encoded
            writing = places[encoded] << 8 | len(encoded)
        records.append((writing, word_class, cost))

    # The pairs, in the order of their nodes, then the cost, then the word.
    labels, children, nodes = build_trie(sorted({reading for reading, _, _ in table.pairs}))
    by_node = collections.defaultdict(list)
    for reading, lexeme, cost in table.pairs:
        if not 0 <= lexeme < lexeme_count:
            raise TableError(f'a reading of the word {lexeme} that there is not')
        by_node[nodes[reading]].append((cost, lexeme))
    node_count = len(labels)
    node_pair = []
    pairs = []
    for node in range(node_count):
        node_pair.append(len(pairs))
        listed = sorted(by_node.get(node, []))
        if len(listed) > NODE_PAIRS_MAX:
            raise TableError(f'{len(listed)} words on one reading, more than {NODE_PAIRS_MAX}')
        pairs.extend(lexeme << 8 | cost // STEP for cost, lexeme in listed)
    node_pair.append(len(pairs))

    connect = [table.connect_default] * (classes * classes)
    for (left, right), cost in table.connect.items():
        if not (0 <= left < classes and 0 <= right < classes):
            raise TableError('a cost between classes that there are not')
        connect[left * classes + right] = cost

    followers = collections.defaultdict(list)
    seen = set()
    for left, right, cost in table.bigrams:
        if not (0 <= left < lexeme_count and 0 <= right < lexeme_count) or (left, right) in seen:
            raise TableError('a pair of words that is not there, or is listed twice')
        seen.add((left, right))
        followers[left].append(right << 8 | cost // STEP)
    rows = []
    bigrams = []
    for lexeme in range(lexeme_count):
        rows.append(len(bigrams))
        bigrams.extend(sorted(followers.get(lexeme, [])))
    rows.append(len(bigrams))

    if len(table.particles) > PARTICLES_MAX:
        raise TableError(f'more than {PARTICLES_MAX} particles')
    particle_index = {}
    previous_particle = -1
    for lexeme in table.particles:
        if not previous_particle < lexeme < lexeme_count:
            raise TableError('the particles are out of order or out of range')
        previous_particle = lexeme
        particle_index[lexeme] = len(particle_index)

    across_by_key = collections.defaultdict(list)
    seen_across = set()
    for before, particle, after, cost in table.across:
        if not FIXED <= before < lexeme_count:
            raise TableError(f'an across-particle before word {before} is out of range')
        if particle not in particle_index:
            raise TableError(f'an across-particle word {particle} is not listed as a particle')
        if not 0 <= after < lexeme_count:
            raise TableError(f'an across-particle after word {after} is out of range')
        if not 0 <= cost <= COST_MAX or cost % STEP:
            raise TableError(f'an across-particle cost {cost} is out of range')
        triple = (before, particle, after)
        if triple in seen_across:
            raise TableError('an across-particle triple is listed twice')
        seen_across.add(triple)
        key = before << 4 | particle_index[particle]
        across_by_key[key].append(after << 8 | cost // STEP)

    version = VERSION_2 if (table.particles or table.across) else VERSION
    across_keys = []
    across_rows = []
    across_entries = []
    if version == VERSION_2:
        across_keys = sorted(across_by_key)
        for key in across_keys:
            across_rows.append(len(across_entries))
            across_entries.extend(sorted(across_by_key[key]))
        across_rows.append(len(across_entries))
        if len(across_keys) >= COUNT_LIMIT or len(across_entries) >= COUNT_LIMIT:
            raise TableError('the across-particle table is over the limit of the format')

    counts = (node_count, len(pairs), lexeme_count, classes, len(bigrams), len(strings))
    for value in counts[:3] + counts[4:5]:
        if value >= COUNT_LIMIT:
            raise TableError(f'{value} is over the limit of the format')
    if len(strings) > COUNT_LIMIT:
        raise TableError('the writings are over the limit of the format')

    parts = [
        bytes(labels),
        pack_words(children),
        pack_words(node_pair),
        pack_words(pairs),
        b''.join(struct.pack('<IHH', *record) for record in records),
        bytes(strings),
        bytes(kind for kind, _ in table.classes),
        struct.pack(f'<{len(connect)}H', *connect),
        pack_words(rows),
        pack_words(bigrams),
    ]
    if version == VERSION_2:
        parts.extend([
            pack_words(table.particles),
            pack_words(across_keys),
            pack_words(across_rows),
            pack_words(across_entries),
        ])
    offsets = []
    body = bytearray()
    for part in parts:
        offsets.append(HEADER_SIZE + len(body))
        body += pad(part)
    size = HEADER_SIZE + len(body)
    if size > FILE_MAX:
        raise TableError(f'{size} bytes, over the limit of the format')
    header = bytearray(HEADER_SIZE)
    header[:len(MAGIC)] = MAGIC
    struct.pack_into('<4I', header, 8, version, size, HEADER_SIZE, 0)
    struct.pack_into('<6I', header, 24, *counts)
    struct.pack_into(f'<{PARTS}I', header, 48, *offsets[:PARTS])
    struct.pack_into('<I', header, CRC_AT, zlib.crc32(bytes(body)))
    struct.pack_into('<I', header, NOUN_END_AT, table.noun_end)
    if version == VERSION_2:
        struct.pack_into('<3I', header, ACROSS_COUNTS_AT, len(table.particles), len(across_keys), len(across_entries))
        struct.pack_into(f'<{ACROSS_PARTS}I', header, ACROSS_PARTS_AT, *offsets[PARTS:])
    return bytes(header) + bytes(body)


def read_binary(data):
    """The table that the bytes of a file describe."""
    if len(data) < HEADER_SIZE or len(data) > FILE_MAX or data[:len(MAGIC)] != MAGIC:
        raise TableError('not a table')
    version, size, header_size, _ = struct.unpack_from('<4I', data, 8)
    if version not in (VERSION, VERSION_2) or header_size != HEADER_SIZE or size != len(data):
        raise TableError('another version, or a file cut short')
    nodes, pairs, lexemes, classes, bigrams, strings = struct.unpack_from('<6I', data, 24)
    offsets = struct.unpack_from(f'<{PARTS}I', data, 48)
    sizes = (nodes, (nodes + 1) * 4, (nodes + 1) * 4, pairs * 4, lexemes * 8, strings, classes, classes * classes * 2,
             (lexemes + 1) * 4, bigrams * 4)
    if (nodes >= COUNT_LIMIT or pairs >= COUNT_LIMIT or lexemes >= COUNT_LIMIT or bigrams >= COUNT_LIMIT
            or strings > COUNT_LIMIT or lexemes < FIXED or not CLASS_MIN <= classes <= CLASS_MAX):
        raise TableError('counts that no table has')
    position = HEADER_SIZE
    for offset, part in zip(offsets, sizes):
        if offset != position:
            raise TableError('parts that are not where they belong')
        position = (position + part + 3) & ~3
    particle_count = key_count = across_count = 0
    across_offsets = ()
    if version == VERSION_2:
        particle_count, key_count, across_count = struct.unpack_from('<3I', data, ACROSS_COUNTS_AT)
        across_offsets = struct.unpack_from(f'<{ACROSS_PARTS}I', data, ACROSS_PARTS_AT)
        if particle_count > PARTICLES_MAX or key_count >= COUNT_LIMIT or across_count >= COUNT_LIMIT:
            raise TableError('counts that no table has')
        across_sizes = (particle_count * 4, key_count * 4, (key_count + 1) * 4, across_count * 4)
        for offset, part in zip(across_offsets, across_sizes):
            if offset != position:
                raise TableError('parts that are not where they belong')
            position = (position + part + 3) & ~3
    if position != len(data):
        raise TableError('parts that do not end with the file')

    def words(part, count):
        return struct.unpack_from(f'<{count}I', data, offsets[part])

    labels = data[offsets[0]:offsets[0] + nodes]
    children = words(1, nodes + 1)
    node_pair = words(2, nodes + 1)
    pair_words = words(3, pairs)
    table = Table()
    table.classes = [(data[offsets[6] + i], f'c{i}') for i in range(classes)]
    table.noun_end = struct.unpack_from('<I', data, NOUN_END_AT)[0]
    check_classes(table)
    for lexeme in range(FIXED, lexemes):
        writing, word_class, cost = struct.unpack_from('<IHH', data, offsets[4] + lexeme * 8)
        length = writing & 0xff
        if length:
            start = offsets[5] + (writing >> 8)
            written = data[start:start + length].decode('utf-8')
            check_controls(written, f'the word {lexeme}')
        elif writing == 0:
            written = '='
        elif writing == WRITING_KATAKANA:
            written = '^'
        else:
            raise TableError(f'the word {lexeme} has no writing')
        table.lexemes.append((word_class, cost, written))

    readings = {0: ''}
    for node in range(nodes):
        for child in range(children[node], children[node + 1]):
            if not node < child < nodes:
                raise TableError('a trie that runs backwards')
            readings[child] = readings[node] + character_of(labels[child])
        for entry in pair_words[node_pair[node]:node_pair[node + 1]]:
            table.pairs.append((readings[node], entry >> 8, (entry & 0xff) * STEP))

    costs = struct.unpack_from(f'<{classes * classes}H', data, offsets[7])
    seen = collections.Counter(costs)
    table.connect_default = max(seen, key=lambda cost: (seen[cost], -cost))
    for index, cost in enumerate(costs):
        if cost != table.connect_default:
            table.connect[divmod(index, classes)] = cost

    rows = words(8, lexemes + 1)
    followers = words(9, bigrams)
    for left in range(lexemes):
        for entry in followers[rows[left]:rows[left + 1]]:
            table.bigrams.append((left, entry >> 8, (entry & 0xff) * STEP))

    if version == VERSION_2:
        particles = struct.unpack_from(f'<{particle_count}I', data, across_offsets[0])
        previous = -1
        for lexeme in particles:
            if not previous < lexeme < lexemes:
                raise TableError('the particles are out of order or out of range')
            previous = lexeme
        table.particles = list(particles)
        keys = struct.unpack_from(f'<{key_count}I', data, across_offsets[1])
        across_rows = struct.unpack_from(f'<{key_count + 1}I', data, across_offsets[2])
        across_entries = struct.unpack_from(f'<{across_count}I', data, across_offsets[3])
        if across_rows[0] != 0 or across_rows[key_count] != across_count:
            raise TableError('across row bounds do not match the table')
        previous_key = -1
        for index, key in enumerate(keys):
            if key <= previous_key:
                raise TableError('across keys are not in order')
            previous_key = key
            before = key >> 4
            particle_idx = key & 0xf
            if not FIXED <= before < lexemes or particle_idx >= particle_count:
                raise TableError('an across key is out of range')
            first = across_rows[index]
            end = across_rows[index + 1]
            if first > end or end > across_count:
                raise TableError('an across row is out of range')
            previous_after = -1
            for entry in across_entries[first:end]:
                after = entry >> 8
                if not previous_after < after < lexemes:
                    raise TableError('an across entry is out of order or out of range')
                previous_after = after
                table.across.append((before, particles[particle_idx], after, (entry & 0xff) * STEP))
    return table


def replace_file(path, write, **how):
    """Writes a file under another name in the same directory and then renames it over path."""
    other = path + '.new'
    with open(other, **how) as out:
        write(out)
    os.replace(other, path)


def write_text(path, table):
    replace_file(path, lambda out: write_lines(out, table), mode='w', encoding='utf-8', newline='\n')


def write_lines(out, table):
    for i, (kind, name) in enumerate(table.classes):
        out.write(f'class\t{i}\t{KINDS[kind]}\t{name}\n')
    out.write(f'noun-end\t{table.noun_end}\n')
    for i, (word_class, cost, written) in enumerate(table.lexemes):
        out.write(f'lexeme\t{FIXED + i}\t{word_class}\t{cost}\t{written}\n')
    for reading, lexeme, cost in table.pairs:
        out.write(f'pair\t{reading}\t{lexeme}\t{cost}\n')
    out.write(f'connect\tdefault\t{table.connect_default}\n')
    for (left, right), cost in sorted(table.connect.items()):
        out.write(f'connect\t{left}\t{right}\t{cost}\n')
    for left, right, cost in table.bigrams:
        out.write(f'bigram\t{left}\t{right}\t{cost}\n')
    for lexeme in table.particles:
        out.write(f'particle\t{lexeme}\n')
    for before, particle, after, cost in table.across:
        out.write(f'across\t{before}\t{particle}\t{after}\t{cost}\n')


def read_file(path):
    with open(path, 'rb') as source:
        return source.read(FILE_MAX + 1)


def main(argv):
    try:
        if len(argv) == 3 and not argv[1].startswith('--'):
            data = build(read_text(argv[1]))
            replace_file(argv[2], lambda out: out.write(data), mode='wb')
            print(f'{len(data)} bytes')
            return 0
        if len(argv) == 4 and argv[1] == '--dump':
            write_text(argv[3], read_binary(read_file(argv[2])))
            return 0
        if len(argv) == 3 and argv[1] == '--check':
            data = read_file(argv[2])
            if build(read_binary(data)) != data:
                print(f'{argv[2]}: the text form builds other bytes', file=sys.stderr)
                return 1
            return 0
    except (TableError, OSError, ValueError, KeyError, struct.error) as error:
        print(f'ja-model: {error}', file=sys.stderr)
        return 1
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv))
