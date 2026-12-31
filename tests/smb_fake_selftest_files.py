# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""The self test of the file operations of the fake SMB server: handles,
names, listings, compounds, CANCEL, the faults on files and the refusals."""

import errno
import os
import socket
import struct
import tempfile
import time

from smb_fake_wire import FLAG_ASYNC, Header, STATUS, unseal
from smb_fake_server import Server
from smb_fake_files import status_of
from smb_fake_client import ACCESS_DELETE, ACCESS_READ, ACCESS_WRITE, Client, ClientError, parse_create
from smb_fake_checks import attempt, expect_violation, make_options

# A handle no server has given out, and the one that names the handle of the
# request before it in a compound.
NO_HANDLE = bytes(range(16))
PREVIOUS = b"\xff" * 16

# 2020-01-02T03:04:05Z as a FILETIME (100 ns since 1601) and as seconds since 1970.
STAMP_FILETIME = 132224078450000000
STAMP_SECONDS = 1577934245

# The bind of srvsvc and NetrShareEnum of the host "127.0.0.1" (MS-SRVS
# 3.1.4.8, C706 chapter 12), and a status of a broken pipe (MS-ERREF).
RPC_BIND = bytes.fromhex("05000b03100000004800000001000000b810b810000000000100000000000100"
                         "c84f324b7016d30112785a47bf6ee18803000000045d888aeb1cc9119fe808002b10486002000000")
RPC_ENUM = bytes.fromhex("050000031000000060000000020000004800000000000f00"
                         "000002000c000000000000000c0000005c005c003100320037002e0030002e0030002e003100"
                         "00000100000001000000040002000000000000000000ffffffff0800020000000000")
STATUS_PIPE_DISCONNECTED = 0xC00000B0


class Run:
    """One logged in client on a share of its own, and what the checks need."""

    def __init__(self, checks, root, name, server=None, client=None, share="data"):
        self.checks = checks
        self.name = name
        self.directory = tempfile.mkdtemp(prefix="files-", dir=root)
        self.instance = Server(make_options(self.directory, **(server or {})))
        self.client = Client(self.instance.start(), **(client or {}))
        self.client.negotiate()
        self.client.login()
        self.tree = self.client.tree_connect(share)

    def path(self, *parts):
        return os.path.join(self.directory, *parts)

    def check(self, name, condition):
        return self.checks.check(self.name + ": " + name, condition)

    def make(self, name, data=b""):
        with open(self.path(name), "wb") as handle:
            handle.write(data)

    def content(self, name):
        with open(self.path(name), "rb") as handle:
            return handle.read()

    def opened(self, name, access=ACCESS_READ, disposition=1, options=0):
        return self.client.create(self.tree, name, access, disposition, options)

    def refused(self, label, name, status, access=ACCESS_READ, disposition=1, options=0):
        try:
            self.client.create(self.tree, name, access, disposition, options, expect=STATUS[status])
            self.check(label + " " + status, True)
        except ClientError as error:
            self.check("%s: %s, expected %s" % (label, error, status), False)

    def expect(self, label, status, call, *arguments, **options):
        try:
            call(*arguments, expect=STATUS[status], **options)
            self.check(label + " " + status, True)
        except ClientError as error:
            self.check("%s: %s, expected %s" % (label, error, status), False)

    def end(self, left=0, violations=0):
        self.client.close()
        self.instance.stop()
        lines = self.instance.violations()
        self.check("violations %s" % lines, len(lines) == violations)
        self.check("left %d" % left, "left 1 %d" % left in self.instance.lines)


def guarded(checks, name, function, *arguments):
    """Runs one group of checks; an unexpected answer fails it, not the whole test."""
    try:
        function(*arguments)
    except Exception as error:
        checks.check("%s raised %s: %s" % (name, type(error).__name__, error), False)


def test_content(checks, root):
    run = Run(checks, root, "content")
    client = run.client
    file = run.opened("new.txt", ACCESS_READ | ACCESS_WRITE, 2)
    run.check("made", file["action"] == 2 and file["attributes"] == 0x20 and file["size"] == 0)
    run.check("write count", client.write(run.tree, file["id"], 0, b"hello") == 5)
    run.check("write past end", client.write(run.tree, file["id"], 10, b"x") == 1)
    run.check("read", client.read(run.tree, file["id"], 0, 100) == b"hello\0\0\0\0\0x")
    run.check("read middle", client.read(run.tree, file["id"], 1, 3) == b"ell")
    run.expect("read at end", "END_OF_FILE", client.read, run.tree, file["id"], 11, 10)
    client.flush(run.tree, file["id"])
    info = client.close_handle(run.tree, file["id"])
    run.check("close attributes", info["flags"] == 1 and info["size"] == 11 and info["attributes"] == 0x20)
    run.check("on disk", run.content("new.txt") == b"hello\0\0\0\0\0x")

    again = run.opened("new.txt", disposition=3)
    run.check("open if, present", again["action"] == 1 and again["size"] == 11)
    info = client.close_handle(run.tree, again["id"], flags=0)
    run.check("close without attributes", info["flags"] == 0 and info["size"] == 0)
    other = run.opened("other", ACCESS_WRITE, 3)
    run.check("open if, absent", other["action"] == 2)
    client.close_handle(run.tree, other["id"])

    # 1 MiB in one request, charged 16.
    big = run.opened("big", ACCESS_READ | ACCESS_WRITE, 2)
    data = bytes(range(256)) * 4096
    run.check("1 MiB write", client.write(run.tree, big["id"], 0, data) == 1048576)
    run.check("1 MiB read", client.read(run.tree, big["id"], 0, 1048576) == data)
    run.expect("read longer than the maximum", "INVALID_PARAMETER", client.read, run.tree, big["id"], 0, 1048577)
    client.close_handle(run.tree, big["id"])
    run.end()


def test_refusals(checks, root):
    run = Run(checks, root, "refusals")
    client = run.client
    run.make("file", b"abc")
    folder = run.opened("dir", disposition=2, options=1)
    run.check("folder made", folder["action"] == 2 and folder["attributes"] == 0x10 and folder["size"] == 0)
    run.expect("read of a folder", "INVALID_DEVICE_REQUEST", client.read, run.tree, folder["id"], 0, 10)
    client.close_handle(run.tree, folder["id"])
    run.check("folder on disk", os.path.isdir(run.path("dir")))
    top = run.opened("", options=1)
    run.check("the top of the share", top["attributes"] == 0x10)
    client.close_handle(run.tree, top["id"])

    run.refused("make what is there", "file", "OBJECT_NAME_COLLISION", disposition=2)
    run.refused("folder as a file", "dir", "FILE_IS_A_DIRECTORY", options=0x40)
    run.refused("file as a folder", "file", "NOT_A_DIRECTORY", options=1)
    run.refused("absent", "nothing", "OBJECT_NAME_NOT_FOUND")
    run.refused("absent folder on the way", "no\\file", "OBJECT_PATH_NOT_FOUND")
    run.refused("file on the way", "file\\x", "NOT_A_DIRECTORY")
    for name in ("..", "a\\..\\b", ".", "\\a", "a\\", "a\\\\b", "a/b", "a\0b", "dir\\.."):
        run.refused("name %r" % name, name, "OBJECT_NAME_INVALID", disposition=3, access=ACCESS_WRITE)
    run.refused("disposition 4", "file", "NOT_SUPPORTED", disposition=4)
    pipes = client.tree_connect("IPC$")
    run.expect("no such pipe", "OBJECT_NAME_NOT_FOUND", client.create, pipes, "samr", ACCESS_READ, 1, 0)

    reader = run.opened("file")
    writer = run.opened("file", ACCESS_WRITE)
    run.expect("read on a write handle", "ACCESS_DENIED", client.read, run.tree, writer["id"], 0, 1)
    client.close_handle(run.tree, writer["id"])
    run.expect("write on a read handle", "ACCESS_DENIED", client.write, run.tree, reader["id"], 0, b"z")
    run.expect("set on a read handle", "ACCESS_DENIED", client.set_info, run.tree, reader["id"], 20, bytes(8))
    run.expect("delete on a read handle", "ACCESS_DENIED", client.set_info, run.tree, reader["id"], 13, b"\x01")
    run.expect("class 99", "INVALID_INFO_CLASS", client.query_info, run.tree, reader["id"], 99)
    run.expect("set class 99", "INVALID_INFO_CLASS", client.set_info, run.tree, reader["id"], 99, b"\x01")
    run.expect("listing of a file", "INVALID_PARAMETER", client.query_directory, run.tree, reader["id"], 1, 4096)
    client.close_handle(run.tree, reader["id"])
    run.expect("closed handle", "FILE_CLOSED", client.read, run.tree, reader["id"], 0, 1)
    run.expect("closed twice", "FILE_CLOSED", client.close_handle, run.tree, reader["id"])

    os.chmod(run.path("file"), 0o444)
    run.refused("read only file to write", "file", "ACCESS_DENIED", access=ACCESS_WRITE)
    locked = run.opened("file", ACCESS_DELETE)
    run.check("read only attribute", locked["attributes"] == 0x21)
    run.expect("delete read only", "CANNOT_DELETE", client.set_info, run.tree, locked["id"], 13, b"\x01")
    client.close_handle(run.tree, locked["id"])
    os.chmod(run.path("file"), 0o644)

    run.make("dir/inside")
    full = run.opened("dir", ACCESS_DELETE, options=1)
    run.expect("delete a folder with a file", "DIRECTORY_NOT_EMPTY", client.set_info, run.tree, full["id"], 13, b"\x01")
    client.close_handle(run.tree, full["id"])
    run.check("folder kept", os.path.exists(run.path("dir", "inside")))

    os.symlink("file", run.path("link"))
    os.symlink("dir", run.path("linkdir"))
    run.refused("symlink", "link", "STOPPED_ON_SYMLINK")
    run.refused("symlink on the way", "linkdir\\inside", "STOPPED_ON_SYMLINK")
    link = run.opened("link", options=0x200000)
    run.check("symlink itself", link["attributes"] & 0x400)
    tag = client.query_info(run.tree, link["id"], 35)
    run.check("symlink tag", struct.unpack("<II", tag)[1] == 0xA000000C)
    client.close_handle(run.tree, link["id"])

    run.check("error ENOSPC", status_of(OSError(errno.ENOSPC, "")) == STATUS["DISK_FULL"])
    run.check("error EIO", status_of(OSError(errno.EIO, "")) == 0xC0000185)
    run.check("error EPERM", status_of(OSError(errno.EPERM, "")) == STATUS["ACCESS_DENIED"])
    run.end()


def test_changes(checks, root):
    run = Run(checks, root, "changes")
    client = run.client
    run.make("file", b"hello")
    before = os.stat(run.path("file")).st_atime_ns
    handle = run.opened("file", ACCESS_WRITE | ACCESS_DELETE)
    client.set_info(run.tree, handle["id"], 4, struct.pack("<QQQQII", 0, 0, STAMP_FILETIME, 0, 0, 0))
    status = os.stat(run.path("file"))
    run.check("write time set", status.st_mtime_ns == STAMP_SECONDS * 1000000000)
    run.check("access time kept", status.st_atime_ns == before)
    basic = client.query_info(run.tree, handle["id"], 18)
    run.check("write time answered", struct.unpack_from("<Q", basic, 16)[0] == STAMP_FILETIME)
    client.set_info(run.tree, handle["id"], 4, struct.pack("<QQQQII", 0, 0, 0, 0, 1, 0))
    run.check("read only set", os.stat(run.path("file")).st_mode & 0o222 == 0)
    run.check("read only shown", struct.unpack("<II", client.query_info(run.tree, handle["id"], 35))[0] == 0x21)
    client.set_info(run.tree, handle["id"], 4, struct.pack("<QQQQII", 0, 0, 0, 0, 0x80, 0))
    run.check("read only cleared", os.stat(run.path("file")).st_mode & 0o200)

    client.set_info(run.tree, handle["id"], 20, struct.pack("<Q", 3))
    run.check("cut to 3", run.content("file") == b"hel")
    client.set_info(run.tree, handle["id"], 20, struct.pack("<Q", 6))
    run.check("grown to 6", run.content("file") == b"hel\0\0\0")

    every = client.query_info(run.tree, handle["id"], 18)
    run.check("all information", len(every) == 100 + 2 * len("\\file") and every[100:].decode("utf-16-le") == "\\file")
    run.check("all information fields", struct.unpack_from("<Q", every, 48)[0] == 6
              and struct.unpack_from("<I", every, 96)[0] == 10 and every[61] == 0
              and struct.unpack_from("<Q", every, 64)[0] == os.stat(run.path("file")).st_ino)
    part = client.query_info(run.tree, handle["id"], 18, 104, expect=STATUS["BUFFER_OVERFLOW"])
    run.check("all information cut", len(part) == 104 and part == every[:104])

    space = client.query_info(run.tree, handle["id"], 7, info_type=2)
    total, _, _, sectors, size = struct.unpack("<QQQII", space)
    local = os.statvfs(run.directory)
    run.check("space", total == local.f_blocks and sectors * size == local.f_frsize)

    os.mkdir(run.path("dir"))
    client.rename(run.tree, handle["id"], "dir\\moved")
    run.check("renamed", not os.path.exists(run.path("file")) and run.content("dir/moved") == b"hel\0\0\0")
    moved = client.query_info(run.tree, handle["id"], 18)
    run.check("name follows", moved[100:].decode("utf-16-le") == "\\dir\\moved")
    run.make("there", b"t")
    run.expect("rename onto a file", "OBJECT_NAME_COLLISION", client.rename, run.tree, handle["id"], "there")
    client.rename(run.tree, handle["id"], "there", replace=1)
    run.check("replaced", run.content("there") == b"hel\0\0\0" and not os.path.exists(run.path("dir", "moved")))
    run.expect("rename onto a folder", "OBJECT_NAME_COLLISION", client.rename, run.tree, handle["id"], "dir", 1)
    client.close_handle(run.tree, handle["id"])

    gone = run.opened("there", ACCESS_DELETE)
    client.set_info(run.tree, gone["id"], 13, b"\x01")
    run.check("kept until closed", os.path.exists(run.path("there")))
    client.close_handle(run.tree, gone["id"])
    run.check("removed", not os.path.exists(run.path("there")))
    gone = run.opened("dir", ACCESS_DELETE, options=1)
    client.set_info(run.tree, gone["id"], 13, b"\x01")
    client.close_handle(run.tree, gone["id"])
    run.check("folder removed", not os.path.exists(run.path("dir")))
    run.end()


def test_handles(checks, root):
    run = Run(checks, root, "handles")
    client = run.client
    run.make("file", b"abc")
    handle = run.opened("file")
    second = client.tree_connect("data")
    run.expect("handle on another tree", "FILE_CLOSED", client.read, second, handle["id"], 0, 1)

    other = Client(run.instance.port)
    other.negotiate()
    other.login()
    tree = other.tree_connect("data")
    run.expect("handle of another session", "FILE_CLOSED", other.read, tree, handle["id"], 0, 1)
    other.close()

    client.close_handle(run.tree, handle["id"])
    kept = run.opened("file")
    run.opened("file")
    client.tree_disconnect(second)
    lines = run.instance.lines
    opens = [line.split() for line in lines if line.startswith("open 1 ")]
    closes = [line for line in lines if line.startswith("close 1 ")]
    run.check("open and close logged", len(opens) == 3 and len(closes) == 1 and opens[0][3] == "data/file"
              and closes[0].split()[2] == opens[0][2])
    run.check("left while open", kept is not None)
    run.end(left=2)

    closed = Run(checks, root, "logoff closes")
    closed.make("file")
    closed.opened("file")
    closed.client.logoff()
    closed.end(left=0)

    def never_issued(client):
        client.negotiate()
        client.login()
        tree = client.tree_connect("data")
        client.send_bytes(client.protect(client.build("READ", client.read_body(NO_HANDLE, 0, 1), tree=tree)[0],
                                         tree, "READ"))

    expect_violation(checks, "handle never given out", run.directory, never_issued, word="FileId")

    def alone_with_previous(client):
        client.negotiate()
        client.login()
        tree = client.tree_connect("data")
        client.send_bytes(client.protect(client.build("CLOSE", client.close_body(PREVIOUS), tree=tree)[0],
                                         tree, "CLOSE"))

    expect_violation(checks, "the previous handle outside a compound", run.directory, alone_with_previous, word="FileId")

    def small_write(client):
        client.negotiate()
        client.login()
        tree = client.tree_connect("data")
        body = client.write_body(NO_HANDLE, 0, bytes(131072))
        client.send_bytes(client.protect(client.build("WRITE", body, tree=tree)[0], tree, "WRITE"))

    expect_violation(checks, "charge too small for WRITE", run.directory, small_write, word="charge")


def test_names(checks, root):
    run = Run(checks, root, "names")
    client = run.client
    # Each pair: the name on the wire by the mapping table, and the local name.
    pairs = [("a\uf022b\uf025\uf029", "a:b?."), ("\u65e5\u672c\u8a9e\uf028", "\u65e5\u672c\u8a9e "),
             ("\uf020\uf021\uf023\uf024\uf026\uf027", "\"*<>\\|"), ("\uf001\uf01f", "\x01\x1f"),
             ("x\uf029y\uf028z", "x\uf029y\uf028z"), ("\U0001f600", "\U0001f600"), ("v\uf028\uf029", "v\uf028.")]
    for wire, local in pairs:
        file = run.opened(wire, ACCESS_WRITE, 2)
        client.close_handle(run.tree, file["id"])
        run.check("name %r on disk" % local, os.path.exists(run.path(local)))
    # A name that is no WTF-8 is left out of the listing.
    with open(os.path.join(os.fsencode(run.directory), b"bad\xff"), "wb"):
        pass
    entries, _ = client.listing(run.tree, "")
    listed = sorted(entry["name"] for entry in entries)
    expected = sorted([".", ".."] + [wire for wire, _ in pairs])
    # "v\uf028." is listed as the table writes it: the last dot becomes U+F029.
    run.check("listing names %a" % listed, listed == expected)
    run.end()


def test_listing(checks, root):
    run = Run(checks, root, "listing")
    client = run.client
    os.mkdir(run.path("many"))
    names = ["n%04d" % number for number in range(1000)]
    for name in names:
        run.make("many/" + name)
    run.make("many/n0007", b"1234567")
    os.mkdir(run.path("many", "n0008-folder"))
    entries, pages = client.listing(run.tree, "many", 4096)
    listed = [entry["name"] for entry in entries]
    run.check("dots first", listed[:2] == [".", ".."])
    run.check("all names once", sorted(listed[2:]) == sorted(names + ["n0008-folder"]))
    run.check("pages %d" % pages, pages > 20)
    by_name = {entry["name"]: entry for entry in entries}
    run.check("sizes and attributes", by_name["n0007"]["size"] == 7 and by_name["n0007"]["attributes"] == 0x20
              and by_name["n0008-folder"]["attributes"] == 0x10 and by_name["n0007"]["tag"] == 0
              and by_name["n0007"]["id"] == os.stat(run.path("many", "n0007")).st_ino)

    os.mkdir(run.path("empty"))
    folder = run.opened("empty", options=1)
    page = client.query_directory(run.tree, folder["id"], 1, 4096)
    run.check("empty folder", [entry["name"] for entry in page] == [".", ".."])
    run.check("no more", client.query_directory(run.tree, folder["id"], 0, 4096) is None)
    run.check("no more again", client.query_directory(run.tree, folder["id"], 0, 4096) is None)
    page = client.query_directory(run.tree, folder["id"], 1, 4096)
    run.check("restarted", page is not None and len(page) == 2)
    run.expect("pattern", "NOT_SUPPORTED", client.query_directory, run.tree, folder["id"], 1, 4096, "a*")
    run.expect("class 3", "INVALID_INFO_CLASS", client.query_directory, run.tree, folder["id"], 1, 4096, "*", 3)
    run.expect("page of 100", "BUFFER_OVERFLOW", client.query_directory, run.tree, folder["id"], 1, 100)
    client.close_handle(run.tree, folder["id"])
    run.end()

    run = Run(checks, root, "many", server={"many": {"big": 1000}})
    client = run.client
    entries, pages = client.listing(run.tree, "big", 4096)
    listed = [entry["name"] for entry in entries]
    run.check("virtual names", listed == [".", ".."] + ["f%06d" % number for number in range(1000)] and pages > 1)
    top, _ = client.listing(run.tree, "")
    run.check("virtual folder at the top", [entry["name"] for entry in top] == [".", "..", "big"]
              and top[2]["attributes"] == 0x10)
    file = run.opened("big\\f000005")
    run.check("virtual file", file["size"] == 0 and file["attributes"] == 0x20)
    run.expect("virtual file is empty", "END_OF_FILE", client.read, run.tree, file["id"], 0, 10)
    client.close_handle(run.tree, file["id"])
    run.refused("past the last", "big\\f001000", "OBJECT_NAME_NOT_FOUND")
    run.refused("virtual file to write", "big\\f000001", "ACCESS_DENIED", access=ACCESS_WRITE)
    run.refused("make inside", "big\\new", "ACCESS_DENIED", access=ACCESS_WRITE, disposition=2)
    run.refused("delete the virtual folder", "big", "ACCESS_DENIED", access=ACCESS_DELETE)
    run.end()

    run = Run(checks, root, "100000", server={"many": {"big": 100000}})
    start = time.monotonic()
    entries, _ = run.client.listing(run.tree, "big", 65536)
    elapsed = time.monotonic() - start
    run.check("100000 entries (%d)" % (len(entries) - 2), len(entries) == 100002)
    run.check("within 30 s (%.1f)" % elapsed, elapsed < 30)
    run.end()

    run = Run(checks, root, "reparse", server={"reparse": {"dir/doc": 0x80000013}})
    os.mkdir(run.path("dir"))
    run.make("dir/doc", b"d")
    file = run.opened("dir\\doc")
    run.check("reparse attributes", file["attributes"] == 0x420)
    run.check("reparse tag", struct.unpack("<II", run.client.query_info(run.tree, file["id"], 35)) == (0x420, 0x80000013))
    run.client.close_handle(run.tree, file["id"])
    entries, _ = run.client.listing(run.tree, "dir")
    run.check("reparse in a listing", entries[2]["tag"] == 0x80000013 and entries[2]["attributes"] == 0x420)
    run.end()


def look_parts(run, name, options=0x200000):
    client = run.client
    return [("CREATE", client.create_body(name, ACCESS_READ, 1, options)),
            ("QUERY_INFO", client.query_info_body(PREVIOUS, 18, 4096)),
            ("QUERY_INFO", client.query_info_body(PREVIOUS, 35, 4096)),
            ("CLOSE", client.close_body(PREVIOUS))]


def remove_parts(run, name, folder=False):
    client = run.client
    return [("CREATE", client.create_body(name, ACCESS_DELETE, 1, 0x200000 | (1 if folder else 0x40))),
            ("SET_INFO", client.set_info_body(PREVIOUS, 13, b"\x01")),
            ("CLOSE", client.close_body(PREVIOUS))]


def statuses(answers):
    return [header.status for header, _, _ in answers]


def test_compounds(checks, root):
    for label, server in (("compound signed", {}), ("compound sealed", {"encrypt_session": True}),
                          ("compound 302", {"dialect": 0x302}), ("compound shared", {"encrypt_share": True})):
        run = Run(checks, root, label, server=server)
        run.make("file", b"abc")
        answers = run.client.compound(run.tree, look_parts(run, "file"))
        run.check("look %s" % statuses(answers), statuses(answers) == [0, 0, 0, 0])
        run.check("one frame", run.client.frames == 1)
        run.check("credits only on the last", [header.credits for header, _, _ in answers[:3]] == [0, 0, 0]
                  and answers[3][0].credits > 0)
        created = parse_create(answers[0][1])
        run.check("look size", created["size"] == 3)
        answers = run.client.compound(run.tree, remove_parts(run, "file"))
        run.check("remove %s" % statuses(answers), statuses(answers) == [0, 0, 0])
        run.check("removed", not os.path.exists(run.path("file")))
        run.client.echo()
        run.end()

    run = Run(checks, root, "compound failures")
    client = run.client
    answers = client.compound(run.tree, look_parts(run, "nothing"))
    run.check("no file: %s" % statuses(answers), statuses(answers) == [STATUS["OBJECT_NAME_NOT_FOUND"]] * 4)
    os.mkdir(run.path("dir"))
    run.make("dir/inside")
    answers = client.compound(run.tree, remove_parts(run, "dir", folder=True))
    run.check("not empty: %s" % statuses(answers), statuses(answers) == [0, STATUS["DIRECTORY_NOT_EMPTY"], 0])
    run.check("folder kept", os.path.isdir(run.path("dir")))
    answers = client.compound(run.tree, [("ECHO", struct.pack("<HH", 4, 0)),
                                         ("CLOSE", client.close_body(PREVIOUS))])
    run.check("no handle before: %s" % statuses(answers), statuses(answers) == [0, STATUS["INVALID_PARAMETER"]])
    run.end()

    # The chain may also carry a failure to what follows it; the handle then stays open
    # until it is closed by itself.
    run = Run(checks, root, "chain-error", server={"faults": ["chain-error"]})
    client = run.client
    os.mkdir(run.path("dir"))
    run.make("dir/inside")
    answers = client.compound(run.tree, remove_parts(run, "dir", folder=True))
    run.check("status carried: %s" % statuses(answers),
              statuses(answers) == [0, STATUS["DIRECTORY_NOT_EMPTY"], STATUS["DIRECTORY_NOT_EMPTY"]])
    run.check("fault logged", "fault 1 chain-error" in run.instance.lines)
    client.close_handle(run.tree, parse_create(answers[0][1])["id"])
    run.end()

    def related_first(client):
        client.negotiate()
        client.login()
        message = client.build("ECHO", struct.pack("<HH", 4, 0), flags=4)[0]
        client.send_bytes(client.protect(message, 0, "ECHO"))

    expect_violation(checks, "first message related", root, related_first, word="related")

    def related_other_tree(client):
        client.negotiate()
        client.login()
        tree = client.tree_connect("data")
        body = client.create_body("", ACCESS_READ, 1, 1)
        first, _ = client.build("CREATE", body, tree)
        first += bytes((-len(first)) % 8)
        first = first[:20] + struct.pack("<I", len(first)) + first[24:]
        second, _ = client.build("CLOSE", client.close_body(PREVIOUS), tree + 1, flags=4)
        client.send_bytes(client.protect(first, tree, "CREATE") + client.protect(second, tree, "CLOSE"))

    expect_violation(checks, "related with another tree", root, related_other_tree, word="related")

    def related_with_handle(client):
        client.negotiate()
        client.login()
        tree = client.tree_connect("data")
        client.post_compound(tree, [("CREATE", client.create_body("", ACCESS_READ, 1, 1)),
                                    ("CLOSE", client.close_body(NO_HANDLE))])

    expect_violation(checks, "related with a handle", root, related_with_handle, word="FileId")


def test_cancel(checks, root):
    for label, server in (("stall", {}), ("stall sealed", {"encrypt_session": True})):
        run = Run(checks, root, label, server=dict(server, faults=["stall"]))
        client = run.client
        run.make("file", b"abc")
        handle = run.opened("file")
        message_id, _, sealed = client.post("READ", client.read_body(handle["id"], 0, 3), run.tree)
        frame = client.read_frame()
        if frame[:4] == b"\xfdSMB":
            _, frame = unseal(client.cipher, client.keys[2], frame)
        interim = Header.read(frame)
        run.check("interim answer", interim.status == STATUS["PENDING"] and interim.flags & FLAG_ASYNC)
        client.credit_count += interim.credits
        client.sock.settimeout(0.5)
        try:
            client.sock.recv(1, socket.MSG_PEEK)
            run.check("no final answer before CANCEL", False)
        except socket.timeout:
            run.check("no final answer before CANCEL", True)
        client.sock.settimeout(10)
        client.cancel(message_id, interim.async_id, run.tree)
        final, _, _ = client.receive("READ", message_id, sealed)
        run.check("cancelled", final.status == STATUS["CANCELLED"] and final.async_id == interim.async_id)
        client.cancel(message_id + 1000)
        client.echo()
        run.check("read after", client.read(run.tree, handle["id"], 0, 3) == b"abc")
        client.close_handle(run.tree, handle["id"])
        run.end()


def transceive(run, tree, file_id, data, limit, expect="SUCCESS"):
    """One FSCTL_PIPE_TRANSCEIVE; returns the output."""
    body = struct.pack("<HHI", 57, 0, 0x0011C017) + file_id
    body += struct.pack("<IIIIIIII", 120, len(data), 0, 0, 0, limit, 1, 0) + data
    charge = max(0, max(len(data), limit) - 1) // 65536 + 1
    _, reply, message = run.client.call("IOCTL", body, tree, STATUS[expect], charge=charge)
    if expect not in ("SUCCESS", "BUFFER_OVERFLOW"):
        return None
    offset, size = struct.unpack_from("<II", reply, 32)
    return message[offset:offset + size]


def test_pipe(checks, root):
    run = Run(checks, root, "pipe")
    client = run.client
    pipes = client.tree_connect("IPC$")
    handle = client.create(pipes, "echo", ACCESS_READ | ACCESS_WRITE, 1, 0)
    run.check("echoed", transceive(run, pipes, handle["id"], b"0123456789", 100) == b"0123456789")
    head = transceive(run, pipes, handle["id"], b"0123456789", 4, expect="BUFFER_OVERFLOW")
    _, reply, message = client.call("READ", client.read_body(handle["id"], 0, 100), pipes)
    start, size = struct.unpack_from("<BxI", reply, 2)
    run.check("cut and the rest read", head == b"0123" and message[start:start + size] == b"456789")
    client.close_handle(pipes, handle["id"])
    run.make("file", b"abc")
    file = run.opened("file", ACCESS_READ | ACCESS_WRITE)
    transceive(run, run.tree, file["id"], b"x", 10, expect="INVALID_DEVICE_REQUEST")
    run.check("no transaction on a file", True)
    client.close_handle(run.tree, file["id"])
    run.end()


def rpc_exchange(run, pipes, handle, request):
    """The fragments that answer request, read on until the last."""
    fragments = [transceive(run, pipes, handle, request, 65536)]
    while len(fragments[-1]) > 3 and not fragments[-1][3] & 2:
        fragments.append(run.client.read(pipes, handle, 0, 65536))
    return fragments


def rpc_open(checks, root, name, server):
    """A run with the srvsvc pipe open and bound; returns it, the tree, the handle and the bind's answer."""
    run = Run(checks, root, name, server=server)
    pipes = run.client.tree_connect("IPC$")
    handle = run.client.create(pipes, "srvsvc", ACCESS_READ | ACCESS_WRITE, 1, 0)["id"]
    ack = rpc_exchange(run, pipes, handle, RPC_BIND)
    return run, pipes, handle, ack


def rpc_done(run, pipes, handle):
    run.client.close_handle(pipes, handle)
    run.end()


def test_rpc(checks, root):
    """The srvsvc pipe and its faults."""
    listed = {"share_info": [("hidden$", 0x80000000, None)], "rpc_fragment": 40}
    run, pipes, handle, ack = rpc_open(checks, root, "rpc", listed)
    run.check("bind_ack", len(ack) == 1 and ack[0][2] == 12 and len(ack[0]) == 68)
    fragments = rpc_exchange(run, pipes, handle, RPC_ENUM)
    stub = b"".join(fragment[24:] for fragment in fragments)
    run.check("several responses", len(fragments) > 1 and all(f[2] == 2 for f in fragments))
    run.check("three shares", struct.unpack_from("<II", stub, 12)[0] == 3
              and "hidden$".encode("utf-16-le") in stub)
    run.check("success", struct.unpack_from("<I", stub, len(stub) - 4)[0] == 0)
    count = len(fragments)
    rpc_done(run, pipes, handle)

    run, pipes, handle, ack = rpc_open(checks, root, "rpc-nak", {"faults": ["rpc-nak"]})
    run.check("nak", len(ack) == 1 and ack[0][2] == 13)
    rpc_done(run, pipes, handle)

    for fault in ("rpc-fault", "rpc-status", "rpc-length"):
        run, pipes, handle, ack = rpc_open(checks, root, fault, {"faults": [fault]})
        fragments = rpc_exchange(run, pipes, handle, RPC_ENUM)
        stub = b"".join(fragment[24:] for fragment in fragments)
        if fault == "rpc-fault":
            run.check("fault", fragments[0][2] == 3 and struct.unpack_from("<I", stub, 0)[0] == 5)
        elif fault == "rpc-status":
            run.check("refused", struct.unpack_from("<I", stub, len(stub) - 4)[0] == 5)
        else:
            run.check("one more", struct.unpack_from("<I", stub, 12)[0] == 3
                      and struct.unpack_from("<I", stub, 20)[0] == 2)
        rpc_done(run, pipes, handle)

    server = {"share_info": [("hidden$", 0x80000000, None)], "rpc_fragment": 40, "faults": ["rpc-cut"]}
    run, pipes, handle, _ = rpc_open(checks, root, "rpc-cut", server)
    first = transceive(run, pipes, handle, RPC_ENUM, 65536)
    run.check("first fragment", first[3] == 1)
    for _ in range(count - 2):
        run.client.read(pipes, handle, 0, 65536)
    try:
        run.client.call("READ", run.client.read_body(handle, 0, 65536), pipes, STATUS_PIPE_DISCONNECTED)
        run.check("broken pipe", True)
    except ClientError as error:
        run.check("broken pipe: %s" % error, False)
    rpc_done(run, pipes, handle)


def test_file_faults(checks, root):
    """The faults on files, seen on the client's side; returns the ones tried."""
    run = Run(checks, root, "short-read", server={"faults": ["short-read"]})
    run.make("file", b"abcdefgh")
    handle = run.opened("file")
    run.check("half", run.client.read(run.tree, handle["id"], 0, 8) == b"abcd")
    run.client.close_handle(run.tree, handle["id"])
    run.end()

    run = Run(checks, root, "split-compound", server={"faults": ["split-compound"]})
    run.make("file", b"abc")
    answers = run.client.compound(run.tree, look_parts(run, "file"))
    run.check("frames %d" % run.client.frames, run.client.frames == 4 and statuses(answers) == [0, 0, 0, 0])
    run.end()

    def listing_action(client):
        client.negotiate()
        client.login()
        client.listing(client.tree_connect("data"), "")

    attempt(checks, "fault bad-entry", root, "entry", server={"faults": ["bad-entry"]}, action=listing_action)

    def long_read(client):
        client.negotiate()
        client.login()
        tree = client.tree_connect("data")
        handle = client.create(tree, "long", ACCESS_READ | ACCESS_WRITE, 3)
        client.write(tree, handle["id"], 0, b"abcdefgh")
        client.read(tree, handle["id"], 0, 4)

    attempt(checks, "fault long-read", root, "long-read", server={"faults": ["long-read"]}, action=long_read)
    attempt(checks, "fault long-write", root, "long-write", server={"faults": ["long-write"]}, action=long_read)


def second_client(run):
    """Another client of the run's server, logged in on the share: (client, tree)."""
    other = Client(run.instance.port)
    other.negotiate()
    other.login()
    return other, other.tree_connect("data")


def open_shared(client, tree, name, access, share_access, options=0, expect=0):
    """An open that lets others only share_access, which the client's create does not ask."""
    body = bytearray(client.create_body(name, access, 1, options))
    struct.pack_into("<I", body, 32, share_access)
    _, reply, _ = client.call("CREATE", bytes(body), tree, expect)
    return None if expect else parse_create(reply)


def shared_refused(run, label, client, tree, name, access, share_access=7, options=0):
    try:
        open_shared(client, tree, name, access, share_access, options, expect=STATUS["SHARING_VIOLATION"])
        run.check(label, True)
    except ClientError as error:
        run.check("%s: %s" % (label, error), False)


def names_of(client, tree, folder=""):
    entries, _ = client.listing(tree, folder)
    return [entry["name"] for entry in entries]


def name_of(client, tree, handle):
    return client.query_info(tree, handle["id"], 18)[100:].decode("utf-16-le")


def test_delete_pending(checks, root):
    """A mark to remove is seen by every connection, and the last CLOSE removes."""
    run = Run(checks, root, "delete pending")
    client = run.client
    other, tree = second_client(run)
    run.make("file", b"abc")
    held = other.create(tree, "file")
    answers = client.compound(run.tree, remove_parts(run, "file"))
    run.check("remove %s" % statuses(answers), statuses(answers) == [0, 0, 0])
    run.check("name stays", os.path.exists(run.path("file")))
    run.refused("open a marked file", "file", "DELETE_PENDING")
    run.refused("open attributes of a marked file", "file", "DELETE_PENDING", access=0x00100080)
    run.refused("make a marked name", "file", "OBJECT_NAME_COLLISION", access=ACCESS_WRITE, disposition=2)
    run.check("still listed", "file" in names_of(client, run.tree))
    run.check("delete pending answered", other.query_info(tree, held["id"], 18)[60] == 1)
    other.close_handle(tree, held["id"])
    run.check("removed by the last CLOSE", not os.path.exists(run.path("file")))

    # A mark taken back removes nothing.
    run.make("kept", b"k")
    handle = run.opened("kept", ACCESS_DELETE)
    client.set_info(run.tree, handle["id"], 13, b"\x01")
    client.set_info(run.tree, handle["id"], 13, b"\x00")
    client.close_handle(run.tree, handle["id"])
    run.check("mark taken back", os.path.exists(run.path("kept")))

    # The last CLOSE cannot remove: it says so, and the file stays.
    os.mkdir(run.path("p"))
    run.make("p/h", b"h")
    held = other.create(tree, "p\\h")
    answers = client.compound(run.tree, remove_parts(run, "p\\h"))
    run.check("marked %s" % statuses(answers), statuses(answers) == [0, 0, 0])
    os.chmod(run.path("p"), 0o555)
    run.expect("close in a read only folder", "ACCESS_DENIED", other.close_handle, tree, held["id"])
    run.check("file kept", os.path.exists(run.path("p", "h")))
    answers = client.compound(run.tree, look_parts(run, "p\\h"))
    run.check("seen again %s" % statuses(answers), statuses(answers) == [0, 0, 0, 0])
    run.refused("remove in a read only folder", "p\\h", "ACCESS_DENIED", access=ACCESS_DELETE)
    os.chmod(run.path("p"), 0o755)

    # A folder that gets a file while it is marked stays.
    os.mkdir(run.path("q"))
    folder = open_shared(other, tree, "q", ACCESS_READ, 7, options=1)
    answers = client.compound(run.tree, remove_parts(run, "q", folder=True))
    run.check("empty folder marked %s" % statuses(answers), statuses(answers) == [0, 0, 0])
    made = other.create(tree, "q\\x", ACCESS_WRITE, 2)
    other.close_handle(tree, made["id"])
    run.expect("close of a folder with a file", "DIRECTORY_NOT_EMPTY", other.close_handle, tree, folder["id"])
    run.check("folder and file kept", os.path.exists(run.path("q", "x")))

    # A connection that ends closes its handles, and the last one removes.
    run.make("gone", b"g")
    other.create(tree, "gone")
    answers = client.compound(run.tree, remove_parts(run, "gone"))
    run.check("gone marked %s" % statuses(answers), statuses(answers) == [0, 0, 0])
    other.logoff()
    other.close()
    run.check("removed at LOGOFF", not os.path.exists(run.path("gone")))
    run.end()


def test_sharing(checks, root):
    """ShareAccess: an open that asks what another does not let others have is refused."""
    run = Run(checks, root, "sharing")
    client = run.client
    other, tree = second_client(run)
    run.make("file", b"abc")

    held = open_shared(other, tree, "file", ACCESS_READ | ACCESS_WRITE, 1)
    reader = run.opened("file")
    client.close_handle(run.tree, reader["id"])
    shared_refused(run, "write while others may only read", client, run.tree, "file", ACCESS_WRITE)
    shared_refused(run, "remove while others may only read", client, run.tree, "file", ACCESS_DELETE)
    times = run.opened("file", 0x00100100)
    client.close_handle(run.tree, times["id"])
    other.close_handle(tree, held["id"])
    writer = run.opened("file", ACCESS_WRITE)
    shared_refused(run, "share no write while another writes", other, tree, "file", ACCESS_READ, share_access=1)
    client.close_handle(run.tree, writer["id"])

    held = open_shared(other, tree, "file", ACCESS_READ, 0)
    shared_refused(run, "read while others share nothing", client, run.tree, "file", ACCESS_READ)
    looked = run.opened("file", 0x00100080)
    client.close_handle(run.tree, looked["id"])
    other.close_handle(tree, held["id"])
    again = run.opened("file", ACCESS_WRITE | ACCESS_DELETE)
    client.close_handle(run.tree, again["id"])

    os.mkdir(run.path("dir"))
    held = open_shared(other, tree, "dir", ACCESS_READ, 1, options=1)
    shared_refused(run, "remove a folder held without delete", client, run.tree, "dir", ACCESS_DELETE, options=1)
    other.close_handle(tree, held["id"])
    other.close()
    run.end()


def test_renames(checks, root):
    """What a rename replaces, and what an open keeps it from."""
    run = Run(checks, root, "renames")
    client = run.client
    other, tree = second_client(run)
    run.make("source", b"s")
    run.make("target", b"t")
    handle = run.opened("source", ACCESS_DELETE)
    held = other.create(tree, "target")
    run.expect("replace an open file", "ACCESS_DENIED", client.rename, run.tree, handle["id"], "target", 1)
    run.check("both unchanged", run.content("source") == b"s" and run.content("target") == b"t")
    other.close_handle(tree, held["id"])
    client.rename(run.tree, handle["id"], "target", replace=1)
    run.check("replaced once closed", run.content("target") == b"s")
    client.close_handle(run.tree, handle["id"])

    os.mkdir(run.path("full"))
    run.make("full/in", b"i")
    os.mkdir(run.path("empty"))
    folder = run.opened("full", ACCESS_DELETE, options=1)
    client.rename(run.tree, folder["id"], "empty", replace=1)
    run.check("folder over an empty folder", run.content("empty/in") == b"i" and not os.path.exists(run.path("full")))
    client.close_handle(run.tree, folder["id"])
    os.mkdir(run.path("y"))
    run.make("y/y", b"y")
    folder = run.opened("y", ACCESS_DELETE, options=1)
    run.expect("folder over a folder with a file", "DIRECTORY_NOT_EMPTY", client.rename, run.tree, folder["id"],
               "empty", 1)
    run.expect("folder over a file", "OBJECT_NAME_COLLISION", client.rename, run.tree, folder["id"], "target", 1)
    run.expect("folder into itself", "SHARING_VIOLATION", client.rename, run.tree, folder["id"], "y\\sub")
    inside = other.create(tree, "y\\y")
    run.expect("folder with an open file", "ACCESS_DENIED", client.rename, run.tree, folder["id"], "moved")
    other.close_handle(tree, inside["id"])

    # The folder itself may be open elsewhere, and that handle follows the name.
    seen = open_shared(other, tree, "y", ACCESS_READ, 7, options=1)
    client.rename(run.tree, folder["id"], "moved")
    run.check("folder renamed", os.path.exists(run.path("moved", "y")))
    run.check("other name follows", name_of(other, tree, seen) == "\\moved")
    other.close_handle(tree, seen["id"])
    client.close_handle(run.tree, folder["id"])
    handle = run.opened("target", ACCESS_DELETE)
    run.expect("file over a folder", "OBJECT_NAME_COLLISION", client.rename, run.tree, handle["id"], "moved", 1)
    seen = other.create(tree, "target")
    client.rename(run.tree, handle["id"], "renamed")
    run.check("source held by another", run.content("renamed") == b"s" and name_of(other, tree, seen) == "\\renamed")
    other.close_handle(tree, seen["id"])
    client.close_handle(run.tree, handle["id"])
    other.close()
    run.end()


def test_follows_links(checks, root):
    """A listing that follows links shows what they lead to; a look still shows the link."""
    run = Run(checks, root, "follow links", server={"list_follows_links": True})
    client = run.client
    outside = tempfile.mkdtemp(prefix="outside-", dir=root)
    run.make("file", b"hello")
    os.mkdir(run.path("dir"))
    for target, link in (("file", "link"), ("dir", "linkdir"), ("nothing", "dead"), (outside, "out")):
        os.symlink(target, run.path(link))
    entries, _ = client.listing(run.tree, "")
    listed = {entry["name"]: entry for entry in entries}
    run.check("listed %a" % sorted(listed), sorted(listed) == [".", "..", "dir", "file", "link", "linkdir"])
    run.check("file link", listed["link"]["attributes"] == 0x20 and listed["link"]["tag"] == 0
              and listed["link"]["size"] == 5 and listed["link"]["id"] == listed["file"]["id"])
    run.check("folder link", listed["linkdir"]["attributes"] == 0x10 and listed["linkdir"]["id"] == listed["dir"]["id"])
    link = run.opened("link", options=0x200000)
    run.check("look sees the link", link["attributes"] & 0x400)
    client.close_handle(run.tree, link["id"])
    run.end()


def test_lenient_faults(checks, root):
    """The faults that answer as a server in trouble does."""
    run = Run(checks, root, "close-refused", server={"faults": ["close-refused@REMOVE"]})
    run.make("file", b"abc")
    answers = run.client.compound(run.tree, remove_parts(run, "file"))
    run.check("refused %s" % statuses(answers), statuses(answers) == [0, 0, STATUS["ACCESS_DENIED"]])
    run.check("file kept", os.path.exists(run.path("file")))
    answers = run.client.compound(run.tree, remove_parts(run, "file"))
    run.check("again %s" % statuses(answers), statuses(answers) == [0, 0, 0])
    run.check("removed the second time", not os.path.exists(run.path("file")))
    run.end()

    run = Run(checks, root, "partial-write", server={"faults": ["partial-write"]})
    handle = run.opened("new", ACCESS_WRITE, 2)
    run.expect("partial write", "DISK_FULL", run.client.write, run.tree, handle["id"], 0, b"abcdefgh")
    run.check("the first quarter written", run.content("new") == b"ab")
    run.check("the next write is whole", run.client.write(run.tree, handle["id"], 0, b"xyz") == 3)
    run.client.close_handle(run.tree, handle["id"])
    run.end()

    run = Run(checks, root, "short-write", server={"faults": ["short-write"]})
    handle = run.opened("new", ACCESS_WRITE, 2)
    run.check("half taken", run.client.write(run.tree, handle["id"], 0, b"abcdefgh") == 4)
    run.check("the first half written", run.content("new") == b"abcd")
    run.check("the next write is whole", run.client.write(run.tree, handle["id"], 4, b"efgh") == 4)
    run.client.close_handle(run.tree, handle["id"])
    run.end()

    run = Run(checks, root, "lost-name", server={"faults": ["lost-name:2"]})
    run.make("file", b"abc")
    for attempt_number, status in enumerate(("SUCCESS", "OBJECT_NAME_NOT_FOUND", "SUCCESS"), 1):
        if status == "SUCCESS":
            run.client.close_handle(run.tree, run.opened("file")["id"])
        else:
            run.refused("open %d" % attempt_number, "file", status)
    run.check("fault logged", "fault 1 lost-name" in run.instance.lines)
    run.end()


def test_files(checks, root):
    """All the groups of file checks, each in folders of its own under root."""
    root = tempfile.mkdtemp(prefix="files-", dir=root)
    for group in (test_content, test_refusals, test_changes, test_handles, test_names, test_listing,
                  test_compounds, test_pipe, test_rpc, test_cancel, test_file_faults,
                  test_delete_pending, test_sharing, test_renames, test_follows_links, test_lenient_faults):
        guarded(checks, group.__name__, group, checks, root)
    return {"short-read", "split-compound", "bad-entry", "long-read", "long-write", "stall", "chain-error",
            "rpc-nak", "rpc-fault", "rpc-status", "rpc-length", "rpc-cut",
            "close-refused", "partial-write", "short-write", "lost-name"}
