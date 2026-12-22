#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Makes tests/unit/i386_x86_vectors.h: the bytes and relocations that LLVM's
# assembler writes for each case of tests/unit/i386_x86_cases.txt.
#
# The header is made only when the cases change or LLVM is replaced, and the
# difference is read before it is kept: the unit test test_as_i386_x86
# compares the tool's assembler with these vectors, so a vector that moves
# is a change of what the other assembler does, to be understood first.
#
# usage: TMPDIR=<scratch directory> sh gen-i386-x86-vectors.sh <directory of clang, llvm-objcopy and llvm-readelf>
#
# A case of the list is a line "== name" and the lines of its source.  Every
# case is assembled for i386 by clang; the bytes of .text are read with
# llvm-objcopy and the relocations of .text with llvm-readelf.  The field of
# a relocation is a REL addend: the vector keeps the addend and zeroes the
# field, as the tool's own assembler leaves the object.
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)

# Refuses a call without the directory of LLVM, or without a scratch directory.
if [ $# -ne 1 ] || [ -z "${TMPDIR:-}" ]; then
	echo "usage: TMPDIR=<scratch directory> sh gen-i386-x86-vectors.sh <directory of clang, llvm-objcopy and llvm-readelf>" >&2
	exit 2
fi
llvm_dir=$1
mkdir -p "$TMPDIR/gen-i386-x86" || exit 2

exec /usr/bin/python3 - "$script_dir/unit/i386_x86_cases.txt" "$script_dir/unit/i386_x86_vectors.h" "$llvm_dir" "$TMPDIR/gen-i386-x86" <<'PYTHON'
import re
import subprocess
import sys

cases_path, header_path, llvm_dir, work_dir = sys.argv[1:5]

# The size of the field of each relocation type the cases leave.
FIELD_SIZE = {
    'R_386_8': 1, 'R_386_PC8': 1,
    'R_386_16': 2, 'R_386_PC16': 2,
    'R_386_32': 4, 'R_386_PC32': 4, 'R_386_PLT32': 4, 'R_386_GOTOFF': 4, 'R_386_GOTPC': 4, 'R_386_GOT32': 4,
    'R_386_TLS_IE': 4, 'R_386_TLS_LE': 4, 'R_386_TLS_GOTIE': 4, 'R_386_TLS_LDO_32': 4,
}

def read_cases(path):
    cases = []
    current = None
    for line in open(path):
        if line.startswith('#'):
            continue
        if line.startswith('== '):
            current = [line[3:].strip(), []]
            cases.append(current)
        elif current is not None:
            current[1].append(line.rstrip('\n'))
    return cases

def run(args, **kwargs):
    return subprocess.run(args, capture_output=True, text=True, check=True, **kwargs)

def assemble(name, lines):
    source = work_dir + '/case.s'
    obj = work_dir + '/case.o'
    binary = work_dir + '/case.bin'
    with open(source, 'w') as f:
        f.write(''.join(l + '\n' for l in lines))
    try:
        run([llvm_dir + '/clang', '--target=i386-unknown-elf', '-c', '-x', 'assembler', source, '-o', obj])
    except subprocess.CalledProcessError as e:
        sys.exit('clang failed on case %s: %s' % (name, e.stderr))
    run([llvm_dir + '/llvm-objcopy', '-O', 'binary', '-j', '.text', obj, binary])
    data = bytearray(open(binary, 'rb').read())
    section = None
    relocs = []
    for line in run([llvm_dir + '/llvm-readelf', '-r', obj]).stdout.splitlines():
        m = re.match(r"Relocation section '([^']*)'", line)
        if m:
            section = m.group(1)
            continue
        m = re.match(r'^([0-9a-f]{8})\s+[0-9a-f]+\s+(\S+)\s+[0-9a-f]+\s+(\S+)', line)
        if m and section == '.rel.text':
            offset = int(m.group(1), 16)
            kind = m.group(2)
            size = FIELD_SIZE[kind]
            addend = int.from_bytes(data[offset:offset + size], 'little', signed=True)
            data[offset:offset + size] = bytes(size)
            relocs.append((offset, kind, m.group(3), addend))
    return bytes(data), relocs

def c_string(text):
    return '"' + text.replace('\\', '\\\\').replace('"', '\\"') + '"'

version = re.sub(r' \(.*\)', '', run([llvm_dir + '/clang', '--version']).stdout.splitlines()[0])
cases = read_cases(cases_path)
results = [assemble(name, lines) for name, lines in cases]

out = []
out.append('/*\n * zedBSD\n * Copyright (C) 2026 Awe Morris\n *\n * SPDX-License-Identifier: Zlib\n */\n')
out.append('/*\n * The bytes and relocations of .text that LLVM\'s assembler writes for the cases of\n * i386_x86_cases.txt.  Made by tests/gen-i386-x86-vectors.sh with:\n * %s\n * Do not edit.\n */\n' % version)
out.append('#ifndef ZCC_TESTS_I386_X86_VECTORS_H\n#define ZCC_TESTS_I386_X86_VECTORS_H\n\n#include <stddef.h>\n')
out.append('''/* One relocation: the offset in .text, the name of its type, the symbol it names, and the addend the field of REL form held. */
struct i386_x86_reloc {
	unsigned offset;
	const char *type;
	const char *symbol;
	long addend;
};

/* One case: its name, its source lines, the bytes of .text with the fields of relocations zeroed, and its relocations. */
struct i386_x86_vector {
	const char *name;
	const char *const *lines;
	const unsigned char *bytes;
	unsigned length;
	const struct i386_x86_reloc *relocs;
	unsigned reloc_count;
};
''')
for index, (name, lines) in enumerate(cases):
    data, relocs = results[index]
    out.append('const char *const i386_x86_%d_lines[] = {' % index)
    for line in lines:
        out.append('\t%s,' % c_string(line))
    out.append('\tNULL\n};')
    out.append('const unsigned char i386_x86_%d_bytes[] = {' % index)
    for start in range(0, max(len(data), 1), 12):
        chunk = data[start:start + 12]
        out.append('\t' + ''.join('0x%02x, ' % b for b in chunk).rstrip())
    if not data:
        out.append('\t0')
    out.append('};')
    if relocs:
        out.append('const struct i386_x86_reloc i386_x86_%d_relocs[] = {' % index)
        for offset, kind, symbol, addend in relocs:
            out.append('\t{ %d, %s, %s, %dL },' % (offset, c_string(kind), c_string(symbol), addend))
        out.append('};')
out.append('')
out.append('const struct i386_x86_vector i386_x86_vectors[] = {')
for index, (name, lines) in enumerate(cases):
    data, relocs = results[index]
    reloc_name = 'i386_x86_%d_relocs' % index if relocs else 'NULL'
    out.append('\t{ %s, i386_x86_%d_lines, i386_x86_%d_bytes, %d, %s, %d },' % (c_string(name), index, index, len(data), reloc_name, len(relocs)))
out.append('\t{ NULL, NULL, NULL, 0, NULL, 0 }\n};\n')
out.append('#endif\n')
open(header_path, 'w').write('\n'.join(out))
PYTHON
