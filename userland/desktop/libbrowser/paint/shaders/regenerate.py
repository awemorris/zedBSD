#!/usr/bin/env python3
"""Compiles browser's shaders and writes userland/desktop/libbrowser/paint/shaders.h.

The build uses the checked-in header, so no shader compiler is needed to
build browser; run this (with glslc, spirv-opt and spirv-val on PATH) after
changing a shader.  The same way as files/shaders/regenerate.py.  Every
*.vert and *.frag beside this script goes into the header, as
paint_<name, - as _>_<vert|frag>.

A shader with more than INTERFACE_WORDS words in, or out, is refused and the
header is not written: the Raspberry Pi's GPU passes no more, and its
compiler turns the whole pipeline away.  A new value for an item therefore
means a shader of its own, not a wider one.

    regenerate.py                  writes shaders.h
    regenerate.py --check          counts the words of shaders.h, and that it holds the shaders here
    regenerate.py --check=HEADER   counts the words of another header of this form
    regenerate.py --extract=DIR HEADER...
                                   writes each module of the headers as DIR/<name>.spv, and
                                   DIR/pairs, the vertex shader of each fragment shader
Neither --check nor --extract needs a shader compiler.
Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
"""
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
HEADER = HERE.parent / "shaders.h"

# The most words a shader takes in, or gives out, at the locations it declares.
INTERFACE_WORDS = 32

# The SPIR-V numbers the interface is read from.
OP_TYPE_INT = 21
OP_TYPE_FLOAT = 22
OP_TYPE_VECTOR = 23
OP_TYPE_MATRIX = 24
OP_TYPE_ARRAY = 28
OP_TYPE_POINTER = 32
OP_CONSTANT = 43
OP_VARIABLE = 59
OP_DECORATE = 71
OP_MEMBER_DECORATE = 72
DECORATION_NO_PERSPECTIVE = 13
DECORATION_FLAT = 14
DECORATION_LOCATION = 30
STORAGE_INPUT = 1
STORAGE_OUTPUT = 3


def shader_sources():
    """Returns the shader sources beside this script and their names in the header."""
    sources = sorted(list(HERE.glob("*.vert")) + list(HERE.glob("*.frag")))
    return [(source, "paint_%s_%s" % (source.stem.replace("-", "_"), source.suffix[1:])) for source in sources]


def interface_variables(words):
    """Returns the module's inputs and outputs at a location, as {location: (words, flat, noperspective)} each."""
    sizes = {}
    pointers = {}
    constants = {}
    locations = {}
    flat = set()
    noperspective = set()
    variables = []
    at = 5
    while at < len(words):
        count, code = words[at] >> 16, words[at] & 0xffff
        operands = words[at + 1:at + count]
        if count == 0:
            raise ValueError("a SPIR-V instruction of no words")
        if code in (OP_TYPE_INT, OP_TYPE_FLOAT):
            sizes[operands[0]] = 1
        elif code in (OP_TYPE_VECTOR, OP_TYPE_MATRIX):
            sizes[operands[0]] = sizes[operands[1]] * operands[2]
        elif code == OP_CONSTANT:
            constants[operands[1]] = operands[2]
        elif code == OP_TYPE_ARRAY:
            sizes[operands[0]] = sizes.get(operands[1], 0) * constants.get(operands[2], 0)
        elif code == OP_TYPE_POINTER:
            pointers[operands[0]] = operands[2]
        elif code == OP_DECORATE:
            if operands[1] == DECORATION_LOCATION:
                locations[operands[0]] = operands[2]
            elif operands[1] == DECORATION_FLAT:
                flat.add(operands[0])
            elif operands[1] == DECORATION_NO_PERSPECTIVE:
                noperspective.add(operands[0])
        elif code == OP_MEMBER_DECORATE and operands[2] == DECORATION_LOCATION:
            raise ValueError("an interface block, whose words are not counted")
        elif code == OP_VARIABLE:
            variables.append((operands[1], operands[0], operands[2]))
        at += count

    interfaces = {STORAGE_INPUT: {}, STORAGE_OUTPUT: {}}
    for name, pointer, storage in variables:
        if name not in locations or storage not in interfaces:
            continue
        size = sizes.get(pointers[pointer], 0)
        if size == 0:
            raise ValueError("a type at location %d whose words are not counted" % locations[name])
        interfaces[storage][locations[name]] = (size, name in flat, name in noperspective)
    return interfaces[STORAGE_INPUT], interfaces[STORAGE_OUTPUT]


def interface_words(words):
    """Returns how many words a module takes in and gives out at its locations."""
    inputs, outputs = interface_variables(words)
    return sum(entry[0] for entry in inputs.values()), sum(entry[0] for entry in outputs.values())


def check_words(modules):
    """Says which modules pass the interface limit; returns whether all are within it."""
    within = True
    for name, words in modules:
        inputs, outputs = interface_words(words)
        over = inputs > INTERFACE_WORDS or outputs > INTERFACE_WORDS
        if over:
            within = False
        print("%-28s in %2d out %2d%s" % (name, inputs, outputs, "  OVER %d" % INTERFACE_WORDS if over else ""))
    return within


def read_header(header):
    """Returns (name, words) of every module of a generated header."""
    text = pathlib.Path(header).read_text()
    modules = []
    for name, body in re.findall(r"uint32_t\s+(\w+)\[\]\s*=\s*\{(.*?)\};", text, re.S):
        modules.append((name, [int(word, 16) for word in re.findall(r"0x[0-9a-fA-F]+", body)]))
    if not modules:
        raise ValueError("%s holds no module" % header)
    return modules


def check(header):
    """Counts the words of a header's modules, and of shaders.h that it holds the shaders here."""
    modules = read_header(header)
    within = check_words(modules)
    if pathlib.Path(header).resolve() == HEADER:
        here = sorted(name for source, name in shader_sources())
        held = sorted(name for name, words in modules)
        if here != held:
            print("the shaders here and in %s differ: %s" % (HEADER.name, sorted(set(here) ^ set(held))))
            return False
    return within


def extract(directory, headers):
    """Writes the headers' modules as .spv files, and the pairs of fragment and vertex shaders of a header that fit."""
    output = pathlib.Path(directory)
    output.mkdir(parents=True, exist_ok=True)
    pairs = []
    for header in headers:
        modules = read_header(header)
        for name, words in modules:
            (output / (name + ".spv")).write_bytes(struct.pack("<%dI" % len(words), *words))
        vertex = [(name, interface_variables(words)[1]) for name, words in modules if name.endswith("_vert")]
        for name, words in modules:
            if not name.endswith("_frag"):
                continue
            inputs = interface_variables(words)[0]
            fitting = [other for other, outputs in vertex if all(outputs.get(at) == entry for at, entry in inputs.items())]
            if not fitting:
                print("no vertex shader gives %s what it reads" % name)
                return False
            pairs.extend("%s %s" % (name, other) for other in fitting)
    (output / "pairs").write_text("\n".join(pairs) + "\n")
    return True


def compile_shader(source):
    """Returns the validated SPIR-V words of one shader."""
    with tempfile.TemporaryDirectory() as directory:
        output = pathlib.Path(directory) / "shader.spv"
        subprocess.run(["glslc", "--target-env=vulkan1.0", "-O", str(source),
                        "-o", str(output)], check=True, timeout=30)
        # The optimizer leaves gaps in the ids (the bound is then far above the ids in use); a compiler that
        # limits the bound (the PowerVR one takes 4096) needs the ids packed.
        compact = pathlib.Path(directory) / "compact.spv"
        subprocess.run(["spirv-opt", "--target-env=vulkan1.0", "--compact-ids", str(output),
                        "-o", str(compact)], check=True, timeout=30)
        subprocess.run(["spirv-val", "--target-env", "vulkan1.0",
                        str(compact)], check=True, timeout=30)
        data = compact.read_bytes()
    return struct.unpack("<%dI" % (len(data) // 4), data)


def generate():
    """Compiles every shader here and writes shaders.h, unless one passes the interface limit."""
    modules = [(name, compile_shader(source)) for source, name in shader_sources()]
    if not check_words(modules):
        print("shaders.h is not written")
        return False
    lines = ["/*", " * zedBSD", " * Copyright (C) 2026 Awe Morris", " *",
             " * SPDX-License-Identifier: Zlib", " */", "",
             "/* Generated by paint/shaders/regenerate.py from the shaders in paint/shaders/; do not edit. */",
             "", "#ifndef KEILAND_BROWSER_PAINT_SHADERS_H", "#define KEILAND_BROWSER_PAINT_SHADERS_H", "",
             "#include <stdint.h>", ""]
    for name, words in modules:
        lines.append("static const uint32_t %s[] = {" % name)
        for index in range(0, len(words), 6):
            chunk = ", ".join("0x%08xU" % word for word in words[index:index + 6])
            lines.append("\t%s," % chunk)
        lines.append("};")
        lines.append("")
    lines.append("#endif")
    HEADER.write_text("\n".join(lines) + "\n")
    return True


def main(arguments):
    """Writes the header, or checks or extracts headers, as the arguments ask."""
    if not arguments:
        succeeded = generate()
    elif arguments[0] == "--check" and len(arguments) == 1:
        succeeded = check(HEADER)
    elif arguments[0].startswith("--check=") and len(arguments) == 1:
        succeeded = check(arguments[0][len("--check="):])
    elif arguments[0].startswith("--extract=") and len(arguments) > 1:
        succeeded = extract(arguments[0][len("--extract="):], arguments[1:])
    else:
        print("usage: regenerate.py [--check[=HEADER] | --extract=DIR HEADER...]")
        return 2
    return 0 if succeeded else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
