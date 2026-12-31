#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Makes the C strings that hold the prelude, the parts of the web platform
written in the page's own language.

  gen-prelude.py            write bind/prelude-source.inc, bind/prelude-net.inc, bind/prelude-intl.inc and bind/prelude-surface.inc
  gen-prelude.py --check    write nothing; compare them with the committed ones

bind/prelude-source.inc is made from the files of bind/prelude/ (except
net.js) joined in the order of PARTS below, and bind/prelude-net.inc from
bind/prelude/net.js.  bind/prelude-intl.inc is made from the files of
bind/intl/ (one per language, named after its tag: en.js, ja.js): each holds
one object literal in parentheses, the locale data of that language, which
the prelude evaluates when a page first uses the language.  bind/prelude-surface.inc is made from the files of
bind/surface-js/ (one per script group, named after the group: subtle.js): each holds one function expression
that the surface table's members call into, evaluated when a page first uses the group, and it must not name the
global object (a page may have changed it).  Each .js file starts with the four lines of HEADER
(three comment lines and an empty line); the rest, the body, is the text
that goes into the C string.  A body may be empty; any other body ends with
a newline and has no control character (a tab or a carriage return
included).  The output is committed; the build does not run this script.

--check exits 0 if both files are as the script would write them, 1 if one
differs, and 2 if an input is wrong (a file of bind/prelude/ that calls the raw Object.defineProperty or Reflect.defineProperty is wrong too; a message `gen-prelude: <file>: <why>`
goes to the standard error).  Writing a file also touches bind/prelude.c so
that a build that looks at the times of the .c and .h files rebuilds.
"""

import os
import re
import sys

HEADER = "// zedBSD\n// Copyright (C) 2026 Awe Morris\n// SPDX-License-Identifier: Zlib\n\n"

# The most bytes of text one piece of a C string is cut at (below the 16380 of Microsoft's compiler) (a line that is longer is a piece alone).
PIECE_MAX = 16000

# The order matters: the files are joined as they are listed.
PARTS = [
    "head", "abort", "url", "ecma", "language", "intl", "messaging", "worker", "worker-scope", "audio-worklet", "media-query", "history", "window-misc", "visual-viewport", "hyperlink",
    "form-reflection", "form-validity", "script-element", "probes", "lcp", "custom-elements", "element-internals", "aria-reflection", "events", "cookie-store", "geometry-misc", "scroll-promise",
    "cssom", "focus", "iterables", "view-transitions", "import", "animation", "fonts", "range-rects",
    "caret", "selection", "dom-parser", "html-unsafe", "iframe", "image-decode", "storage-access", "frames", "close-watcher", "popover", "document-misc", "xpath", "inner-text", "selection-html", "selection-modify",
    "selection-pointer",
    "editing", "editing-blocks", "editing-undo", "editing-format", "editing-paste", "highlight", "canvas", "image-bitmap",
    "dialog", "fullscreen", "clipboard", "streams", "media", "web-vtt", "text-track", "mse", "webauthn", "locks", "scheduler", "tail",
]

LIBBROWSER = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
PRELUDE_DIR = os.path.join(LIBBROWSER, "bind", "prelude")
INTL_DIR = os.path.join(LIBBROWSER, "bind", "intl")
SURFACE_JS_DIR = os.path.join(LIBBROWSER, "bind", "surface-js")
BIND_DIR = os.path.join(LIBBROWSER, "bind")


class InputError(Exception):
    pass


def read_body(path):
    """Returns the body of one .js file, after the header; raises InputError if the file is wrong."""
    name = os.path.relpath(path, LIBBROWSER)
    try:
        with open(path, "rb") as stream:
            raw = stream.read()
    except OSError as error:
        raise InputError("%s: %s" % (name, error.strerror))
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError:
        raise InputError("%s: not UTF-8" % name)
    if not text.startswith(HEADER):
        raise InputError("%s: the first four lines are not the header" % name)
    body = text[len(HEADER):]
    if body != "" and not body.endswith("\n"):
        raise InputError("%s: the body does not end with a newline" % name)
    for char in body:
        if char != "\n" and ord(char) < 0x20:
            raise InputError("%s: a control character (0x%02x) in the body" % (name, ord(char)))
    return body


# A call of the raw Object.defineProperty or Reflect.defineProperty: the files of bind/prelude/ define through the wrapper of head.js (it names the
# getter and the setter of an accessor), which takes the two functions in its own declaration (a declaration does not call them, so it is not a match).
RAW_DEFINE = re.compile(r"\b(?:Object|Reflect)\.defineProperty\s*\(")


def read_prelude_body(name):
    """Returns the body of bind/prelude/NAME.js; raises InputError if the file is wrong or defines a property through the raw function."""
    path = os.path.join(PRELUDE_DIR, name + ".js")
    body = read_body(path)
    match = RAW_DEFINE.search(body)
    if match is not None:
        line = body.count("\n", 0, match.start()) + 1 + HEADER.count("\n")
        raise InputError("%s:%d: a call of %s; use OBJECT_DEFINE_PROPERTY or REFLECT_DEFINE_PROPERTY (they name an accessor's functions)" %
                         (os.path.relpath(path, LIBBROWSER), line, match.group(0).rstrip("( \t")))
    return body


def make_pieces(variable, text):
    """Returns the C text of the pieces of text (which is empty or ends with a newline).

    The text is cut into pieces of whole lines, none more than PIECE_MAX bytes (one piece holds a line
    longer than that by itself): a C compiler takes no string longer than a limit (Microsoft's: 16380
    bytes for one and 65535 joined), so the text is not one string.  Each piece is a string of its own, and VARIABLE is the
    array of the pieces (struct prelude_piece, which bind/prelude.c declares), in order.
    """
    lines = text.split("\n")[:-1]
    pieces = []
    current = []
    size = 0
    for line in lines:
        # A line with its newline, as the C string holds it (the lines are ASCII or UTF-8: the bytes count).
        length = len(line.encode("utf-8")) + 1
        if current and size + length > PIECE_MAX:
            pieces.append(current)
            current = []
            size = 0
        current.append(line)
        size += length
    if current or not pieces:
        pieces.append(current)

    out = []
    for index, piece in enumerate(pieces):
        out.append("static const char %s_%d[] =\n" % (variable, index))
        for line in piece:
            out.append('\t"%s\\n"\n' % line.replace("\\", "\\\\").replace('"', '\\"'))
        if not piece:
            out.append('\t""\n')
        out[-1] = out[-1][:-1] + ";\n"
    out.append("static const struct prelude_piece %s[] = {\n" % variable)
    for index in range(len(pieces)):
        out.append("\t{ %s_%d, sizeof(%s_%d) - 1U },\n" % (variable, index, variable, index))
    out.append("};\n")
    return "".join(out)


def make_inc(variable, header_line, text):
    """Returns the text of an .inc file for the C strings of text (see make_pieces)."""
    return header_line + "\n" + make_pieces(variable, text)


def make_intl_inc(languages):
    """Returns the text of bind/prelude-intl.inc for LANGUAGES, a sorted list of (tag, body)."""
    out = ["/* Made by tools/gen-prelude.py from the files of bind/intl/; edit those and run the script. */\n"]
    for tag, body in languages:
        out.append(make_pieces("prelude_intl_%s" % tag, body))
    out.append("static const struct prelude_intl prelude_intl_files[] = {\n")
    for tag, body in languages:
        out.append('\t{ "%s", prelude_intl_%s, sizeof(prelude_intl_%s) / sizeof(prelude_intl_%s[0]) },\n' % (tag, tag, tag, tag))
    out.append("};\n")
    return "".join(out)


def make_group_inc(groups):
    """Returns the text of bind/prelude-surface.inc for GROUPS, a sorted list of (name, body)."""
    out = ["/* Made by tools/gen-prelude.py from the files of bind/surface-js/; edit those and run the script. */\n"]
    for name, body in groups:
        out.append(make_pieces("prelude_group_%s" % name.replace("-", "_"), body))
    out.append("static const struct prelude_group prelude_groups[] = {\n")
    for name, body in groups:
        variable = "prelude_group_%s" % name.replace("-", "_")
        out.append('\t{ "%s", %s, sizeof(%s) / sizeof(%s[0]) },\n' % (name, variable, variable, variable))
    out.append("};\n")
    return "".join(out)


def build_outputs():
    """Returns [(path, content)] of the two files."""
    body = "".join(read_prelude_body(part) for part in PARTS)
    net = read_prelude_body("net")
    languages = []
    for name in sorted(os.listdir(INTL_DIR)):
        tag, extension = os.path.splitext(name)
        if extension != ".js" or not tag.isalpha() or not tag.islower():
            raise InputError("bind/intl/%s: not a file named after a language tag (en.js)" % name)
        languages.append((tag, read_body(os.path.join(INTL_DIR, name))))
    groups = []
    for name in sorted(os.listdir(SURFACE_JS_DIR)):
        group, extension = os.path.splitext(name)
        if extension != ".js" or re.fullmatch(r"[a-z][a-z0-9-]*", group) is None:
            raise InputError("bind/surface-js/%s: not a file named after a group (subtle.js)" % name)
        text = read_body(os.path.join(SURFACE_JS_DIR, name))
        word = re.search(r"\b(globalThis|window|self)\b", text)
        if word is not None:
            raise InputError("bind/surface-js/%s: the source names %s, which the page may have changed" % (name, word.group(1)))
        groups.append((group, text))
    return [
        (os.path.join(BIND_DIR, "prelude-source.inc"),
         make_inc("prelude_source",
                  "/* Made by tools/gen-prelude.py from the files of bind/prelude/; edit those and run the script. */",
                  body)),
        (os.path.join(BIND_DIR, "prelude-net.inc"),
         make_inc("prelude_net_source",
                  "/* Made by tools/gen-prelude.py from bind/prelude/net.js; edit that and run the script. */",
                  net)),
        (os.path.join(BIND_DIR, "prelude-intl.inc"), make_intl_inc(languages)),
        (os.path.join(BIND_DIR, "prelude-surface.inc"), make_group_inc(groups)),
    ]


def read_current(path):
    try:
        with open(path, "rb") as stream:
            return stream.read().decode("utf-8")
    except (OSError, UnicodeDecodeError):
        return None


def main(argv):
    check = False
    for arg in argv[1:]:
        if arg == "--check":
            check = True
        else:
            sys.stderr.write("usage: gen-prelude.py [--check]\n")
            return 2
    try:
        outputs = build_outputs()
    except InputError as error:
        sys.stderr.write("gen-prelude: %s\n" % error)
        return 2

    changed = [(path, content) for path, content in outputs if read_current(path) != content]
    if check:
        for path, _ in changed:
            print("gen-prelude: %s differs" % os.path.relpath(path, LIBBROWSER))
        if changed:
            return 1
        print("gen-prelude: OK")
        return 0

    for path, content in changed:
        with open(path, "w", encoding="utf-8", newline="") as stream:
            stream.write(content)
        print("gen-prelude: wrote %s" % os.path.relpath(path, LIBBROWSER))
    if changed:
        os.utime(os.path.join(BIND_DIR, "prelude.c"))
    else:
        print("gen-prelude: up to date")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
