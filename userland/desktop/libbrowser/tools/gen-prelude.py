#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Makes the C strings that hold the prelude, the parts of the web platform
written in the page's own language.

  gen-prelude.py            write bind/prelude-source.inc and bind/prelude-net.inc
  gen-prelude.py --check    write nothing; compare them with the committed ones

bind/prelude-source.inc is made from the files of bind/prelude/ (except
net.js) joined in the order of PARTS below, and bind/prelude-net.inc from
bind/prelude/net.js.  Each .js file starts with the four lines of HEADER
(three comment lines and an empty line); the rest, the body, is the text
that goes into the C string.  A body may be empty; any other body ends with
a newline and has no control character (a tab or a carriage return
included).  The output is committed; the build does not run this script.

--check exits 0 if both files are as the script would write them, 1 if one
differs, and 2 if an input is wrong (a message `gen-prelude: <file>: <why>`
goes to the standard error).  Writing a file also touches bind/prelude.c so
that a build that looks at the times of the .c and .h files rebuilds.
"""

import os
import sys

HEADER = "// zedBSD\n// Copyright (C) 2026 Awe Morris\n// SPDX-License-Identifier: Zlib\n\n"

# The order matters: the files are joined as they are listed.
PARTS = [
    "head", "abort", "url", "language", "intl", "messaging", "media-query", "history", "window-misc", "hyperlink",
    "form-reflection", "probes", "lcp", "event-timing", "custom-elements", "events", "geometry-misc",
    "cssom", "focus", "iterables", "view-transitions", "import", "animation", "fonts", "range-rects",
    "caret", "html-unsafe", "iframe", "storage-access", "frames", "popover", "document-misc", "inner-text", "canvas",
    "dialog", "streams", "media", "mse", "webauthn", "tail",
]

LIBBROWSER = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
PRELUDE_DIR = os.path.join(LIBBROWSER, "bind", "prelude")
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


def make_inc(variable, header_line, text):
    """Returns the text of an .inc file for the C string of text (which is empty or ends with a newline)."""
    out = [header_line + "\n", "static const char %s[] =\n" % variable]
    lines = text.split("\n")[:-1]
    for line in lines:
        out.append('\t"%s\\n"\n' % line.replace("\\", "\\\\").replace('"', '\\"'))
    if not lines:
        out.append('\t""\n')
    out[-1] = out[-1][:-1] + ";\n"
    return "".join(out)


def build_outputs():
    """Returns [(path, content)] of the two files."""
    body = "".join(read_body(os.path.join(PRELUDE_DIR, part + ".js")) for part in PARTS)
    net = read_body(os.path.join(PRELUDE_DIR, "net.js"))
    return [
        (os.path.join(BIND_DIR, "prelude-source.inc"),
         make_inc("prelude_source",
                  "/* Made by tools/gen-prelude.py from the files of bind/prelude/; edit those and run the script. */",
                  body)),
        (os.path.join(BIND_DIR, "prelude-net.inc"),
         make_inc("prelude_net_source",
                  "/* Made by tools/gen-prelude.py from bind/prelude/net.js; edit that and run the script. */",
                  net)),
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
