# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""The srvsvc pipe of the fake SMB server: the bind of the interface and
NetrShareEnum at level 1, written from MS-SRVS 3.1.4.8 and 2.2.4.33,
MS-RPCE 2.2.2 and the DCE 1.1 RPC specification (C706), chapters 12 and 14.
A request that does not fit them is a violation."""

import struct
import uuid

from smb_fake_wire import from_utf16, need, utf16

INTERFACE = uuid.UUID("4b324fc8-1670-01d3-1278-5a47bf6ee188").bytes_le
NDR = uuid.UUID("8a885d04-1ceb-11c9-9fe8-08002b104860").bytes_le

# The types of a PDU, and the flags of the first and of the last fragment.
REQUEST = 0
RESPONSE = 2
FAULT = 3
BIND = 11
BIND_ACK = 12
BIND_NAK = 13
FIRST = 1
LAST = 2

# The share of pipes, as a server tells it.
PIPE_SHARE = ("IPC$", 0x80000003, "IPC Service")

# The values a fault and a refused call give.
DENIED = 5


def pdu(kind, flags, call, body):
    """One PDU with its common header."""
    return struct.pack("<BBBBIHHI", 5, 0, kind, flags, 0x10, 16 + len(body), 0, call) + body


def shares_of(options):
    """The shares listed: those of --share, IPC$, then --share-info and --share-many."""
    shares = [(name, 0, "") for name in options.shares]
    shares.append(PIPE_SHARE)
    for name, kind, comment in options.share_info:
        shares = [share for share in shares if share[0] != name]
        shares.append((name, kind, comment))
    shares.extend(("s%04d" % number, 0, "") for number in range(options.share_many))
    return shares


def bind(data, call, refuse):
    """The answer to a bind, after checking it."""
    need(len(data) == 72, "bind length")
    transmit, receive, group, contexts = struct.unpack_from("<HHIB", data, 16)
    need(transmit >= 1432 and receive >= 1432 and group == 0 and contexts == 1, "bind sizes")
    context, transfers = struct.unpack_from("<HB", data, 28)
    major, minor = struct.unpack_from("<HH", data, 48)
    need(context == 0 and transfers == 1 and data[32:48] == INTERFACE and (major, minor) == (3, 0),
         "bind context")
    need(data[52:68] == NDR and struct.unpack_from("<I", data, 68)[0] == 2, "bind transfer syntax")
    if refuse:
        return [pdu(BIND_NAK, FIRST | LAST, call, struct.pack("<HBBB", 0, 1, 5, 0))]

    address = b"\\PIPE\\srvsvc\x00"
    body = struct.pack("<HHIH", 4280, 4280, 0x53F0, len(address)) + address
    body += bytes(-(16 + len(body)) % 4)
    body += struct.pack("<B3xHH", 1, 0, 0) + NDR + struct.pack("<I", 2)
    return [pdu(BIND_ACK, FIRST | LAST, call, body)]


def enum_request(data):
    """Checks a NetrShareEnum of every share at level 1."""
    need(len(data) >= 24, "request header")
    hint, context, opnum = struct.unpack_from("<IHH", data, 16)
    stub = data[24:]
    need(hint == len(stub) and context == 0 and opnum == 15, "request fields")
    need(len(stub) >= 16, "request stub")
    referent, most, first, count = struct.unpack_from("<IIII", stub, 0)
    need(referent != 0 and first == 0 and most == count and count >= 1, "server name counts")
    units = stub[16:16 + count * 2]
    need(len(units) == count * 2 and units[-2:] == b"\x00\x00", "server name")
    name = from_utf16(units[:-2], "server name")
    need(name.startswith("\\\\") and len(name) > 2 and "\\" not in name[2:], "server name form")
    at = 16 + (count * 2 + 3) // 4 * 4
    need(len(stub) == at + 32, "request length")
    level, tag, container, entries, buffer, preferred, resume, handle = struct.unpack_from("<IIIIIIII", stub, at)
    need(level == 1 and tag == 1 and container != 0 and entries == 0 and buffer == 0, "empty container of level 1")
    need(preferred == 0xFFFFFFFF and resume != 0 and handle == 0, "length and resume handle")


def add_string(stub, text):
    """A conformant and varying string at the next multiple of 4."""
    units = utf16(text + "\x00")
    count = len(units) // 2
    stub += bytes(-len(stub) % 4)
    stub += struct.pack("<III", count, 0, count) + units


def enum_stub(shares, extra, status):
    """The stub of the answer: the container, the shares, the strings and the status."""
    count = len(shares)
    stub = bytearray(struct.pack("<IIIIII", 1, 1, 0x20000, count + extra, 0x20004, count))
    for name, kind, comment in shares:
        stub += struct.pack("<III", 0x20008, kind, 0x2000C if comment is not None else 0)
    for name, kind, comment in shares:
        add_string(stub, name)
        if comment is not None:
            add_string(stub, comment)
    stub += bytes(-len(stub) % 4)
    stub += struct.pack("<IIII", count, 0x20010, 0, status)
    return bytes(stub)


def answer(options, handle, data, fault):
    """The fragments that answer the request data of the pipe, and whether the
    last is left out; fault(NAME) says whether NAME spoils this answer."""
    need(len(data) >= 16, "short PDU")
    version, minor, kind, flags, order, length, authentication, call = struct.unpack_from("<BBBBIHHI", data, 0)
    need((version, minor) == (5, 0) and order == 0x10 and authentication == 0, "PDU header")
    need(length == len(data) and flags & (FIRST | LAST) == FIRST | LAST, "PDU length and flags")
    if kind == BIND:
        refused = fault("rpc-nak")
        handle.bound = not refused
        return bind(data, call, refused), False

    need(kind == REQUEST and handle.bound, "request without a bind")
    enum_request(data)
    if fault("rpc-fault"):
        return [pdu(FAULT, FIRST | LAST, call, struct.pack("<IHBBII", 0, 0, 0, 0, DENIED, 0))], False
    extra = 1 if fault("rpc-length") else 0
    status = DENIED if fault("rpc-status") else 0
    stub = enum_stub(shares_of(options), extra, status)
    step = options.rpc_fragment
    pieces = [stub[at:at + step] for at in range(0, len(stub), step)]
    fragments = []
    for index, piece in enumerate(pieces):
        marks = (FIRST if index == 0 else 0) | (LAST if index == len(pieces) - 1 else 0)
        fragments.append(pdu(RESPONSE, marks, call, struct.pack("<IHBB", len(stub), 0, 0, 0) + piece))
    if fault("rpc-cut"):
        return fragments[:-1], True
    return fragments, False
