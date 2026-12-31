#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Writes ZIP archives and checks what unzip does with them.

  unzip-host-archives.py UNZIP WORKDIR

The archives are written byte by byte from PKWARE's APPNOTE (and, for the
large count, with Python's zipfile), so that each broken or hostile shape can
be made.  Every expected value follows from the specification of unzip: what
it may write and where, and the exit status it must report.
"""

import calendar
import io
import os
import random
import signal
import stat
import struct
import subprocess
import sys
import time
import zipfile
import zlib

UNZIP = sys.argv[1]
WORK = sys.argv[2]
FAILED = []

DATE = (2024, 3, 5, 14, 30, 10)
DOS_DATE = ((DATE[0] - 1980) << 9) | (DATE[1] << 5) | DATE[2]
DOS_TIME = (DATE[3] << 11) | (DATE[4] << 5) | (DATE[5] // 2)
STAMP = calendar.timegm(DATE)


def check(name, condition, detail=""):
    if condition:
        print("PASS: " + name)
    else:
        print("FAIL: " + name + ("  " + detail if detail else ""))
        FAILED.append(name)


class Entry:
    """One member to write: the name as recorded bytes, and what to say of it."""

    def __init__(self, name, data=b"", method=8, mode=None, host=3, flags=0,
                 crc=None, size=None, extra=b"", local_name=None, offset=None):
        self.name = name if isinstance(name, bytes) else name.encode("utf-8")
        self.data = data
        self.method = method
        self.mode = 0o100644 if mode is None else mode
        self.host = host
        self.flags = flags
        self.crc = zlib.crc32(data) if crc is None else crc
        self.size = len(data) if size is None else size
        self.extra = extra
        self.local_name = self.name if local_name is None else local_name
        self.offset = offset

    def packed(self):
        if self.method == 8:
            packer = zlib.compressobj(9, zlib.DEFLATED, -15)
            return packer.compress(self.data) + packer.flush()
        return self.data


def archive(entries, zip64=False, prefix=b"", comment=b""):
    """The bytes of an archive holding entries."""
    body = bytearray()
    offsets = []
    for entry in entries:
        packed = entry.packed()
        offsets.append(len(body))
        body += struct.pack("<IHHHHHIIIHH", 0x04034b50, 20, entry.flags, entry.method,
                            DOS_TIME, DOS_DATE, entry.crc, len(packed), entry.size,
                            len(entry.local_name), 0)
        body += entry.local_name + packed
    central = bytearray()
    for entry, offset in zip(entries, offsets):
        packed = entry.packed()
        if entry.offset is not None:
            offset = offsets[entry.offset]
        extra = entry.extra
        size, length, where = entry.size, len(packed), offset
        if zip64:
            extra = struct.pack("<HHQQQ", 1, 24, entry.size, len(packed), offset) + extra
            size = length = where = 0xffffffff
        external = (entry.mode << 16) | (0x10 if entry.name.endswith(b"/") else 0)
        central += struct.pack("<IBBHHHHHIIIHHHHHII", 0x02014b50, 20, entry.host, 20,
                               entry.flags, entry.method, DOS_TIME, DOS_DATE, entry.crc,
                               length, size, len(entry.name), len(extra), 0, 0, 0,
                               external, where)
        central += entry.name + extra
    start = len(body)
    out = bytearray(body) + central
    count = len(entries)
    if zip64:
        record = len(out)
        out += struct.pack("<IQHHIIQQQQ", 0x06064b50, 44, 45, 45, 0, 0, count, count,
                           len(central), start)
        out += struct.pack("<IIQI", 0x07064b50, 0, record, 1)
        out += struct.pack("<IHHHHIIH", 0x06054b50, 0, 0, 0xffff, 0xffff, 0xffffffff,
                           0xffffffff, len(comment)) + comment
    else:
        out += struct.pack("<IHHHHIIH", 0x06054b50, 0, 0, count, count, len(central),
                           start, len(comment)) + comment
    return prefix + bytes(out)


def directory(name):
    path = os.path.join(WORK, name)
    os.makedirs(path)
    return path


def write(path, data):
    with open(path, "wb") as output:
        output.write(data)
    return path


def read(path):
    with open(path, "rb") as source:
        return source.read()


def run(arguments, env=None, **options):
    environment = {"PATH": "/usr/bin:/bin", "TZ": "UTC", "LANG": "C",
                   "ASAN_OPTIONS": "exitcode=99", "UBSAN_OPTIONS": "halt_on_error=1:exitcode=99"}
    environment.update(env or {})
    options.setdefault("stdout", subprocess.PIPE)
    return subprocess.run([UNZIP] + arguments, stderr=subprocess.PIPE, env=environment,
                          timeout=120, **options)


def snapshot(root):
    """Every path under root with its kind, mode, time and contents."""
    seen = {}
    for here, directories, files in os.walk(root):
        for name in directories + files:
            path = os.path.join(here, name)
            status = os.lstat(path)
            content = None
            if stat.S_ISREG(status.st_mode):
                content = read(path)
            elif stat.S_ISLNK(status.st_mode):
                content = os.readlink(path)
            seen[os.path.relpath(path, root)] = (status.st_mode, status.st_mtime_ns, content)
    return seen


def leftovers(root):
    return [name for _, _, files in os.walk(root) for name in files if name.startswith(".unzip.")]


def extract(name, data, arguments=(), env=None):
    """Writes the archive and extracts it into a new directory."""
    base = directory(name)
    source = write(os.path.join(base, "a.zip"), data)
    target = os.path.join(base, "out")
    result = run(list(arguments) + ["-d", target, source], env)
    return result, target


# What an ordinary archive holds comes out with its contents, modes and times.
def basic():
    big = os.urandom(70000) + b"z" * 200000
    entries = [Entry("dir/", b"", 0, 0o040750), Entry("dir/deflated", big),
               Entry("dir/stored", b"stored data", 0, 0o100600),
               Entry("empty", b"", 0), Entry("deep/er/still", b"x" * 10),
               Entry("fat", b"f", 8, 0, host=0),
               Entry("setuid", b"s", 8, 0o104755),
               Entry("stamped", b"t", extra=struct.pack("<HHBi", 0x5455, 5, 1, 1000000000))]
    result, target = extract("basic", archive(entries))
    check("basic: status 0", result.returncode == 0, "%d %r" % (result.returncode, result.stderr))
    check("basic: contents", all(read(os.path.join(target, e.name.decode())) == e.data
                                 for e in entries if not e.name.endswith(b"/")))
    mode = lambda name: stat.S_IMODE(os.lstat(os.path.join(target, name)).st_mode)
    check("basic: modes", (mode("dir"), mode("dir/stored"), mode("dir/deflated"), mode("fat"),
                           mode("deep")) == (0o750, 0o600, 0o644, 0o644, 0o755))
    check("basic: setuid dropped", mode("setuid") == 0o755)
    times = lambda name: int(os.lstat(os.path.join(target, name)).st_mtime)
    check("basic: times", times("dir/stored") == STAMP and times("dir") == STAMP,
          "%d %d %d" % (times("dir/stored"), times("dir"), STAMP))
    check("basic: extended timestamp wins", times("stamped") == 1000000000)
    check("basic: one line per item", result.stdout.count(b"\n") == len(entries), repr(result.stdout))
    check("basic: lines", b"   creating: dir/\n" in result.stdout
          and b"  inflating: dir/deflated\n" in result.stdout
          and b" extracting: dir/stored\n" in result.stdout)
    check("basic: no temporary left", not leftovers(target))
    source = os.path.join(WORK, "basic", "a.zip")
    listed = run(["-l", source])
    check("basic: -l", listed.returncode == 0 and b"2024-03-05 14:30   dir/stored" in listed.stdout
          and b"8 files" in listed.stdout, repr(listed.stdout))
    tested = run(["-t", source])
    check("basic: -t", tested.returncode == 0 and b"No errors" in tested.stdout)
    quiet = run(["-q", "-d", os.path.join(WORK, "basic", "quiet"), source])
    check("basic: -q prints nothing", quiet.returncode == 0 and quiet.stdout == b"")

    result, target = extract("nothing", archive([]))
    check("zero entries", result.returncode == 0 and os.listdir(target) == [])


# Zip64 records, many entries, data before the archive and comments.
def large_forms():
    small = [Entry("one", b"1" * 100), Entry("two", b"2", 0)]
    for name, data in (("zip64", archive(small, zip64=True)),
                       ("prefix", archive(small, prefix=b"#!" + b"p" * 98)),
                       ("zip64-prefix", archive(small, zip64=True, prefix=b"p" * 100)),
                       ("comment", archive(small, comment=b"c" * 65535)),
                       ("fake-end", archive(small, comment=b"c" * 40 + struct.pack(
                           "<IHHHHIIH", 0x06054b50, 0, 0, 1, 1, 46, 3, 0)))):
        result, target = extract(name, data)
        check(name, result.returncode == 0 and read(os.path.join(target, "one")) == b"1" * 100
              and read(os.path.join(target, "two")) == b"2",
              "%d %r" % (result.returncode, result.stderr))

    base = directory("many")
    memory = io.BytesIO()
    with zipfile.ZipFile(memory, "w") as output:
        for number in range(70000):
            output.writestr("f%05d" % number, b"")
    source = write(os.path.join(base, "a.zip"), memory.getvalue())
    listed = run(["-l", source])
    check("70000 entries: -l", listed.returncode == 0 and b"70000 files" in listed.stdout)
    check("70000 entries: -t", run(["-q", "-t", source]).returncode == 0)


# Nothing is written outside the destination.
def hostile():
    base = directory("hostile")
    sentinel = directory("hostile/sentinel")
    write(os.path.join(sentinel, "target"), b"keep me")
    before = snapshot(sentinel)
    absolute = os.path.join(sentinel, "absolute")
    entries = [Entry(absolute, b"bad"), Entry("../sentinel/up", b"bad"),
               Entry("a/../../sentinel/up2", b"bad"), Entry(b"C:\\x", b"bad", host=0),
               Entry(b"", b"bad"), Entry(b"nul\0name", b"bad"),
               Entry("p/" + "n" * 256, b"bad"), Entry("good", b"good")]
    source = write(os.path.join(base, "names.zip"), archive(entries))
    target = os.path.join(base, "out")
    result = run(["-d", target, source])
    check("unsafe names: status 3", result.returncode == 3, str(result.returncode))
    check("unsafe names: only the good one", os.listdir(target) == ["good"], repr(os.listdir(target)))
    check("unsafe names: each reported", result.stderr.count(b"unsafe name") == 7, repr(result.stderr))

    result, target = extract("hostile/backslash", archive(
        [Entry(b"dir\\file", b"w", host=0), Entry(b"..\\up", b"w", host=10),
         Entry(b"unix\\name", b"u", host=3)]))
    check("backslash from FAT splits", read(os.path.join(target, "dir/file")) == b"w")
    check("backslash from Unix stays", read(os.path.join(target, "unix\\name")) == b"u")
    check("backslash '..' refused", result.returncode == 3 and not os.path.exists(os.path.join(WORK, "hostile/backslash/up")))

    # A symbolic link already in the destination is never written through.
    target = directory("hostile/links-in-destination")
    os.symlink("../sentinel", os.path.join(target, "through"))
    os.symlink("../sentinel/target", os.path.join(target, "final"))
    os.symlink("../sentinel/missing", os.path.join(target, "dangling"))
    source = write(os.path.join(base, "through.zip"), archive(
        [Entry("through/new", b"bad"), Entry("through/deep/new", b"bad"), Entry("through/", b"", 0, 0o040777),
         Entry("final", b"new"), Entry("dangling", b"new")]))
    result = run(["-d", target, source])
    check("link on the way: refused", result.returncode == 3 and snapshot(sentinel) == before,
          "%d %r" % (result.returncode, result.stderr))
    check("link at the name: kept without -o", os.path.islink(os.path.join(target, "final"))
          and os.path.islink(os.path.join(target, "dangling")))
    result = run(["-o", "-d", target, source])
    check("link at the name: replaced with -o", not os.path.islink(os.path.join(target, "final"))
          and read(os.path.join(target, "final")) == b"new"
          and read(os.path.join(target, "dangling")) == b"new")
    check("link at the name: nothing written through", snapshot(sentinel) == before)

    # Symbolic links from the archive are made only when they stay inside.
    link = lambda name, to: Entry(name, to.encode(), 0, 0o120777)
    result, target = extract("hostile/links", archive(
        [link("inside", "dir/file"), link("d/up", "../dir"), link("abs", sentinel),
         link("out", "../sentinel"), link("d/out2", "../../sentinel"), link("d/root", ".."),
         link("chain", "d/root/.."), link("s", "dir"), Entry("s/f", b"under"),
         link("t", "../sentinel"), Entry("t/g", b"under"), Entry("dir/file", b"data")]))
    made = lambda name: os.path.islink(os.path.join(target, name))
    check("links inside are made", made("inside") and made("d/up") and made("d/root")
          and read(os.path.join(target, "inside")) == b"data")
    check("links outside are not", not (made("abs") or made("out") or made("d/out2")
                                       or made("chain") or made("t")),
          repr(result.stderr))
    check("links: files under a link's name go in a directory", not made("s")
          and read(os.path.join(target, "s/f")) == b"under")
    check("links: status 3 and nothing outside", result.returncode == 3 and snapshot(sentinel) == before,
          str(result.returncode))

    # A link and a file of the same name with -o replaces the file by the link, inside.
    result, target = extract("hostile/link-over", archive(
        [Entry("same", b"file"), link("same", "other"), Entry("other", b"o")]), ["-o"])
    check("-o: a link replaces a file", result.returncode == 0 and os.path.islink(os.path.join(target, "same")))

    # Special files are not made.
    result, target = extract("hostile/special", archive(
        [Entry("fifo", b"", 0, 0o010644), Entry("device", b"", 0, 0o020644), Entry("file", b"f")]))
    check("special files skipped", result.returncode == 1 and os.listdir(target) == ["file"],
          "%d %r" % (result.returncode, os.listdir(target)))


# Archives that lie about what they hold.
def damaged():
    good = Entry("good", b"good")

    result, target = extract("local-name", archive([Entry("central", b"c", local_name=b"../local!")]))
    check("the central name wins", result.returncode == 0 and os.listdir(target) == ["central"])

    result, target = extract("lie", archive([Entry("lie", b"\0" * (64 << 20), size=10), good]))
    check("longer than recorded: 3 and no file", result.returncode == 3 and os.listdir(target) == ["good"],
          "%d %r" % (result.returncode, os.listdir(target)))

    result, target = extract("short", archive([Entry("short", b"abc", size=100), good]))
    check("shorter than recorded: 3", result.returncode == 3 and os.listdir(target) == ["good"])

    result, target = extract("crc", archive([Entry("bad", b"abc" * 1000, crc=1), good]))
    check("wrong CRC: 3 and no file", result.returncode == 3 and os.listdir(target) == ["good"])
    source = os.path.join(WORK, "crc", "a.zip")
    check("wrong CRC: -t", run(["-t", source]).returncode == 3)

    result, target = extract("overlap", archive([Entry("x", b"x" * 100), Entry("y", b"x" * 100, offset=0)]))
    check("overlapping entries: 2", result.returncode == 2 and not os.path.exists(target),
          str(result.returncode))

    whole = bytearray(archive([Entry("x", b"x" * 100, 0), good]))
    result, target = extract("truncated", bytes(whole[:len(whole) // 2]))
    check("truncated: 2", result.returncode == 2 and not os.path.exists(target))

    outside = bytearray(archive([Entry("x", b"x" * 100, 0), good]))
    place = outside.find(b"PK\x01\x02")
    struct.pack_into("<I", outside, place + 20, 0x7fffff00)
    result, target = extract("outside", bytes(outside))
    check("data past the end: 2 and no file", result.returncode == 2 and os.listdir(target) == ["good"],
          str(result.returncode))

    result, target = extract("encrypted", archive([Entry("secret", b"s", flags=1), good]))
    check("encrypted: 3", result.returncode == 3 and os.listdir(target) == ["good"])

    result, target = extract("method", archive([Entry("bz", b"s", method=12), good]))
    check("another method: 3", result.returncode == 3 and os.listdir(target) == ["good"])

    base = directory("not-zip")
    source = write(os.path.join(base, "a.zip"), b"not an archive at all, just text" * 3)
    check("not a ZIP: 2", run(["-l", source]).returncode == 2)
    check("empty file: 2", run(["-l", write(os.path.join(base, "e.zip"), b"")]).returncode == 2)
    check("no file: 9", run(["-l", os.path.join(base, "none.zip")]).returncode == 9)
    check("a directory: 9", run(["-l", base]).returncode == 9)
    check("usage: 10", run([]).returncode == 10 and run(["-n", "-o", source]).returncode == 10
          and run(["-l", "-t", source]).returncode == 10 and run(["-Z", source]).returncode == 10
          and run(["-O", "EBCDIC", source]).returncode == 10)


# The character sets of names.
def names():
    def extracted(label, entries, arguments=(), env=None):
        result, target = extract(label, archive(entries), arguments, env)
        return sorted(os.listdir(target))

    check("UTF-8 flag", extracted("n-flag", [Entry("日本.txt", flags=0x800)]) == ["日本.txt"])
    check("UTF-8 without flag", extracted("n-utf8", [Entry("日本.txt")]) == ["日本.txt"])
    japanese = [Entry("書類／請求書①.txt".encode("cp932"), host=0), Entry("表示.txt".encode("cp932"), host=0)]
    check("CP932 found out", extracted("n-932", japanese) == sorted(["書類／請求書①.txt", "表示.txt"]),
          repr(extracted("n-932b", japanese)))
    check("CP437 found out", extracted("n-437", [Entry(b"\x82.txt", host=0)]) == ["é.txt"])
    check("CP932 katakana for a Japanese user",
          extracted("n-kana", [Entry(b"\xb1.txt")], env={"LANG": "ja_JP.UTF-8"}) == ["ｱ.txt"])
    check("CP437 for the same bytes otherwise", extracted("n-kana2", [Entry(b"\xb1.txt")]) == ["▒.txt"])
    check("-O CP437", extracted("n-o437", [Entry("表.txt".encode("cp932"))], ["-O", "cp437"])
          == ["ò\\.txt"])
    check("-O SJIS", extracted("n-osjis", [Entry(b"\x82\xa0")], ["-O", "Shift_JIS"]) == ["あ"])
    check("broken UTF-8 bytes become '_'",
          extracted("n-broken", [Entry(b"a\xffb", flags=0x800)]) == ["a_b"])
    path = "ユニコード.txt".encode("utf-8")
    old = b"old-name.txt"
    field = struct.pack("<HHBI", 0x7075, 5 + len(path), 1, zlib.crc32(old)) + path
    check("Unicode Path field", extracted("n-7075", [Entry(old, extra=field)]) == ["ユニコード.txt"])
    stale = struct.pack("<HHBI", 0x7075, 5 + len(path), 1, 123) + path
    check("a stale Unicode Path is ignored", extracted("n-stale", [Entry(old, extra=stale)]) == ["old-name.txt"])

    result, target = extract("n-control", archive([Entry(b"a\x1b[31m\nb", b"c")]))
    check("control characters shown as '?'", result.stdout == b"  inflating: a?[31m?b\n", repr(result.stdout))


# -n, -o, -j, -p and patterns.
def options():
    data = archive([Entry("d/", b"", 0, 0o040755), Entry("d/a.txt", b"A"), Entry("d/e/b.log", b"B"),
                    Entry("c.txt", b"C")])
    base = directory("options")
    source = write(os.path.join(base, "a.zip"), data)
    target = os.path.join(base, "out")
    run(["-d", target, source])
    write(os.path.join(target, "c.txt"), b"mine")
    before = snapshot(target)
    for label, arguments in (("neither", []), ("-n", ["-n"])):
        result = run(arguments + ["-d", target, source])
        check(label + ": existing files kept, status 1", result.returncode == 1
              and read(os.path.join(target, "c.txt")) == b"mine"
              and b"c.txt: already exists" in result.stderr, str(result.returncode))
    check("kept files are not touched", snapshot(target)["c.txt"] == before["c.txt"])
    result = run(["-o", "-d", target, source])
    check("-o replaces", result.returncode == 0 and read(os.path.join(target, "c.txt")) == b"C")

    result, target = extract("junk", data, ["-j"])
    check("-j flattens", result.returncode == 0 and sorted(os.listdir(target)) == ["a.txt", "b.log", "c.txt"])

    result = run(["-p", source, "d/a.txt", "c.txt"])
    check("-p writes the data only", result.returncode == 0 and result.stdout == b"AC", repr(result.stdout))

    result, target = extract("pattern-none", data)
    base = os.path.join(WORK, "pattern")
    os.makedirs(base)
    result = run(["-d", base, source, "d/e/"])
    check("a directory takes what is under it", result.returncode == 0
          and sorted(snapshot(base)) == ["d", "d/e", "d/e/b.log"], repr(sorted(snapshot(base))))
    result = run(["-l", source, "*.txt"])
    check("shell pattern", b"2 files" in result.stdout, repr(result.stdout))
    result = run(["-l", source, "nothing*"])
    check("unmatched pattern: status 1", result.returncode == 1 and b"not found" in result.stderr)

    result, target = extract("twice", archive([Entry("x", b"first"), Entry("x", b"second")]))
    check("the same name twice: the first stays", result.returncode == 1
          and read(os.path.join(target, "x")) == b"first")
    result, target = extract("twice-o", archive([Entry("x", b"first"), Entry("x", b"second")]), ["-o"])
    check("the same name twice with -o", result.returncode == 0 and read(os.path.join(target, "x")) == b"second")

    base = directory("occupied")
    source = write(os.path.join(base, "a.zip"), archive([Entry("name", b"new"), Entry("file/inner", b"i")]))
    target = directory("occupied/out")
    os.makedirs(os.path.join(target, "name/keep"))
    write(os.path.join(target, "file"), b"mine")
    result = run(["-o", "-d", target, source])
    check("-o never replaces a directory or makes one of a file", result.returncode == 3
          and os.path.isdir(os.path.join(target, "name/keep"))
          and read(os.path.join(target, "file")) == b"mine" and not leftovers(target))

    target = directory("own-mode")
    os.makedirs(os.path.join(target, "d"))
    os.chmod(os.path.join(target, "d"), 0o700)
    run(["-d", target, os.path.join(WORK, "options", "a.zip")])
    check("a directory that was there keeps its mode",
          stat.S_IMODE(os.lstat(os.path.join(target, "d")).st_mode) == 0o700)

    result, target = extract("closed", archive([Entry("ro/", b"", 0, 0o040500), Entry("ro/in", b"i")]))
    check("a read-only directory is filled first", result.returncode == 0
          and read(os.path.join(target, "ro/in")) == b"i"
          and stat.S_IMODE(os.lstat(os.path.join(target, "ro")).st_mode) == 0o500)
    os.chmod(os.path.join(target, "ro"), 0o700)

    full = os.open("/dev/full", os.O_WRONLY)
    result = run(["-p", os.path.join(WORK, "options", "a.zip")], stdout=full)
    os.close(full)
    check("a full disk: 50", result.returncode == 50, str(result.returncode))


# A signal leaves no temporary file.
def interrupted():
    base = directory("signal")
    source = write(os.path.join(base, "a.zip"), archive([Entry("huge", b"\0" * (512 << 20))]))
    target = directory("signal/out")
    process = subprocess.Popen([UNZIP, "-d", target, source], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env={"ASAN_OPTIONS": "exitcode=99"})
    seen = False
    limit = time.time() + 60
    while time.time() < limit and process.poll() is None:
        if leftovers(target):
            seen = True
            break
        time.sleep(0.001)
    process.send_signal(signal.SIGTERM)
    process.wait(timeout=60)
    check("TERM: stopped while writing", seen and process.returncode == -signal.SIGTERM,
          "%s %d" % (seen, process.returncode))
    check("TERM: nothing left", os.listdir(target) == [], repr(os.listdir(target)))


# One changed byte never crashes unzip or lets it write outside.
def fuzzed():
    base = directory("fuzz")
    sentinel = directory("fuzz/sentinel")
    write(os.path.join(sentinel, "target"), b"keep me")
    before = snapshot(sentinel)
    path = "u.txt".encode()
    field = struct.pack("<HHBI", 0x7075, 5 + len(path), 1, zlib.crc32(b"o.txt")) + path
    seeds = [archive([Entry("d/", b"", 0, 0o040755), Entry("d/a", b"abc" * 100), Entry("s", b"s", 0),
                      Entry("l", b"d/a", 0, 0o120777), Entry(b"o.txt", b"o", extra=field),
                      Entry("表.txt".encode("cp932"), b"k", host=0)]),
             archive([Entry("one", b"1" * 100), Entry("x/two", b"2", 0)], zip64=True, prefix=b"p" * 20),
             archive([Entry("lie", b"\0" * 5000, size=10), Entry("../up", b"u")], comment=b"hello")]
    chooser = random.Random(1)
    source = os.path.join(base, "f.zip")
    crashed = []
    limit = time.time() + 120
    count = 0
    while count < 3000 and time.time() < limit:
        data = bytearray(seeds[count % len(seeds)])
        place = chooser.randrange(len(data))
        data[place] = chooser.choice([0, 1, 0x2e, 0x2f, 0x7f, 0x80, 0xff, chooser.randrange(256)])
        write(source, bytes(data))
        arguments = ["-t", source]
        if count % 2 == 1:
            arguments = ["-o", "-q", "-d", os.path.join(base, "out%d" % (count % len(seeds))), source]
        result = run(arguments, {"LANG": "ja"})
        if result.returncode not in (0, 1, 2, 3, 9, 10, 50):
            crashed.append((count, result.returncode, result.stderr[-2000:]))
            break
        count += 1
    check("fuzz: %d changed archives, no crash" % count, not crashed and count > 0, repr(crashed))
    check("fuzz: nothing outside", snapshot(sentinel) == before
          and sorted(os.listdir(base)) == sorted(n for n in os.listdir(base) if n in ("f.zip", "sentinel", "out0", "out1", "out2")),
          repr(os.listdir(base)))


def main():
    os.umask(0o022)
    for part in (basic, large_forms, hostile, damaged, names, options, interrupted, fuzzed):
        part()
    if FAILED:
        print("%d FAILED" % len(FAILED))
        return 1
    print("all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
