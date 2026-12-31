# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""The files of the fake SMB server: names, handles and the commands that
work on them, over the directory of a share."""

import errno
import os
import stat
import struct

import smb_fake_rpc
from smb_fake_wire import from_utf16, need, payload_slice, STATUS, utf16

# The FileId that stands for the handle of the request before, in a compound.
PREVIOUS = b"\xff" * 16

# Where each request body names a handle.
FID_OFFSETS = {"CLOSE": 8, "FLUSH": 8, "IOCTL": 8, "QUERY_DIRECTORY": 8, "READ": 16, "WRITE": 16,
               "SET_INFO": 16, "QUERY_INFO": 24}

# The characters a name may not have on the server, written in the private use
# area as Services for Macintosh does; a space or a dot that ends a part too.
LOCAL_TO_WIRE = {code: 0xF000 + code for code in range(1, 32)}
LOCAL_TO_WIRE.update({ord(character): 0xF020 + index for index, character in enumerate('"*:<>?\\|')})
WIRE_TO_LOCAL = {wire: local for local, wire in LOCAL_TO_WIRE.items()}

FILETIME_OF_1970 = 116444736000000000

ATTRIBUTE_READONLY = 0x01
ATTRIBUTE_DIRECTORY = 0x10
ATTRIBUTE_ARCHIVE = 0x20
ATTRIBUTE_REPARSE = 0x400
TAG_SYMLINK = 0xA000000C

# The rights of DesiredAccess.
READ_DATA = 0x0001
WRITE_DATA = 0x0002
APPEND_DATA = 0x0004
WRITE_EA = 0x0010
WRITE_ATTRIBUTES = 0x0100
DELETE = 0x00010000
MAXIMUM_ALLOWED = 0x02000000
GENERIC_ALL = 0x10000000
GENERIC_WRITE = 0x40000000
GENERIC_READ = 0x80000000
CHANGING = WRITE_DATA | APPEND_DATA | WRITE_EA | WRITE_ATTRIBUTES | DELETE
EXECUTE = 0x0020

# The rights that ShareAccess guards, each with the bit that lets others have it
# (MS-FSA 2.1.4.10); an open with none of them is in no one's way.
SHARED_RIGHTS = ((READ_DATA | EXECUTE, 0x1), (WRITE_DATA | APPEND_DATA, 0x2), (DELETE, 0x4))
GUARDED = READ_DATA | EXECUTE | WRITE_DATA | APPEND_DATA | DELETE

OPTION_DIRECTORY = 0x00000001
OPTION_NON_DIRECTORY = 0x00000040
OPTION_REPARSE_POINT = 0x00200000

# The pipes of IPC$: in "echo" what is written into a transaction comes out
# again, and "srvsvc" lists the shares.
PIPE_NAMES = ("echo", "srvsvc")
STATUS_PIPE_DISCONNECTED = 0xC00000B0
ATTRIBUTE_NORMAL = 0x80


class Refused(Exception):
    """A request that is answered with an error status."""

    def __init__(self, status):
        Exception.__init__(self, status)
        self.status = STATUS[status] if isinstance(status, str) else status


def status_of(error):
    """The status for what the operating system refused."""
    names = {errno.ENOENT: "OBJECT_NAME_NOT_FOUND", errno.EEXIST: "OBJECT_NAME_COLLISION",
             errno.EISDIR: "FILE_IS_A_DIRECTORY", errno.ENOTDIR: "NOT_A_DIRECTORY",
             errno.ENOTEMPTY: "DIRECTORY_NOT_EMPTY", errno.EACCES: "ACCESS_DENIED",
             errno.EPERM: "ACCESS_DENIED", errno.ENOSPC: "DISK_FULL"}
    if error.errno in names:
        return STATUS[names[error.errno]]
    return 0xC0000185


# ---------------------------------------------------------------- names

def local_part(part):
    """One part of a path as the client sent it, as the name on the disk."""
    local = part.translate(WIRE_TO_LOCAL)
    if part.endswith("\uf028"):
        local = local[:-1] + " "
    elif part.endswith("\uf029"):
        local = local[:-1] + "."
    return local


def wire_part(local):
    """A name on the disk as it is written to the client."""
    if local in (".", ".."):
        return local
    wire = local.translate(LOCAL_TO_WIRE)
    if wire.endswith(" "):
        wire = wire[:-1] + "\uf028"
    elif wire.endswith("."):
        wire = wire[:-1] + "\uf029"
    return wire


def parse_path(name):
    """The local parts of a path relative to the top of a share."""
    if not name:
        return []
    parts = []
    for part in name.split("\\"):
        local = local_part(part)
        if local in ("", ".", "..") or "/" in local or "\0" in local:
            raise Refused("OBJECT_NAME_INVALID")
        parts.append(local)
    return parts


def encode_name(local):
    return local.encode("utf-8", "surrogatepass")


def decode_name(raw):
    """A name of the disk as text, or None when it is not WTF-8."""
    try:
        text = raw.decode("utf-8", "surrogatepass")
    except UnicodeDecodeError:
        return None
    again = text.encode("utf-16-le", "surrogatepass").decode("utf-16-le", "surrogatepass")
    if encode_name(again) != raw:
        return None
    return text


def printable(text):
    return "".join(c if c.isprintable() else "\\u%04x" % ord(c) for c in text)


def filetime(nanoseconds):
    return nanoseconds // 100 + FILETIME_OF_1970


# ---------------------------------------------------------------- handles

class Node:
    """What a path names: its attributes, times, sizes and number."""

    def __init__(self, attributes, tag, created, accessed, written, allocation, size, number):
        self.attributes = attributes
        self.tag = tag
        self.created = created
        self.accessed = accessed
        self.written = written
        self.changed = created
        self.allocation = allocation
        self.size = size
        self.number = number

    def times(self):
        return (self.created, self.accessed, self.written, self.changed)

    @property
    def directory(self):
        return bool(self.attributes & ATTRIBUTE_DIRECTORY)


class Handle:
    """One open file or folder of a session."""

    def __init__(self, file_id, tree, share, parts, access, share_access=7):
        self.file_id = file_id
        self.tree = tree
        self.share = share
        self.parts = parts
        self.access = access
        self.share_access = share_access
        # The file or folder of the disk the handle holds (share, device, inode),
        # by which the handles of every connection and a mark to remove find it.
        self.key = None
        self.directory = False
        self.virtual = False
        self.pipe = False
        # What a pipe holds for the next reads: the rest of the message being
        # read, then the messages after it, and whether it ends broken.
        self.rest = b""
        self.messages = []
        self.cut = False
        # Whether the srvsvc interface of this pipe was bound.
        self.bound = False
        self.fd = None
        self.names = None
        self.position = 0

    @property
    def number(self):
        return struct.unpack_from("<Q", self.file_id, 0)[0]


def key_of(share, info):
    """What names the file or folder of the disk that info describes."""
    return share, info.st_dev, info.st_ino


def denied_by(access, share_access):
    """Whether an open that lets others only share_access keeps out access."""
    return any(access & rights and not share_access & bit for rights, bit in SHARED_RIGHTS)


class FileCommands:
    """The commands on files of one connection."""

    # -------------------------------------------------------- paths

    def is_virtual(self, parts):
        return bool(parts) and parts[0] in self.options.many

    def full_path(self, share, parts):
        root = os.fsencode(self.options.shares[share])
        return os.path.join(root, *[encode_name(part) for part in parts]) if parts else root

    def resolve(self, share, parts):
        """The path on the disk and its lstat (None when only the last part is absent);
        no symbolic link is followed on the way."""
        path = os.fsencode(self.options.shares[share])
        if not parts:
            return path, os.stat(path)
        for index, part in enumerate(parts):
            path = os.path.join(path, encode_name(part))
            last = index == len(parts) - 1
            try:
                info = os.lstat(path)
            except FileNotFoundError:
                if last:
                    return path, None
                raise Refused("OBJECT_PATH_NOT_FOUND")
            if not last:
                if stat.S_ISLNK(info.st_mode):
                    raise Refused("STOPPED_ON_SYMLINK")
                if not stat.S_ISDIR(info.st_mode):
                    raise Refused("NOT_A_DIRECTORY")
        return path, info

    def node_of(self, info, parts):
        """The Node of a real file, with the reparse point the arguments ask for."""
        attributes = ATTRIBUTE_DIRECTORY if stat.S_ISDIR(info.st_mode) else ATTRIBUTE_ARCHIVE
        tag = 0
        if stat.S_ISLNK(info.st_mode):
            attributes |= ATTRIBUTE_REPARSE
            tag = TAG_SYMLINK
        if not info.st_mode & 0o222:
            attributes |= ATTRIBUTE_READONLY
        asked = self.options.reparse.get("/".join(parts))
        if asked is not None:
            attributes |= ATTRIBUTE_REPARSE
            tag = asked
        size = 0 if stat.S_ISDIR(info.st_mode) else info.st_size
        return Node(attributes, tag, filetime(info.st_ctime_ns), filetime(info.st_atime_ns),
                    filetime(info.st_mtime_ns), info.st_blocks * 512, size, info.st_ino)

    def virtual_node(self, parts):
        """The Node of the folder of --many or one of its files, or None."""
        count = self.options.many[parts[0]]
        now = self.server.started
        base = 0xF000000000000000
        if len(parts) == 1:
            return Node(ATTRIBUTE_DIRECTORY, 0, now, now, now, 0, 0, base)
        name = parts[1]
        if (len(parts) != 2 or len(name) != 7 or name[0] != "f" or not name[1:].isascii() or not name[1:].isdigit()
                or int(name[1:]) >= count):
            return None
        return Node(ATTRIBUTE_ARCHIVE, 0, now, now, now, 0, 0, base + 1 + int(name[1:]))

    def node_at(self, share, parts):
        """The Node a path names now, or None."""
        if self.is_virtual(parts):
            return self.virtual_node(parts)
        try:
            _, info = self.resolve(share, parts)
        except (Refused, OSError):
            return None
        return None if info is None else self.node_of(info, parts)

    def followed_node(self, share, parts):
        """The Node a symbolic link leads to, or None when it leads nowhere or out
        of the share, as a listing that follows links shows it."""
        root = os.path.realpath(os.fsencode(self.options.shares[share]))
        target = os.path.realpath(self.full_path(share, parts))
        if target != root and not target.startswith(root + b"/"):
            return None
        try:
            info = os.stat(target)
        except OSError:
            return None
        return self.node_of(info, parts)

    def handle_node(self, handle):
        node = self.node_at(handle.share, handle.parts)
        if node is None:
            raise Refused("OBJECT_NAME_NOT_FOUND")
        return node

    # -------------------------------------------------------- handles

    def find_handle(self, request, session):
        offset = FID_OFFSETS[request.name]
        file_id = request.body[offset:offset + 16]
        if request.related and file_id == PREVIOUS:
            file_id = self.chain.file_id
            if file_id is None:
                raise Refused("INVALID_PARAMETER")
        handle = session.handles.get(file_id)
        if handle is None:
            need(file_id in self.server.issued, "unknown FileId")
            raise Refused("FILE_CLOSED")
        if handle.tree != request.header.tree:
            raise Refused("FILE_CLOSED")
        if self.chain is not None:
            self.chain.file_id = file_id
        return handle

    def release_handle(self, session, handle):
        """Closes a handle.  The last one of a marked file or folder removes it;
        returns the status when it cannot, and it stays."""
        del session.handles[handle.file_id]
        if handle.fd is not None:
            os.close(handle.fd)
            handle.fd = None
        if handle.key is None:
            return None
        others = self.server.opens.get(handle.key, [])
        if handle in others:
            others.remove(handle)
        if others:
            return None
        self.server.opens.pop(handle.key, None)
        if handle.key not in self.server.pending:
            return None
        self.server.pending.discard(handle.key)
        if self.server.faults.hit("close-refused", "REMOVE", self.log, self.number):
            return STATUS["ACCESS_DENIED"]
        return self.remove_marked(handle)

    def remove_marked(self, handle):
        """Removes the file or folder a mark was left on; the status on failure."""
        path = self.full_path(handle.share, handle.parts)
        try:
            info = os.lstat(path)
            if key_of(handle.share, info) != handle.key:
                return None
            if stat.S_ISDIR(info.st_mode):
                os.rmdir(path)
            else:
                os.unlink(path)
        except OSError as error:
            return status_of(error)
        return None

    def release_handles(self, session, tree=None):
        for handle in list(session.handles.values()):
            if tree is None or handle.tree == tree:
                self.release_handle(session, handle)

    # -------------------------------------------------------- CREATE, CLOSE

    def do_CREATE(self, request, session):
        body = request.body
        access = struct.unpack_from("<I", body, 24)[0]
        share_access = struct.unpack_from("<I", body, 32)[0]
        disposition, options = struct.unpack_from("<II", body, 36)
        offset, size = struct.unpack_from("<HH", body, 44)
        name = from_utf16(payload_slice(request.message, offset, size, 120, "CREATE name"), "CREATE name")
        share = session.trees[request.header.tree].share
        if share.upper() == "IPC$":
            if name not in PIPE_NAMES or options & OPTION_DIRECTORY:
                raise Refused("OBJECT_NAME_NOT_FOUND")
        parts = parse_path(name)
        if disposition not in (1, 2, 3):
            raise Refused("NOT_SUPPORTED")
        if options & OPTION_DIRECTORY and options & OPTION_NON_DIRECTORY:
            raise Refused("INVALID_PARAMETER")
        if access & (GENERIC_ALL | MAXIMUM_ALLOWED):
            access |= 0x001F01FF
        if access & GENERIC_WRITE:
            access |= WRITE_DATA | APPEND_DATA | WRITE_EA | WRITE_ATTRIBUTES
        if access & GENERIC_READ:
            access |= READ_DATA

        number = len(self.server.issued) + 1
        file_id = struct.pack("<Q", number) + self.server.random_bytes(8)
        handle = Handle(file_id, request.header.tree, share, parts, access, share_access)
        if share.upper() == "IPC$":
            handle.pipe = True
            action, node = 1, Node(ATTRIBUTE_NORMAL, 0, 0, 0, 0, 0, 0, 0)
        elif self.is_virtual(parts):
            action, node = self.open_virtual(handle, disposition, options)
        else:
            action, node = self.open_real(handle, disposition, options)

        self.server.issued.add(file_id)
        session.handles[file_id] = handle
        if self.chain is not None:
            self.chain.file_id = file_id
        self.log("open %d %d %s" % (self.number, handle.number, printable("/".join([share] + parts))))
        reply = struct.pack("<HBBIQQQQQQII16sII", 89, 0, 0, action, *node.times(), node.allocation, node.size,
                            node.attributes, 0, file_id, 0, 0)
        return STATUS["SUCCESS"], reply

    def open_virtual(self, handle, disposition, options):
        if handle.access & CHANGING:
            raise Refused("ACCESS_DENIED")
        node = self.virtual_node(handle.parts)
        if node is None:
            if disposition != 1:
                raise Refused("ACCESS_DENIED")
            raise Refused("OBJECT_NAME_NOT_FOUND")
        if disposition == 2:
            raise Refused("OBJECT_NAME_COLLISION")
        self.check_kind(node.directory, options)
        handle.virtual = True
        handle.directory = node.directory
        return 1, node

    def check_kind(self, directory, options):
        if directory and options & OPTION_NON_DIRECTORY:
            raise Refused("FILE_IS_A_DIRECTORY")
        if not directory and options & OPTION_DIRECTORY:
            raise Refused("NOT_A_DIRECTORY")

    def open_real(self, handle, disposition, options):
        path, info = self.resolve(handle.share, handle.parts)
        writing = handle.access & (WRITE_DATA | APPEND_DATA)
        action = 1
        if info is None:
            if disposition == 1:
                raise Refused("OBJECT_NAME_NOT_FOUND")
            action = 2
            if options & OPTION_DIRECTORY:
                os.mkdir(path, 0o755)
            else:
                os.close(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644))
            info = os.lstat(path)
        else:
            self.check_present(handle, info, disposition)
        link = stat.S_ISLNK(info.st_mode)
        if link and not options & OPTION_REPARSE_POINT:
            raise Refused("STOPPED_ON_SYMLINK")
        directory = stat.S_ISDIR(info.st_mode)
        self.check_kind(directory, options)
        # A name in a folder the account may not write is not given the right to remove it.
        if handle.access & DELETE and handle.parts and not os.access(os.path.dirname(path), os.W_OK):
            raise Refused("ACCESS_DENIED")
        self.check_sharing(handle, key_of(handle.share, info))
        if stat.S_ISREG(info.st_mode):
            if writing and action == 1 and not info.st_mode & 0o222:
                raise Refused("ACCESS_DENIED")
            handle.fd = os.open(path, (os.O_RDWR if writing else os.O_RDONLY) | os.O_NOFOLLOW)
        elif not directory and not link:
            raise Refused("ACCESS_DENIED")
        handle.directory = directory
        handle.key = key_of(handle.share, info)
        self.server.opens.setdefault(handle.key, []).append(handle)
        return action, self.node_of(info, handle.parts)

    def check_present(self, handle, info, disposition):
        """What refuses a CREATE of a name that is there: a mark to remove it, the
        fault that loses the name once, and a CREATE that asks for a new one."""
        if disposition == 2:
            raise Refused("OBJECT_NAME_COLLISION")
        if key_of(handle.share, info) in self.server.pending:
            raise Refused("DELETE_PENDING")
        if self.server.faults.hit("lost-name", "CREATE", self.log, self.number):
            raise Refused("OBJECT_NAME_NOT_FOUND")

    def check_sharing(self, handle, key):
        """Refuses an open that conflicts with what another handle on the same file
        or folder asked or lets others have."""
        if not handle.access & GUARDED:
            return
        for other in self.server.opens.get(key, []):
            if other.access & GUARDED and (denied_by(handle.access, other.share_access)
                                           or denied_by(other.access, handle.share_access)):
                raise Refused("SHARING_VIOLATION")

    def do_CLOSE(self, request, session):
        flags = struct.unpack_from("<H", request.body, 2)[0] & 1
        handle = self.find_handle(request, session)
        node = self.node_at(handle.share, handle.parts) if flags and not handle.pipe else None
        refused = self.release_handle(session, handle)
        self.log("close %d %d" % (self.number, handle.number))
        if refused is not None:
            raise Refused(refused)
        if node is None:
            return STATUS["SUCCESS"], struct.pack("<HHIQQQQQQI", 60, 0, 0, 0, 0, 0, 0, 0, 0, 0)
        reply = struct.pack("<HHIQQQQQQI", 60, flags, 0, *node.times(), node.allocation, node.size, node.attributes)
        return STATUS["SUCCESS"], reply

    # -------------------------------------------------------- FLUSH, READ, WRITE

    def do_FLUSH(self, request, session):
        handle = self.find_handle(request, session)
        if handle.fd is not None:
            os.fsync(handle.fd)
        return STATUS["SUCCESS"], struct.pack("<HH", 4, 0)

    def do_READ(self, request, session):
        length, offset = struct.unpack_from("<IQ", request.body, 4)
        minimum = struct.unpack_from("<I", request.body, 32)[0]
        handle = self.find_handle(request, session)
        if handle.pipe:
            return self.pipe_answer(handle, length, "READ")
        if handle.directory:
            raise Refused("INVALID_DEVICE_REQUEST")
        if not handle.access & READ_DATA or (handle.fd is None and not handle.virtual):
            raise Refused("ACCESS_DENIED")
        if length > self.options.max_io or offset >= 1 << 63:
            raise Refused("INVALID_PARAMETER")
        data = b"" if handle.virtual else os.pread(handle.fd, length, offset)
        if length and (not data or len(data) < minimum):
            raise Refused("END_OF_FILE")
        if self.server.faults.hit("short-read", "READ", self.log, self.number):
            data = data[:length // 2]
        if self.server.faults.hit("long-read", "READ", self.log, self.number):
            data = os.pread(handle.fd, length + 1, offset).ljust(length + 1, b"\x00")
        reply = struct.pack("<HBBIII", 17, 80, 0, len(data), 0, 0) + (data or b"\x00")
        return STATUS["SUCCESS"], reply

    def do_WRITE(self, request, session):
        start = struct.unpack_from("<H", request.body, 2)[0]
        length, offset = struct.unpack_from("<IQ", request.body, 4)
        data = payload_slice(request.message, start, length, 112, "WRITE data")
        handle = self.find_handle(request, session)
        if not handle.access & (WRITE_DATA | APPEND_DATA):
            raise Refused("ACCESS_DENIED")
        if handle.fd is None:
            raise Refused("INVALID_DEVICE_REQUEST")
        if length > self.options.max_io or offset >= (1 << 63) - length:
            raise Refused("INVALID_PARAMETER")
        if self.server.faults.hit("partial-write", "WRITE", self.log, self.number):
            os.pwrite(handle.fd, data[:len(data) // 4], offset)
            raise Refused("DISK_FULL")
        if self.server.faults.hit("short-write", "WRITE", self.log, self.number):
            data = data[:max(len(data) // 2, 1)]
        done = 0
        while done < len(data):
            done += os.pwrite(handle.fd, data[done:], offset + done)
        if self.server.faults.hit("long-write", "WRITE", self.log, self.number):
            done += 1
        return STATUS["SUCCESS"], struct.pack("<HHIIHH", 17, 0, done, 0, 0, 0)

    # -------------------------------------------------------- pipes

    def pipe_answer(self, handle, length, command):
        """Takes up to length bytes of what the pipe holds, as a READ or an IOCTL answers."""
        if not handle.rest and handle.messages:
            handle.rest = handle.messages.pop(0)
        if command == "READ" and not handle.rest:
            raise Refused(STATUS_PIPE_DISCONNECTED if handle.cut else "END_OF_FILE")
        data, handle.rest = handle.rest[:length], handle.rest[length:]
        status = STATUS["BUFFER_OVERFLOW"] if handle.rest else STATUS["SUCCESS"]
        if command == "READ":
            return status, struct.pack("<HBBIII", 17, 80, 0, len(data), 0, 0) + (data or b"\x00")
        head = struct.pack("<HHI", 49, 0, 0x0011C017) + handle.file_id
        head += struct.pack("<IIIIII", 112, 0, 112, len(data), 0, 0)
        return status, head + data

    def rpc_fault(self, name):
        """Whether the fault name spoils the answer of this IOCTL."""
        return self.server.faults.hit(name, "IOCTL", self.log, self.number)

    def transceive(self, request, session):
        """FSCTL_PIPE_TRANSCEIVE: the input goes into the pipe, and the answer of the pipe comes out."""
        offset, size = struct.unpack_from("<II", request.body, 24)
        limit = struct.unpack_from("<I", request.body, 44)[0]
        data = payload_slice(request.message, offset, size, 120, "IOCTL input")
        handle = self.find_handle(request, session)
        if not handle.pipe:
            raise Refused("INVALID_DEVICE_REQUEST")
        if handle.parts == ["srvsvc"]:
            messages, handle.cut = smb_fake_rpc.answer(self.options, handle, bytes(data), self.rpc_fault)
            handle.rest = messages.pop(0) if messages else b""
            handle.messages = messages
        else:
            handle.rest = bytes(data)
        return self.pipe_answer(handle, limit, "IOCTL")

    # -------------------------------------------------------- SET_INFO

    def do_SET_INFO(self, request, session):
        info_type, info_class, length, start = struct.unpack_from("<BBIH", request.body, 2)
        data = payload_slice(request.message, start, length, 96, "SET_INFO data")
        handle = self.find_handle(request, session)
        needed = {4: (WRITE_ATTRIBUTES, 36), 10: (DELETE, 24), 13: (DELETE, 1), 20: (WRITE_DATA, 8)}
        if info_type != 1 or info_class not in needed:
            raise Refused("INVALID_INFO_CLASS")
        right, minimum = needed[info_class]
        if not handle.access & right or handle.virtual or handle.pipe:
            raise Refused("ACCESS_DENIED")
        if len(data) < minimum:
            raise Refused("INVALID_PARAMETER")
        if info_class == 4:
            self.set_basic(handle, data)
        elif info_class == 10:
            self.rename(handle, data)
        elif info_class == 13:
            self.set_disposition(handle, data[0])
        else:
            if handle.fd is None:
                raise Refused("INVALID_PARAMETER")
            os.ftruncate(handle.fd, struct.unpack_from("<Q", data, 0)[0])
        return STATUS["SUCCESS"], struct.pack("<H", 2)

    def set_basic(self, handle, data):
        _, accessed, written, _, attributes = struct.unpack_from("<QQQQI", data, 0)
        path = self.full_path(handle.share, handle.parts)
        info = os.lstat(path)
        times = [info.st_atime_ns, info.st_mtime_ns]
        for index, value in enumerate((accessed, written)):
            if value not in (0, (1 << 64) - 1):
                times[index] = (value - FILETIME_OF_1970) * 100
        if times != [info.st_atime_ns, info.st_mtime_ns]:
            os.utime(path, ns=tuple(times), follow_symlinks=False)
        if attributes and not stat.S_ISLNK(info.st_mode):
            mode = stat.S_IMODE(info.st_mode)
            os.chmod(path, mode & ~0o222 if attributes & ATTRIBUTE_READONLY else mode | 0o200)

    def rename(self, handle, data):
        replace = data[0]
        root, size = struct.unpack_from("<QI", data, 8)
        if root or not size or 20 + size > len(data):
            raise Refused("INVALID_PARAMETER")
        parts = parse_path(from_utf16(data[20:20 + size], "rename target"))
        if not handle.parts or not parts or self.is_virtual(parts):
            raise Refused("ACCESS_DENIED")
        target, present = self.resolve(handle.share, parts)
        source = self.full_path(handle.share, handle.parts)
        if target != source:
            self.check_rename(handle, parts, target, present, replace)
        os.rename(source, target)
        # Every handle on the same name now holds it under the new one.
        old = handle.parts
        for other in self.server.opens.get(handle.key, []):
            if other.parts == old:
                other.parts = list(parts)
        handle.parts = parts

    def check_rename(self, handle, parts, target, present, replace):
        """What Samba refuses of a rename to another name: a folder with an open
        inside or into itself, and replacing what is open, of the other kind or a
        folder that is not empty."""
        directory = handle.directory
        length = len(handle.parts)
        if directory:
            for others in self.server.opens.values():
                if any(other.share == handle.share and len(other.parts) > length
                       and other.parts[:length] == handle.parts for other in others):
                    raise Refused("ACCESS_DENIED")
            if len(parts) > length and parts[:length] == handle.parts:
                raise Refused("SHARING_VIOLATION")
        if present is None:
            return
        if not replace:
            raise Refused("OBJECT_NAME_COLLISION")
        if stat.S_ISDIR(present.st_mode) != directory:
            raise Refused("OBJECT_NAME_COLLISION")
        if self.server.opens.get(key_of(handle.share, present)):
            raise Refused("ACCESS_DENIED")
        if directory and os.listdir(target):
            raise Refused("DIRECTORY_NOT_EMPTY")

    def set_disposition(self, handle, mark):
        if mark:
            node = self.handle_node(handle)
            if node.attributes & ATTRIBUTE_READONLY or not handle.parts:
                raise Refused("CANNOT_DELETE")
            if handle.directory and os.listdir(self.full_path(handle.share, handle.parts)):
                raise Refused("DIRECTORY_NOT_EMPTY")
            self.server.pending.add(handle.key)
        else:
            self.server.pending.discard(handle.key)

    # -------------------------------------------------------- QUERY_INFO

    def do_QUERY_INFO(self, request, session):
        info_type, info_class, length = struct.unpack_from("<BBI", request.body, 2)
        handle = self.find_handle(request, session)
        status = STATUS["SUCCESS"]
        if info_type == 1 and info_class == 18:
            if length < 100:
                raise Refused("INVALID_PARAMETER")
            data = self.all_information(handle)
            if len(data) > length:
                data = data[:length]
                status = STATUS["BUFFER_OVERFLOW"]
        elif info_type == 1 and info_class == 35:
            node = self.handle_node(handle)
            data = struct.pack("<II", node.attributes, node.tag)
        elif info_type == 2 and info_class == 7:
            data = self.full_size(handle)
        else:
            raise Refused("INVALID_INFO_CLASS")
        if len(data) > length:
            raise Refused("INVALID_PARAMETER")
        return status, struct.pack("<HHI", 9, 72, len(data)) + data

    def all_information(self, handle):
        node = self.handle_node(handle)
        name = utf16("\\" + "\\".join(wire_part(part) for part in handle.parts))
        pending = handle.key in self.server.pending
        return struct.pack("<QQQQI4xQQIBB2xQIIQIII", *node.times(), node.attributes, node.allocation, node.size,
                           1, pending, node.directory, node.number, 0, handle.access, 0, 0, 0,
                           len(name)) + name

    def full_size(self, handle):
        space = os.statvfs(self.options.shares[handle.share])
        unit = space.f_frsize
        sectors, size = (unit // 512, 512) if unit >= 512 else (1, unit)
        return struct.pack("<QQQII", space.f_blocks, space.f_bavail, space.f_bfree, sectors, size)

    # -------------------------------------------------------- QUERY_DIRECTORY

    def do_QUERY_DIRECTORY(self, request, session):
        info_class, flags = struct.unpack_from("<BB", request.body, 2)
        start, size, length = struct.unpack_from("<HHI", request.body, 24)
        pattern = from_utf16(payload_slice(request.message, start, size, 96, "pattern"), "pattern")
        handle = self.find_handle(request, session)
        if not handle.directory:
            raise Refused("INVALID_PARAMETER")
        if info_class != 0x25:
            raise Refused("INVALID_INFO_CLASS")
        if not handle.access & READ_DATA:
            raise Refused("ACCESS_DENIED")
        if pattern != "*":
            raise Refused("NOT_SUPPORTED")
        if handle.names is None or flags & 0x11:
            handle.names = self.list_names(handle)
            handle.position = 0

        entries = []
        used = 0
        while handle.position < len(handle.names):
            entry = self.entry_of(handle, handle.names[handle.position])
            if entry is None:
                handle.position += 1
                continue
            if used + len(entry) > length:
                break
            entries.append(entry)
            used += (len(entry) + 7) // 8 * 8
            handle.position += 1
            if flags & 0x02:
                break
        if not entries:
            raise Refused("BUFFER_OVERFLOW" if handle.position < len(handle.names) else "NO_MORE_FILES")

        data = b""
        for index, entry in enumerate(entries):
            if index + 1 < len(entries):
                entry += bytes((-len(entry)) % 8)
                entry = struct.pack("<I", len(entry)) + entry[4:]
            data += entry
        if self.server.faults.hit("bad-entry", "QUERY_DIRECTORY", self.log, self.number):
            data = struct.pack("<I", 4) + data[4:]
        return STATUS["SUCCESS"], struct.pack("<HHI", 9, 72, len(data)) + data

    def list_names(self, handle):
        if handle.virtual:
            return [".", ".."] + ["f%06d" % number for number in range(self.options.many[handle.parts[0]])]
        names = [decode_name(raw) for raw in os.listdir(self.full_path(handle.share, handle.parts))]
        names = [name for name in names if name is not None]
        if not handle.parts:
            names = [name for name in names if name not in self.options.many] + list(self.options.many)
        return [".", ".."] + sorted(names)

    def entry_of(self, handle, name):
        """One FileIdBothDirectoryInformation entry with NextEntryOffset 0, or None
        when the name is no longer there."""
        parts = handle.parts
        if name == "..":
            parts = parts[:-1]
        elif name != ".":
            parts = parts + [name]
        node = self.node_at(handle.share, parts)
        if (node is not None and self.options.list_follows_links and name not in (".", "..")
                and node.tag == TAG_SYMLINK):
            node = self.followed_node(handle.share, parts)
        if node is None:
            return None
        wire = utf16(wire_part(name))
        return struct.pack("<IIQQQQQQIIIBB24sHQ", 0, 0, *node.times(), node.size, node.allocation, node.attributes,
                           len(wire), node.tag, 0, 0, bytes(24), 0, node.number) + wire
