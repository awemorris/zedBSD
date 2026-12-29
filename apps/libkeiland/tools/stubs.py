#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Writes a platform layer's unsupported.c: the stubs of libkeiland on a system without a Keiland compositor.

A layer's build (the Windows build's apps/browser/win32/Makefile, the Linux build's
apps/browser/linux/Makefile) is libkeiland's common files and the layer's own files.  Every public
function (exports.py --list) that none of them defines, and every function of libkeiland's own that
they call but none defines (the files left to the Wayland backend), gets a stub here: a function
returning int returns ENOTSUP, a pointer NULL, another value 0, and a void function does nothing;
a function whose value its header's contract fixes (CONTRACT_BODIES below) returns that value.
The prototypes are read from the public headers and libkeiland's private headers (comments taken out
by the host's preprocessor).

On the Windows layer the Vulkan header, and any stub whose prototype names a Vulkan type, stand under
#ifndef KEILAND_WIN32_NO_VULKAN, the macro a build without Vulkan's headers defines (it also leaves
present.c's Vulkan surface out); the browser's build defines nothing and compiles them as before.

    python3 -I apps/libkeiland/tools/stubs.py --layer=win32           # writes win32/unsupported.c
    python3 -I apps/libkeiland/tools/stubs.py --layer=win32 --check   # fails when it differs
    python3 -I apps/libkeiland/tools/stubs.py --layer=linux --check

The win32 layer needs LLVM_MINGW=<root of llvm-mingw> in the environment; the linux layer
does not read it.  The objects are built under
build/tmp/<layer>-keiland-stubs.  Last line: keiland-stubs: PASS or FAIL.
"""

import glob
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".."))


def build_directory(layer):
    """Where a layer's objects are built."""
    return "build/tmp/%s-keiland-stubs" % layer


# What differs between the layers.  "make" is the make command and its arguments (the build directory
# comes from "build_variable"), "objects" the variable of "flags" that lists libkeiland's objects but
# the stubs, "nm" the tool that lists their symbols, "system" the word the stubs' text uses, and
# "vulkan_guard" the macro that stands around what needs Vulkan's headers (None: no guard).
LAYERS = {
    "win32": {
        "make": ["-f", "apps/browser/win32/Makefile", "WIN32_ARCH=x86_64",
                 "MIKUSCAPE_WIN32_SOURCES=build/tmp/mikuscape-win32-sources"],
        "build_variable": "MIKUSCAPE_WIN32_BUILD",
        "objects": "LIBKEILAND_WIN32_OBJECTS",
        "nm": None,
        "output": "apps/libkeiland/win32/unsupported.c",
        "system": "Windows",
        "made_by": "\n * apps/libkeiland/tools/stubs.py;",
        "vulkan_guard": "KEILAND_WIN32_NO_VULKAN",
    },
    "linux": {
        "make": ["-f", "apps/browser/linux/Makefile"],
        "build_variable": "MIKUSCAPE_LINUX_BUILD",
        "objects": "LIBKEILAND_LINUX_OBJECTS",
        "nm": "nm",
        "output": "apps/libkeiland/linux/unsupported.c",
        "system": "Linux",
        "made_by": "\n * apps/libkeiland/tools/stubs.py;",
        "vulkan_guard": None,
    },
}

# The tree's own names (a call of another library's, libtruetype's, is that library's; so is a call of
# a Wayland protocol's object, kl_gpu_buffer_v1_destroy and the like, which libwayland defines).
OWN = re.compile(r"^(kl_(?!\w*_v[0-9]+(_|$))|keiui_|ka_)")

# The headers the prototypes are read from, the public ones first.
PUBLIC = sorted(glob.glob(os.path.join(ROOT, "include/libc/keiland/*.h")))
PRIVATE = sorted(set(glob.glob(os.path.join(ROOT, "userland/desktop/libkeiland/**/*.h"), recursive=True)))
NOT_INCLUDED = {"ui/window.h", "ui/app.h"}

HEAD = """/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The functions of libkeiland that its %(system)s backend does not have yet:
 * a function returning int returns ENOTSUP, a pointer NULL, another value
 * 0, and a void function does nothing; a function whose value its header's
 * contract fixes returns that value.  Generated from the headers by%(made_by)s do not edit.
 */

"""

# The functions whose header's contract fixes the value (a caller reads it without a check): the
# comment and the statements of the body, which are what libkeiland's own translate.c gives for a
# program with no catalogs.  The language is "en" before any is read, and a text is its English.
CONTRACT_BODIES = {
    "kl_tr_language": ("The language before any catalog is read.", ['\treturn "en";']),
    "kl_tr": ("The English text itself.",
              ['\tif (english == NULL)', '\t\treturn "";', '\treturn english;']),
    "kl_trc": ("The English text itself.",
               ['\tif (english == NULL)', '\t\treturn "";', '\treturn english;']),
    "kl_security_key_finished": ("No operation ever starts here, so none has ended.", ['\treturn 0;']),
    "kl_online_accounts_take": ("Nothing ever starts here, so there is no answer either.", ['\treturn 0;']),
    "kl_system_account_key_enrolled": ("No key is ever enrolled here, so there is none to tell of.", ['\treturn 0;']),
    "kl_system_account_replugged": ("No request ever waits for a key here, so none was put back.", ['\treturn 0;']),
}

# A Vulkan type in a prototype (VkInstance, PFN_vkVoidFunction, ...).
VULKAN_TYPE = re.compile(r"\b(Vk[A-Z]\w*|PFN_vk\w*)\b")


def make(layer, *arguments):
    """Runs the layer's Makefile with the build directory of this script."""
    table = LAYERS[layer]
    command = ["make", "-s", "--no-print-directory"] + table["make"] + [
        "%s=%s" % (table["build_variable"], build_directory(layer))] + list(arguments)
    return subprocess.run(command, cwd=ROOT, capture_output=True, text=True)


def names(layer, arguments):
    """The symbols the layer's nm prints for some objects, one a line."""
    run = subprocess.run([LAYERS[layer]["nm"]] + arguments, cwd=ROOT, capture_output=True, text=True)
    found = set()
    for line in run.stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in "TDBRCV":
            found.add(parts[2])
        elif len(parts) == 2 and parts[0] == "U":
            found.add(parts[1])
    return found


def stripped(path):
    """A header's text without its comments."""
    run = subprocess.run(["cc", "-fpreprocessed", "-dD", "-E", "-P", "-x", "c", path], capture_output=True, text=True)
    return run.stdout


def prototypes():
    """Each function's prototype (return type, parameters) and the header it is in, the first found."""
    found = {}
    call = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*\(")
    result_shape = re.compile(r"^(?:[A-Za-z_][A-Za-z0-9_]*[\s\*]+)+$")
    for path in PUBLIC + PRIVATE:
        text = stripped(path)
        text = re.sub(r"^\s*#.*$", "", text, flags=re.M)
        for match in call.finditer(text):
            name = match.group(1)
            if name in found:
                continue

            # The parameters, to the matching parenthesis, and a semicolon after them.
            depth = 1
            index = match.end()
            while index < len(text) and depth != 0:
                if text[index] == "(":
                    depth += 1
                elif text[index] == ")":
                    depth -= 1
                index += 1
            if depth != 0:
                continue
            rest = text[index:].lstrip()
            if not rest.startswith(";"):
                continue
            parameters = text[match.end():index - 1]

            # The return type, back to the statement before.
            start = match.start()
            back = start
            while back > 0 and text[back - 1] not in ";{}":
                back -= 1
            result = " ".join(text[back:start].split())
            if not result or not result_shape.match(result + " "):
                continue
            words = result.split()
            if words[0] in ("typedef", "return", "extern", "static") or "(" in result:
                continue
            found[name] = (result, " ".join(parameters.split()), path)
    return found


def split_parameters(text):
    """A parameter list split at its top-level commas."""
    parts = []
    depth = 0
    current = ""
    for character in text:
        if character == "(":
            depth += 1
        elif character == ")":
            depth -= 1
        if character == "," and depth == 0:
            parts.append(current.strip())
            current = ""
            continue
        current += character
    if current.strip():
        parts.append(current.strip())
    return parts


TYPE_WORDS = {"void", "char", "short", "int", "long", "unsigned", "signed", "float", "double", "const", "struct",
              "enum", "union", "volatile", "size_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t", "int8_t",
              "int16_t", "int32_t", "int64_t", "kl_color", "VkInstance", "VkSurfaceKHR"}


def parameter_name(parameter):
    """A parameter's name, or None when it has none."""
    pointer = re.search(r"\(\s*\*\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)", parameter)
    if pointer:
        return pointer.group(1)
    bare = re.sub(r"\[[^\]]*\]\s*$", "", parameter).strip()
    word = re.search(r"([A-Za-z_][A-Za-z0-9_]*)\s*$", bare)
    if not word:
        return None
    words = bare.replace("*", " ").split()
    if len(words) < 2 or word.group(1) in TYPE_WORDS or bare.endswith("*"):
        return None
    if words[-2] in ("struct", "enum", "union"):
        return None
    return word.group(1)


def stub(name, result, parameters, system):
    """The stub's definition."""
    parts = split_parameters(parameters)
    named = []
    lines = []
    if parts == ["void"] or not parts:
        parts = ["void"]
    else:
        for index, part in enumerate(parts):
            if part == "...":
                continue
            given = parameter_name(part)
            if given is None:
                given = "unused_%d" % index
                part = part + " " + given
                parts[index] = part
            named.append(given)
    body = []
    for given in named:
        if name in CONTRACT_BODIES and given == "english":
            continue
        body.append("\t(void)%s;" % given)
    if body:
        body.append("")
    if name in CONTRACT_BODIES:
        body.append("\t/* %s */" % CONTRACT_BODIES[name][0])
        body.extend(CONTRACT_BODIES[name][1])
    elif result == "void":
        body.append("\t/* Nothing is done on %s. */" % system)
    elif "*" in result:
        body.append("\t/* Not on %s. */" % system)
        body.append("\treturn NULL;")
    elif result == "int":
        body.append("\t/* Not on %s. */" % system)
        body.append("\treturn ENOTSUP;")
    elif result.startswith("struct ") or result.startswith("union "):
        body.insert(0, "\t%s value;" % result)
        body.insert(1, "")
        body.append("\t/* Not on %s: a value of zeros. */" % system)
        body.append("\tmemset(&value, 0, sizeof(value));")
        body.append("\treturn value;")
    else:
        body.append("\t/* Not on %s. */" % system)
        body.append("\treturn 0;")
    if parts == ["void"]:
        signature = "%s(void)" % name
    else:
        signature = "%s(\n\t%s)" % (name, ",\n\t".join(parts))
    lines.append("/* Not on %s. */" % system)
    lines.append(result)
    lines.append(signature)
    lines.append("{")
    lines.extend(body)
    lines.append("}")
    return "\n".join(lines) + "\n"


def configure(layer):
    """Adds what a layer needs from the environment to its table; False when it is not there."""
    table = LAYERS[layer]
    if layer != "win32":
        return True
    llvm_mingw = os.environ.get("LLVM_MINGW", "")
    if not llvm_mingw:
        print("keiland-stubs: LLVM_MINGW is not set: pass LLVM_MINGW=<the root of llvm-mingw>")
        return False
    table["make"] = table["make"] + ["LLVM_MINGW=" + llvm_mingw]
    table["nm"] = os.path.join(llvm_mingw, "bin", "llvm-nm")
    return True


def usage():
    """Prints the command line's form and fails."""
    print("usage: stubs.py --layer=%s [--check]" % "|".join(sorted(LAYERS)))
    print("keiland-stubs: FAIL")
    return 2


def main():
    layer = None
    check = False
    for argument in sys.argv[1:]:
        if argument.startswith("--layer="):
            layer = argument.split("=", 1)[1]
        elif argument == "--check":
            check = True
        else:
            return usage()
    if layer not in LAYERS:
        return usage()
    if not configure(layer):
        print("keiland-stubs: FAIL")
        return 1
    table = LAYERS[layer]
    output = os.path.join(ROOT, table["output"])
    guard = table["vulkan_guard"]

    # The objects, built, and their names.
    built = make(layer, "keiland-objects", "-j4")
    if built.returncode != 0:
        sys.stdout.write(built.stdout + built.stderr)
        print("keiland-stubs: FAIL (the objects did not build)")
        return 1
    flags = make(layer, "flags").stdout
    objects = []
    for line in flags.splitlines():
        if line.startswith(table["objects"] + "="):
            objects = line.split("=", 1)[1].split()
    if not objects:
        print("keiland-stubs: %s lists no objects" % table["objects"])
        print("keiland-stubs: FAIL")
        return 1
    defined = names(layer, ["--defined-only"] + objects)
    used = names(layer, ["-u"] + objects)
    exported = subprocess.run([sys.executable, "-I", "userland/desktop/libkeiland/exports.py", "--list"], cwd=ROOT,
                              capture_output=True, text=True).stdout.split()

    # What needs a stub: the public functions not defined, and the own functions called but not defined.
    wanted = set(name for name in exported if name not in defined)
    wanted |= set(name for name in used if OWN.match(name) and name not in defined)
    prototype = prototypes()
    missing = sorted(name for name in wanted if name not in prototype)
    if missing:
        print("keiland-stubs: no prototype for: " + " ".join(missing))
        print("keiland-stubs: FAIL")
        return 1

    # The headers to include, and the stubs in the order of the names.
    headers = []
    for name in sorted(wanted):
        path = os.path.relpath(prototype[name][2], ROOT)
        if path.startswith("include/libc/"):
            continue
        short = os.path.relpath(path, "userland/desktop/libkeiland")
        if short in NOT_INCLUDED:
            print("keiland-stubs: %s is declared only in %s" % (name, path))
            print("keiland-stubs: FAIL")
            return 1
        if path not in headers:
            headers.append(path)
    text = HEAD % table
    if guard is None:
        text += "#include <vulkan/vulkan.h>\n\n"
    else:
        text += "#ifndef %s\n#include <vulkan/vulkan.h>\n#endif\n\n" % guard
    text += "#include <keiland/keiland.h>\n"
    for path in sorted(headers):
        text += '#include "%s"\n' % path
    text += "\n#include <errno.h>\n#include <stddef.h>\n#include <string.h>\n"
    for name in sorted(wanted):
        result, parameters, _ = prototype[name]
        body = stub(name, result, parameters, table["system"])
        if guard is not None and VULKAN_TYPE.search(result + " " + parameters):
            text += "\n#ifndef %s\n%s#endif\n" % (guard, body)
        else:
            text += "\n" + body

    # Written, or compared.
    if check:
        try:
            now = open(output).read()
        except OSError:
            now = ""
        if now != text:
            print("keiland-stubs: %s differs from what the generator writes" % table["output"])
            print("keiland-stubs: FAIL")
            return 1
    else:
        os.makedirs(os.path.dirname(output), exist_ok=True)
        with open(output, "w") as out:
            out.write(text)
    print("keiland-stubs: %d stubs (%d public)" % (len(wanted), len([n for n in wanted if n in exported])))
    print("keiland-stubs: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
