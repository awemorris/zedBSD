#!/usr/bin/python3
"""Writes the archives tar-failures-host-test.sh reads that tar would not write.

  /usr/bin/python3 -I tests/tar-failures-host-archive.py DIRECTORY

Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
"""
import os
import sys


def member(name, kind=b"0", target="", body=b"", size=None, mode=0o644, mtime=0):
    """Returns a ustar header and the body, with the size field given or the body's."""
    if size is None:
        size = b"%011o\0" % len(body)
    header = bytearray(512)
    header[0:len(name)] = name.encode()
    header[100:108] = b"%07o\0" % mode
    header[108:116] = b"0000000\0"
    header[116:124] = b"0000000\0"
    header[124:136] = size
    header[136:148] = b"%011o\0" % mtime
    header[148:156] = b" " * 8
    header[156:157] = kind
    header[157:157 + len(target)] = target.encode()
    header[257:265] = b"ustar\00000"
    header[148:156] = b"%06o\0 " % sum(header)
    return bytes(header) + body + bytes(-len(body) % 512)


def records(*pairs):
    """Returns an extended header of the records for the member after it."""
    body = b""
    for keyword, value in pairs:
        record = b" %s=%s\n" % (keyword, value)
        length = len(record) + 1
        while len(b"%d" % length) + len(record) != length:
            length += 1
        body += b"%d" % length + record
    return member("extended", b"x", body=body)


def write(name, *members):
    """Writes the members and the end blocks as an archive."""
    with open(os.path.join(sys.argv[1], name), "wb") as archive:
        archive.write(b"".join(members) + bytes(1024))


after = member("after", body=b"after\n")
# A link out of the destination, then members under it: a new file and one that is there.
write("behind.tar", member("d", b"2", "../behind"), member("d/new", body=b"new\n"), member("d/old", body=b"new\n"), after)
write("through.tar", member("d", b"2", "../outside"), member("got", b"1", "d/s"), after)
write("last.tar", member("last", b"2", "../outside/s"), member("hard", b"1", "last"), after)
write("missing.tar", member("old", b"1", "nothing"), after)
write("below.tar", member("f", body=b"f\n"), member("old", b"1", "f/x"), after)
for label, value in (("max", b"18446744073709551615"), ("sign", b"9223372036854775808"),
                     ("over", b"99999999999999999999999"), ("negative", b"-5"), ("word", b"five")):
    write("size-%s.tar" % label, records((b"size", value)), member("sized", body=b"body\n"), after)
write("size-empty.tar", records((b"size", b"")), member("sized", body=b"body\n"), after)
write("size-good.tar", records((b"size", b"5")), member("sized", body=b"body\n", size=b"%011o\0" % 0), after)
write("long.tar", records((b"path", b"l" * 150), (b"mtime", b"77")), member("short", body=b"body\n"), after)
write("gnulong.tar", member("././@LongLink", b"L", body=b"l" * 150 + b"\0"), member("short", body=b"body\n"), after)
# Directories that are gone, with a link in their place or above it, before
# their metadata is given.
inner = member("a/b", b"5")
aside = member("a", b"2", "../outside")
write("gone-symlink.tar", member("a", b"5"), inner, member("a/b", b"2"), aside, after)
write("gone-link.tar", member("t", b"5"), member("a", b"5"), inner, member("a/b", b"1", "t"), aside, after)
write("gone-slash.tar", member("a/", b"5"), aside, after)
write("directory.tar", member("t", b"5"), member("old", b"1", "t"), after)
write("self.tar", member("t", b"5"), member("t", b"1", "t"), after)
for number, names in enumerate((("d", "d"), ("d/", "d"), ("./d", "d/"), ("d//", "./d"))):
    write("again-%d.tar" % number, member("p", b"5", mode=0o700, mtime=50),
          member("p/" + names[0].lstrip("./"), b"5", mode=0o700, mtime=60),
          member(names[0], b"5", mode=0o700, mtime=100), member("d/x", b"5", mode=0o750, mtime=70),
          member(names[1], b"5", mode=0o500, mtime=200), member("p", b"5", mode=0o755, mtime=300))
write("newdir.tar", member("old", b"1", "new/x"), after)
