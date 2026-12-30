#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""A fake SMB 2.1 / 3.x server for the host tests of the SMB client.

    smb-server-fake.py --share NAME=DIRECTORY [--share ...] [options]
    smb-server-fake.py --self-test [--vectors FILE]

The server listens on a free port of 127.0.0.1, prints "port N" and serves
until its standard input ends.  It speaks NEGOTIATE, SESSION_SETUP (NTLMv2 in
SPNEGO), TREE_CONNECT, TREE_DISCONNECT, IOCTL (the validation of the
negotiation), ECHO and LOGOFF, signs and encrypts as the options say, and
closes the connection of a client that breaks the protocol.  --fault makes it
misbehave in one chosen answer.  --self-test checks the computations against
recorded values and runs every combination against a small client of its own.

With --log FILE every event is appended to the file, one per line (C is the
number of the connection, from 1):

    connect C
    request C COMMAND mid=N charge=N credits=N signed=0|1 sealed=0|1 related=0|1 tree=N size=N
    answer C COMMAND mid=N status=%08x credits=N signed=0|1 sealed=0|1
    login C NAME account|guest|anonymous dialect=%04x cipher=N signing=N spn=TEXT
    fault C NAME
    violation C TEXT
    end C window=N

No password, key or hash is written anywhere.

The server is a test fixture: it serves the protocol as the public
specification describes it and checks what the client does; it is not a
server to share files with anybody.
"""

import argparse
import hashlib
import hmac
import os
import random
import select
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import traceback

try:
    from cryptography.hazmat.primitives import cmac as crypto_cmac
    from cryptography.hazmat.primitives.ciphers import algorithms
    from cryptography.hazmat.primitives.ciphers.aead import AESCCM, AESGCM
except ImportError:
    crypto_cmac = None

HERE = os.path.dirname(os.path.abspath(__file__))

# ---------------------------------------------------------------- constants

COMMANDS = {
    "NEGOTIATE": 0x0, "SESSION_SETUP": 0x1, "LOGOFF": 0x2, "TREE_CONNECT": 0x3,
    "TREE_DISCONNECT": 0x4, "CREATE": 0x5, "CLOSE": 0x6, "FLUSH": 0x7,
    "READ": 0x8, "WRITE": 0x9, "IOCTL": 0xB, "CANCEL": 0xC, "ECHO": 0xD,
    "QUERY_DIRECTORY": 0xE, "QUERY_INFO": 0x10, "SET_INFO": 0x11,
}
COMMAND_NAMES = {value: name for name, value in COMMANDS.items()}

# The StructureSize of the body of each request.
REQUEST_SIZES = {
    "NEGOTIATE": 36, "SESSION_SETUP": 25, "LOGOFF": 4, "TREE_CONNECT": 9,
    "TREE_DISCONNECT": 4, "CREATE": 57, "CLOSE": 24, "FLUSH": 24, "READ": 49,
    "WRITE": 49, "IOCTL": 57, "CANCEL": 4, "ECHO": 4, "QUERY_DIRECTORY": 33,
    "QUERY_INFO": 41, "SET_INFO": 33,
}

# The commands that name a tree in their header.
TREE_COMMANDS = ("TREE_DISCONNECT", "CREATE", "CLOSE", "FLUSH", "READ", "WRITE",
                 "IOCTL", "QUERY_DIRECTORY", "QUERY_INFO", "SET_INFO")

STATUS = {
    "SUCCESS": 0x00000000, "PENDING": 0x00000103, "BUFFER_OVERFLOW": 0x80000005,
    "NO_MORE_FILES": 0x80000006, "STOPPED_ON_SYMLINK": 0x8000002D,
    "NOT_IMPLEMENTED": 0xC0000002, "INVALID_INFO_CLASS": 0xC0000003,
    "INVALID_HANDLE": 0xC0000008, "INVALID_PARAMETER": 0xC000000D,
    "NO_SUCH_FILE": 0xC000000F, "INVALID_DEVICE_REQUEST": 0xC0000010,
    "END_OF_FILE": 0xC0000011, "MORE_PROCESSING_REQUIRED": 0xC0000016,
    "NO_MEMORY": 0xC0000017, "ACCESS_DENIED": 0xC0000022,
    "OBJECT_NAME_INVALID": 0xC0000033, "OBJECT_NAME_NOT_FOUND": 0xC0000034,
    "OBJECT_NAME_COLLISION": 0xC0000035, "OBJECT_PATH_INVALID": 0xC0000039,
    "OBJECT_PATH_NOT_FOUND": 0xC000003A, "OBJECT_PATH_SYNTAX_BAD": 0xC000003B,
    "DATA_ERROR": 0xC000003E, "SHARING_VIOLATION": 0xC0000043,
    "QUOTA_EXCEEDED": 0xC0000044, "EAS_NOT_SUPPORTED": 0xC000004F,
    "FILE_LOCK_CONFLICT": 0xC0000054, "LOCK_NOT_GRANTED": 0xC0000055,
    "DELETE_PENDING": 0xC0000056, "PRIVILEGE_NOT_HELD": 0xC0000061,
    "NO_LOGON_SERVERS": 0xC000005E, "NO_SUCH_USER": 0xC0000064,
    "WRONG_PASSWORD": 0xC000006A, "LOGON_FAILURE": 0xC000006D,
    "ACCOUNT_RESTRICTION": 0xC000006E, "INVALID_LOGON_HOURS": 0xC000006F,
    "INVALID_WORKSTATION": 0xC0000070, "PASSWORD_EXPIRED": 0xC0000071,
    "ACCOUNT_DISABLED": 0xC0000072, "DISK_FULL": 0xC000007F,
    "INSUFFICIENT_RESOURCES": 0xC000009A, "MEDIA_WRITE_PROTECTED": 0xC00000A2,
    "DEVICE_NOT_READY": 0xC00000A3, "IO_TIMEOUT": 0xC00000B5,
    "FILE_IS_A_DIRECTORY": 0xC00000BA, "NOT_SUPPORTED": 0xC00000BB,
    "INVALID_NETWORK_RESPONSE": 0xC00000C3, "UNEXPECTED_NETWORK_ERROR": 0xC00000C4,
    "NETWORK_NAME_DELETED": 0xC00000C9, "NETWORK_ACCESS_DENIED": 0xC00000CA,
    "BAD_NETWORK_NAME": 0xC00000CC, "REQUEST_NOT_ACCEPTED": 0xC00000D0,
    "NOT_SAME_DEVICE": 0xC00000D4, "VIRTUAL_CIRCUIT_CLOSED": 0xC00000D6,
    "DIRECTORY_NOT_EMPTY": 0xC0000101, "NOT_A_DIRECTORY": 0xC0000103,
    "NAME_TOO_LONG": 0xC0000106, "TOO_MANY_OPENED_FILES": 0xC000011F,
    "CANCELLED": 0xC0000120, "CANNOT_DELETE": 0xC0000121, "FILE_CLOSED": 0xC0000128,
    "LOGON_TYPE_NOT_GRANTED": 0xC000015B, "TRUSTED_RELATIONSHIP_FAILURE": 0xC000018D,
    "ACCOUNT_EXPIRED": 0xC0000193, "FS_DRIVER_REQUIRED": 0xC000019C,
    "USER_SESSION_DELETED": 0xC0000203, "INSUFF_SERVER_RESOURCES": 0xC0000205,
    "PASSWORD_MUST_CHANGE": 0xC0000224, "NOT_FOUND": 0xC0000225,
    "ACCOUNT_LOCKED_OUT": 0xC0000234, "CONNECTION_REFUSED": 0xC0000236,
    "PATH_NOT_COVERED": 0xC0000257, "TOO_MANY_LINKS": 0xC0000265,
    "DFS_UNAVAILABLE": 0xC000026D, "IO_REPARSE_TAG_NOT_HANDLED": 0xC0000279,
    "REPARSE_POINT_NOT_RESOLVED": 0xC0000280, "DIRECTORY_IS_A_REPARSE_POINT": 0xC0000281,
    "SHUTDOWN_IN_PROGRESS": 0xC00002FE, "NETWORK_SESSION_EXPIRED": 0xC000035C,
    "NTLM_BLOCKED": 0xC0000418, "FILE_NOT_AVAILABLE": 0xC0000467,
    "DISK_QUOTA_EXCEEDED": 0xC0000802, "FILE_TOO_LARGE": 0xC0000904,
}

FLAG_RESPONSE = 0x1
FLAG_ASYNC = 0x2
FLAG_RELATED = 0x4
FLAG_SIGNED = 0x8

DIALECTS = {"210": 0x210, "300": 0x300, "302": 0x302, "311": 0x311}

CIPHERS = {"128-ccm": 1, "128-gcm": 2, "256-ccm": 3, "256-gcm": 4}
SIGNINGS = {"hmac": 0, "cmac": 1, "gmac": 2}

SIGNING_HMAC = 0
SIGNING_CMAC = 1
SIGNING_GMAC = 2

SESSION_GUEST = 1
SESSION_NULL = 2
SESSION_ENCRYPT = 4

SHAREFLAG_ENCRYPT = 0x8000

FSCTL_VALIDATE_NEGOTIATE_INFO = 0x00140204
ASYNC_DELAY = 0.2

FRAME_MINIMUM = 64
FRAME_MAXIMUM = 1024 * 1024 + 128 * 1024

# NTLM flags.
NTLM_UNICODE = 0x00000001
NTLM_SIGN = 0x00000010
NTLM_SEAL = 0x00000020
NTLM_ANONYMOUS = 0x00000800
NTLM_128 = 0x20000000
NTLM_KEY_EXCHANGE = 0x40000000
NTLM_56 = 0x80000000
NTLM_VERSION_FLAG = 0x02000000
NTLM_TARGET_INFO = 0x00800000
NTLM_CLIENT_FLAGS = 0xE2088215
NTLM_SERVER_ADDED = 0x00820000
NTLM_VERSION = bytes.fromhex("0a0000000000000f")

SPNEGO_OID = bytes.fromhex("2b0601050502")
NTLM_OID = bytes.fromhex("2b06010401823702020a")
KERBEROS_OID = bytes.fromhex("2a864886f712010202")

# The times of --seed: 2026-01-01T00:00:00Z as a FILETIME.
FIXED_FILETIME = (1767225600 + 11644473600) * 10000000

# The fault names, each with the command it applies to by default.
FAULTS = {
    "bad-signature": "SESSION_SETUP", "unsigned": "SESSION_SETUP",
    "unsealed": "ECHO", "bad-tag": "ECHO", "wrong-session": "ECHO",
    "guest-flag": "SESSION_SETUP", "null-flag": "SESSION_SETUP",
    "validate-mismatch": "IOCTL", "downgrade-210": "NEGOTIATE",
    "tampered-negotiate": "NEGOTIATE", "dialect-outside": "NEGOTIATE",
    "two-preauth": "NEGOTIATE", "no-preauth": "NEGOTIATE",
    "cipher-outside": "NEGOTIATE", "setup-loop": "SESSION_SETUP",
    "pending": "ECHO", "no-credit": "ECHO", "huge-length": "ECHO",
    "short-frame": "ECHO", "bad-offset": "SESSION_SETUP",
    "short-body": "TREE_CONNECT", "bad-next": "ECHO", "unknown-message": "ECHO",
    "wrong-command": "ECHO", "expire": "ECHO", "cut-before": "ECHO",
    "cut-after": "ECHO",
}


class Violation(Exception):
    """The other side broke the protocol."""


class Cut(Exception):
    """The connection is to be closed now, without an answer."""


class ClientError(Exception):
    """The test client found the server's answer wrong; reason says how."""

    def __init__(self, reason, detail=""):
        Exception.__init__(self, reason + (" " + detail if detail else ""))
        self.reason = reason


def need(condition, text):
    """Raises Violation when the condition does not hold."""
    if not condition:
        raise Violation(text)


# ---------------------------------------------------------------- computations

def rotate_left(value, count):
    value &= 0xFFFFFFFF
    return ((value << count) | (value >> (32 - count))) & 0xFFFFFFFF


def md4(data):
    """MD4 (RFC 1320); weak, only here because NTLM needs it."""
    length = len(data)
    data = data + b"\x80" + bytes((55 - length) % 64) + struct.pack("<Q", (length * 8) & 0xFFFFFFFFFFFFFFFF)
    state = [0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476]
    for start in range(0, len(data), 64):
        words = struct.unpack("<16I", data[start:start + 64])
        a, b, c, d = state
        for index in range(48):
            if index < 16:
                function = (b & c) | (~b & d)
                word = index
                shift = (3, 7, 11, 19)[index % 4]
                constant = 0
            elif index < 32:
                function = (b & c) | (b & d) | (c & d)
                word = (0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15)[index - 16]
                shift = (3, 5, 9, 13)[index % 4]
                constant = 0x5A827999
            else:
                function = b ^ c ^ d
                word = (0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15)[index - 32]
                shift = (3, 9, 11, 15)[index % 4]
                constant = 0x6ED9EBA1
            a, d, c, b = d, c, b, rotate_left(a + function + words[word] + constant, shift)
        state = [(x + y) & 0xFFFFFFFF for x, y in zip(state, (a, b, c, d))]
    return struct.pack("<4I", *state)


def rc4(key, data):
    """RC4 from a fresh state; weak, only here because NTLM needs it."""
    state = list(range(256))
    j = 0
    for i in range(256):
        j = (j + state[i] + key[i % len(key)]) & 0xFF
        state[i], state[j] = state[j], state[i]
    out = bytearray()
    i = 0
    j = 0
    for byte in data:
        i = (i + 1) & 0xFF
        j = (j + state[i]) & 0xFF
        state[i], state[j] = state[j], state[i]
        out.append(byte ^ state[(state[i] + state[j]) & 0xFF])
    return bytes(out)


def hmac_md5(key, data):
    return hmac.new(key, data, hashlib.md5).digest()


def utf16(text):
    return text.encode("utf-16-le", "surrogatepass")


def from_utf16(data, text):
    """Decodes UTF-16LE that came from the other side."""
    need(len(data) % 2 == 0, text + ": odd UTF-16")
    return data.decode("utf-16-le", "surrogatepass")


def nt_hash(password):
    return md4(utf16(password))


def ntowf_v2(password_hash, user, domain):
    return hmac_md5(password_hash, utf16(user.upper() + domain))


def kdf(key, label, context, bits):
    """SP 800-108 in counter mode with HMAC-SHA256."""
    data = struct.pack(">I", 1) + label + b"\x00" + context + struct.pack(">I", bits)
    return hmac.new(key, data, hashlib.sha256).digest()[:bits // 8]


def session_keys(dialect, cipher, session_key, preauth_value):
    """The signing key, the client-to-server key and the server-to-client key."""
    if dialect == 0x210:
        return session_key[:16], None, None
    bits = 256 if cipher in (3, 4) else 128
    if dialect == 0x311:
        signing = kdf(session_key, b"SMBSigningKey\x00", preauth_value, bits)
        sending = kdf(session_key, b"SMBC2SCipherKey\x00", preauth_value, bits)
        receiving = kdf(session_key, b"SMBS2CCipherKey\x00", preauth_value, bits)
    else:
        signing = kdf(session_key, b"SMB2AESCMAC\x00", b"SmbSign\x00", bits)
        sending = kdf(session_key, b"SMB2AESCCM\x00", b"ServerIn \x00", bits)
        receiving = kdf(session_key, b"SMB2AESCCM\x00", b"ServerOut\x00", bits)
    return signing[:16], sending, receiving


def aes_cmac(key, data):
    context = crypto_cmac.CMAC(algorithms.AES(key))
    context.update(data)
    return context.finalize()


def sign(algorithm, key, message):
    """The 16 bytes of signature of one message; its signature field is read as zeros."""
    data = bytes(message[:48]) + bytes(16) + bytes(message[64:])
    if algorithm == SIGNING_HMAC:
        return hmac.new(key, data, hashlib.sha256).digest()[:16]
    if algorithm == SIGNING_CMAC:
        return aes_cmac(key, data)
    flags = struct.unpack_from("<I", data, 16)[0]
    command = struct.unpack_from("<H", data, 12)[0]
    role = (flags & FLAG_RESPONSE) | (2 if command == COMMANDS["CANCEL"] else 0)
    nonce = data[24:32] + struct.pack("<I", role)
    return AESGCM(key).encrypt(nonce, b"", data)


def signed_message(algorithm, key, message):
    """The message with SIGNED set and its signature written."""
    out = bytearray(message)
    flags = struct.unpack_from("<I", out, 16)[0]
    struct.pack_into("<I", out, 16, flags | FLAG_SIGNED)
    out[48:64] = sign(algorithm, key, out)
    return bytes(out)


def signature_is_right(algorithm, key, message):
    return hmac.compare_digest(sign(algorithm, key, message), bytes(message[48:64]))


def aead(cipher, key):
    """The AEAD object of a cipher number, and the bytes of nonce it takes."""
    if cipher in (1, 3):
        return AESCCM(key, tag_length=16), 11
    return AESGCM(key), 12


def seal(cipher, key, nonce, session, plain):
    """One encrypted frame (the transform header and the ciphertext)."""
    field = (nonce + bytes(16))[:16]
    header = field + struct.pack("<IHHQ", len(plain), 0, 1, session)
    engine, length = aead(cipher, key)
    out = engine.encrypt(field[:length], plain, header)
    return b"\xfdSMB" + out[-16:] + header + out[:-16]


def unseal(cipher, key, frame):
    """The session and the plain bytes of an encrypted frame; raises Violation."""
    need(len(frame) >= 52 + 64, "encrypted frame too short")
    need(frame[:4] == b"\xfdSMB", "transform magic")
    size, reserved, flags, session = struct.unpack_from("<IHHQ", frame, 36)
    need(size == len(frame) - 52, "transform size")
    need(reserved == 0 and flags == 1, "transform flags")
    engine, length = aead(cipher, key)
    try:
        plain = engine.decrypt(frame[20:20 + length], frame[52:] + frame[4:20], frame[20:52])
    except Exception:
        raise Violation("decryption failed")
    need(plain[:4] == b"\xfeSMB", "inner magic")
    return session, plain


def preauth(value, message):
    return hashlib.sha512(value + message).digest()


# ---------------------------------------------------------------- SPNEGO

def der(tag, content):
    size = len(content)
    if size < 0x80:
        head = bytes([tag, size])
    elif size < 0x100:
        head = bytes([tag, 0x81, size])
    elif size < 0x10000:
        head = bytes([tag, 0x82]) + size.to_bytes(2, "big")
    else:
        head = bytes([tag, 0x83]) + size.to_bytes(3, "big")
    return head + content


def der_read(data, position, end):
    """One element at position: its tag and the range of its content."""
    need(position + 2 <= end, "DER cut")
    tag = data[position]
    size = data[position + 1]
    position += 2
    if size >= 0x80:
        count = size & 0x7F
        need(1 <= count <= 3, "DER length form")
        need(position + count <= end, "DER cut")
        size = int.from_bytes(data[position:position + count], "big")
        position += count
    need(position + size <= end, "DER length")
    return tag, position, position + size


def der_children(data, start, end):
    """The elements between start and end, as (tag, start, end)."""
    children = []
    while start < end:
        tag, content, stop = der_read(data, start, end)
        children.append((tag, content, stop))
        start = stop
    return children


def der_one(data, start, end, tag):
    """The content range of the only element, which must have the tag."""
    children = der_children(data, start, end)
    need(len(children) == 1 and children[0][0] == tag, "DER form")
    return children[0][1], children[0][2]


# The list of the mechanisms the client offers: what mechListMIC signs.
MECHANISMS = der(0x30, der(0x06, NTLM_OID))


def spnego_write_init(token):
    inner = der(0xA0, MECHANISMS) + der(0xA2, der(0x04, token))
    return der(0x60, der(0x06, SPNEGO_OID) + der(0xA0, der(0x30, inner)))


def spnego_write_init2(oids):
    hint = der(0x30, der(0xA0, der(0x1B, b"not_defined_in_RFC4178@please_ignore")))
    listed = b"".join(der(0x06, oid) for oid in oids)
    inner = der(0xA0, der(0x30, listed)) + der(0xA3, hint)
    return der(0x60, der(0x06, SPNEGO_OID) + der(0xA0, der(0x30, inner)))


def spnego_write_response(state, token, mic, mechanism=None):
    inner = b""
    if state is not None:
        inner += der(0xA0, der(0x0A, bytes([state])))
    if mechanism is not None:
        inner += der(0xA1, der(0x06, mechanism))
    if token is not None:
        inner += der(0xA2, der(0x04, token))
    if mic is not None:
        inner += der(0xA3, der(0x04, mic))
    return der(0xA1, der(0x30, inner))


def spnego_read_init(data):
    """A NegTokenInit: the DER of the offered list, whether NTLM is in it, and the token."""
    tag, start, end = der_read(data, 0, len(data))
    need(end == len(data), "SPNEGO: bytes after the token")
    if tag == 0x60:
        oid_tag, oid_start, oid_end = der_read(data, start, end)
        need(oid_tag == 0x06 and data[oid_start:oid_end] == SPNEGO_OID, "SPNEGO: not SPNEGO")
        start, end = der_one(data, oid_end, end, 0xA0)
    else:
        need(tag == 0xA0, "SPNEGO: not a NegTokenInit")
    start, end = der_one(data, start, end, 0x30)
    mechanisms = None
    has_ntlm = False
    token = None
    for child, child_start, child_end in der_children(data, start, end):
        if child == 0xA0:
            list_start, list_end = der_one(data, child_start, child_end, 0x30)
            mechanisms = data[child_start:child_end]
            for oid_tag, oid_start, oid_end in der_children(data, list_start, list_end):
                has_ntlm = has_ntlm or (oid_tag == 0x06 and data[oid_start:oid_end] == NTLM_OID)
        elif child == 0xA2:
            token_start, token_end = der_one(data, child_start, child_end, 0x04)
            token = data[token_start:token_end]
    return mechanisms, has_ntlm, token


def spnego_read_response(data):
    """A NegTokenResp as a dict of state, mechanism, token and mic."""
    tag, start, end = der_read(data, 0, len(data))
    need(tag == 0xA1 and end == len(data), "SPNEGO: not a NegTokenResp")
    start, end = der_one(data, start, end, 0x30)
    found = {"state": None, "mechanism": None, "token": None, "mic": None}
    last = 0
    for child, child_start, child_end in der_children(data, start, end):
        need(0xA0 <= child <= 0xA3 and child > last, "SPNEGO: field order")
        last = child
        if child == 0xA0:
            value_start, value_end = der_one(data, child_start, child_end, 0x0A)
            need(value_end - value_start == 1, "SPNEGO: state")
            found["state"] = data[value_start]
        elif child == 0xA1:
            value_start, value_end = der_one(data, child_start, child_end, 0x06)
            found["mechanism"] = data[value_start:value_end]
        else:
            value_start, value_end = der_one(data, child_start, child_end, 0x04)
            found["token" if child == 0xA2 else "mic"] = data[value_start:value_end]
    return found


# ---------------------------------------------------------------- NTLM

def ntlm_field(message, position):
    """The bytes a (length, maximum, offset) field of an NTLM message names."""
    need(position + 8 <= len(message), "NTLM: field cut")
    size, _, offset = struct.unpack_from("<HHI", message, position)
    need(offset + size <= len(message), "NTLM: field outside the message")
    return message[offset:offset + size]


def av_pairs(data):
    """The AV pairs before the end of list, as (id, value)."""
    pairs = []
    position = 0
    while True:
        need(position + 4 <= len(data), "NTLM: AV list without an end")
        identifier, size = struct.unpack_from("<HH", data, position)
        position += 4
        need(position + size <= len(data), "NTLM: AV outside")
        if identifier == 0:
            need(size == 0, "NTLM: end of list with a value")
            return pairs
        pairs.append((identifier, data[position:position + size]))
        position += size


def av_bytes(pairs):
    out = b"".join(struct.pack("<HH", identifier, len(value)) + value for identifier, value in pairs)
    return out + bytes(4)


def ntlm_negotiate(flags):
    return b"NTLMSSP\x00" + struct.pack("<II", 1, flags) + bytes(16) + NTLM_VERSION


def ntlm_challenge(client_flags, server_challenge, timestamp, key_exchange):
    """The CHALLENGE message of this server."""
    flags = (client_flags & NTLM_CLIENT_FLAGS) | NTLM_SERVER_ADDED
    if not key_exchange:
        flags &= ~NTLM_KEY_EXCHANGE
    target = utf16("FAKESERVER")
    pairs = [(2, utf16("FAKE")), (1, utf16("FAKESERVER")), (4, utf16("fake.test")),
             (3, utf16("fakeserver.fake.test"))]
    if timestamp is not None:
        pairs.append((7, struct.pack("<Q", timestamp)))
    info = av_bytes(pairs)
    head = b"NTLMSSP\x00" + struct.pack("<IHHI", 2, len(target), len(target), 56)
    head += struct.pack("<I", flags) + server_challenge + bytes(8)
    head += struct.pack("<HHI", len(info), len(info), 56 + len(target)) + NTLM_VERSION
    return head + target + info


def ntlm_challenge_read(message):
    """The flags, the server challenge and the AV pairs of a CHALLENGE."""
    need(len(message) >= 48 and message[:8] == b"NTLMSSP\x00", "NTLM: not a message")
    need(struct.unpack_from("<I", message, 8)[0] == 2, "NTLM: not a CHALLENGE")
    flags = struct.unpack_from("<I", message, 20)[0]
    return flags, message[24:32], av_pairs(ntlm_field(message, 40))


def ntlm_session_key(flags, base_key, encrypted_key):
    """The key of the session from the SessionBaseKey and what was sent."""
    if flags & NTLM_KEY_EXCHANGE and flags & (NTLM_SIGN | NTLM_SEAL):
        need(len(encrypted_key) == 16, "NTLM: session key size")
        return rc4(base_key, encrypted_key)
    return base_key


def ntlm_authenticate_message(flags, lm, nt, domain, user, workstation, key, mic):
    """The AUTHENTICATE message; the fields follow the fixed part in this order."""
    values = [utf16(domain), utf16(user), utf16(workstation), lm, nt, key]
    offsets = []
    position = 88
    for value in values:
        offsets.append(position)
        position += len(value)
    order = [3, 4, 0, 1, 2, 5]
    head = b"NTLMSSP\x00" + struct.pack("<I", 3)
    for index in order:
        size = len(values[index])
        head += struct.pack("<HHI", size, size, offsets[index])
    head += struct.pack("<I", flags) + NTLM_VERSION + mic
    return head + b"".join(values)


def ntlm_authenticate_read(message):
    need(len(message) >= 64 and message[:8] == b"NTLMSSP\x00", "NTLM: not a message")
    need(struct.unpack_from("<I", message, 8)[0] == 3, "NTLM: not an AUTHENTICATE")
    flags = struct.unpack_from("<I", message, 60)[0]
    found = {"flags": flags}
    for name, position in (("lm", 12), ("nt", 20), ("domain", 28), ("user", 36), ("workstation", 44), ("key", 52)):
        found[name] = ntlm_field(message, position)
    found["mic"] = message[72:88]
    return found


def ntlm_signature(session_key, flags, to_server, data, sequence=0):
    """The 16 bytes that sign data as message number sequence in one direction."""
    direction = b"client-to-server" if to_server else b"server-to-client"
    sign_key = hashlib.md5(session_key + b"session key to " + direction + b" signing key magic constant\x00").digest()
    size = 16 if flags & NTLM_128 else 7 if flags & NTLM_56 else 5
    seal_key = hashlib.md5(session_key[:size] + b"session key to " + direction + b" sealing key magic constant\x00").digest()
    check = hmac_md5(sign_key, struct.pack("<I", sequence) + data)[:8]
    if flags & NTLM_KEY_EXCHANGE:
        check = rc4(seal_key, check)
    return struct.pack("<I", 1) + check + struct.pack("<I", sequence)


# ---------------------------------------------------------------- wire

HEADER = struct.Struct("<4sHHIHHIIQIIQ16s")


class Header:
    """The 64 bytes in front of every message."""

    def __init__(self, command=0, message_id=0, charge=1, credits=0, flags=0, status=0,
                 next_offset=0, tree=0, session=0, async_id=0):
        self.magic = b"\xfeSMB"
        self.size = 64
        self.charge = charge
        self.status = status
        self.command = command
        self.credits = credits
        self.flags = flags
        self.next_offset = next_offset
        self.message_id = message_id
        self.tree = tree
        self.session = session
        self.async_id = async_id
        self.signature = bytes(16)

    @staticmethod
    def read(data):
        need(len(data) >= 64, "message shorter than a header")
        header = Header()
        (header.magic, header.size, header.charge, header.status, header.command,
         header.credits, header.flags, header.next_offset, header.message_id,
         reserved, header.tree, header.session, header.signature) = HEADER.unpack_from(data)
        need(header.magic == b"\xfeSMB" and header.size == 64, "header magic or StructureSize")
        if header.flags & FLAG_ASYNC:
            header.async_id = reserved | (header.tree << 32)
            header.tree = 0
        return header

    def write(self):
        reserved = 0
        tree = self.tree
        if self.flags & FLAG_ASYNC:
            reserved = self.async_id & 0xFFFFFFFF
            tree = self.async_id >> 32
        return HEADER.pack(self.magic, self.size, self.charge, self.status, self.command,
                           self.credits, self.flags, self.next_offset, self.message_id,
                           reserved, tree, self.session, self.signature)


class Request:
    """One message as it arrived."""

    def __init__(self, header, message, sealed):
        self.header = header
        self.message = message
        self.body = message[64:]
        self.sealed = sealed
        self.signed = bool(header.flags & FLAG_SIGNED)
        self.related = bool(header.flags & FLAG_RELATED)

    @property
    def name(self):
        return COMMAND_NAMES.get(self.header.command, "%x" % self.header.command)


def error_body():
    return struct.pack("<HBBI", 9, 0, 0, 0) + b"\x00"


def payload_slice(message, offset, size, minimum, text):
    """The bytes a position and length in a message name, checked."""
    if size == 0:
        return b""
    need(offset >= minimum and offset + size <= len(message), text + " outside the message")
    return message[offset:offset + size]


def payload_size(name, body):
    """The bytes a request carries or asks for, for the check of the charge."""
    if name == "READ" or name == "WRITE":
        return struct.unpack_from("<I", body, 4)[0]
    if name == "IOCTL":
        carried = struct.unpack_from("<I", body, 28)[0]
        answered = struct.unpack_from("<I", body, 32)[0] + struct.unpack_from("<I", body, 44)[0]
        return max(carried, answered)
    if name == "QUERY_DIRECTORY":
        return struct.unpack_from("<I", body, 28)[0]
    return 0


# The bytes of each request body that are fixed, before any variable part.
FIXED_SIZES = {
    "NEGOTIATE": 36, "SESSION_SETUP": 24, "LOGOFF": 4, "TREE_CONNECT": 8,
    "TREE_DISCONNECT": 4, "CREATE": 56, "CLOSE": 24, "FLUSH": 24, "READ": 48,
    "WRITE": 48, "IOCTL": 56, "CANCEL": 4, "ECHO": 4, "QUERY_DIRECTORY": 32,
    "QUERY_INFO": 40, "SET_INFO": 32,
}


# ---------------------------------------------------------------- faults

class Faults:
    """The faults asked for; each counts the answers it could spoil."""

    def __init__(self, texts):
        self.entries = []
        for text in texts:
            name, command, number = parse_fault(text)
            self.entries.append({"name": name, "command": command, "number": number, "seen": 0})
        self.lock = threading.Lock()

    def hit(self, name, command, log=None, connection=0):
        """Whether the answer being made to command is the one the fault named."""
        with self.lock:
            for entry in self.entries:
                if entry["name"] != name or entry["command"] != command:
                    continue
                entry["seen"] += 1
                if entry["seen"] == entry["number"]:
                    if log is not None:
                        log("fault %d %s" % (connection, name))
                    return True
        return False


def parse_fault(text):
    """NAME[@COMMAND][:N] as (name, command, number); raises ValueError."""
    number = 1
    if ":" in text:
        text, _, count = text.rpartition(":")
        number = int(count)
    name, _, command = text.partition("@")
    if name not in FAULTS or number < 1:
        raise ValueError("unknown fault " + name)
    command = command or FAULTS[name]
    if command not in COMMANDS:
        raise ValueError("unknown command " + command)
    return name, command, number


# ---------------------------------------------------------------- server

class Options:
    """What a server is started with."""

    def __init__(self):
        self.shares = {}
        self.users = {}
        self.log = None
        self.guest = False
        self.anonymous = False
        self.dialect = 0x311
        self.dialect_min = 0x210
        self.ciphers = [2, 4, 1, 3]
        self.signings = [2, 1, 0]
        self.require_signing = False
        self.encrypt_session = False
        self.encrypt_share = False
        self.credits = 512
        self.max_io = 1048576
        self.large_mtu = True
        self.validate_status = 0
        self.login_status = None
        self.negotiate_status = None
        self.timestamp = True
        self.key_exchange = True
        self.blob = "init2"
        self.seed = None
        self.faults = []


class Session:
    """One login, from its first SESSION_SETUP on."""

    def __init__(self, identifier, connection):
        self.identifier = identifier
        self.connection = connection
        self.established = False
        self.deleted = False
        self.kind = None
        self.name = ""
        self.keys = None
        self.encrypt = False
        self.preauth = bytes(64)
        self.challenge = None
        self.negotiate = None
        self.mechanisms = None
        self.server_challenge = None
        self.nonce = 0
        self.trees = {}


class Tree:
    """One share a session is connected to."""

    def __init__(self, share, encrypted):
        self.share = share
        self.encrypted = encrypted


class Server:
    """The listening socket, the sessions and what every connection shares."""

    def __init__(self, options):
        self.options = options
        self.faults = Faults(options.faults)
        self.lines = []
        self.lock = threading.RLock()
        self.log_lock = threading.Lock()
        self.sessions = {}
        self.connections = []
        self.stopping = False
        self.count = 0
        self.random = random.Random(options.seed) if options.seed is not None else None
        self.guid = self.random_bytes(16)
        self.log_file = None
        self.listener = None
        self.thread = None
        self.port = 0

    def random_bytes(self, size):
        if self.random is None:
            return os.urandom(size)
        with self.log_lock:
            return bytes(self.random.getrandbits(8) for _ in range(size))

    def now(self):
        if self.options.seed is not None:
            return FIXED_FILETIME
        return (time.time_ns() // 100) + 11644473600 * 10000000

    def log(self, line):
        with self.log_lock:
            self.lines.append(line)
            if self.log_file is not None:
                self.log_file.write(line + "\n")
                self.log_file.flush()

    def start(self):
        if self.options.log:
            self.log_file = open(self.options.log, "a", encoding="utf-8")
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(16)
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self.accept_loop, daemon=True)
        self.thread.start()
        return self.port

    def accept_loop(self):
        while not self.stopping:
            ready, _, _ = select.select([self.listener], [], [], 0.05)
            if not ready:
                continue
            try:
                sock, _ = self.listener.accept()
            except OSError:
                return
            self.count += 1
            connection = Connection(self, sock, self.count)
            self.connections.append(connection)
            connection.thread.start()

    def stop(self):
        self.stopping = True
        if self.thread is not None:
            self.thread.join(5)
        for connection in self.connections:
            connection.close()
        for connection in self.connections:
            connection.thread.join(5)
        if self.listener is not None:
            self.listener.close()
        if self.log_file is not None:
            self.log_file.close()

    def violations(self):
        with self.log_lock:
            return [line for line in self.lines if line.startswith("violation ")]


class Connection:
    """One client connection: its negotiation, its credit window and its thread."""

    def __init__(self, server, sock, number):
        self.server = server
        self.options = server.options
        self.sock = sock
        self.number = number
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.buffer = b""
        self.negotiated = False
        self.dialect = 0
        self.cipher = 0
        self.signing = SIGNING_HMAC
        self.preauth = bytes(64)
        self.client_negotiate = None
        self.real_answer = None
        self.window = {0}
        self.next_id = 1
        self.in_flight = 0
        self.no_credit = False
        self.expired = False
        self.async_count = 0
        self.tree_count = 0
        self.later = []
        self.closed = False

    def close(self):
        self.closed = True
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass

    def log(self, line):
        self.server.log(line)

    def run(self):
        self.log("connect %d" % self.number)
        try:
            self.serve()
        except Violation as error:
            self.log("violation %d %s" % (self.number, error))
        except Cut:
            pass
        except OSError:
            pass
        except Exception as error:
            # A defect of this server: it is shown, and counts as a violation so that no test passes over it.
            self.log("violation %d server: %s" % (self.number, type(error).__name__))
            traceback.print_exc()
        finally:
            self.log("end %d window=%d" % (self.number, len(self.window)))
            self.sock.close()

    def serve(self):
        while not self.closed and not self.server.stopping:
            timeout = 0.05
            if self.later:
                timeout = max(0.0, min(timeout, self.later[0][0] - time.monotonic()))
            ready, _, _ = select.select([self.sock], [], [], timeout)
            self.send_due()
            if not ready:
                continue
            data = self.sock.recv(65536)
            if not data:
                return
            self.buffer += data
            while len(self.buffer) >= 4:
                need(self.buffer[0] == 0, "frame type byte")
                size = int.from_bytes(self.buffer[1:4], "big")
                need(FRAME_MINIMUM <= size <= FRAME_MAXIMUM, "frame length %d" % size)
                if len(self.buffer) < 4 + size:
                    break
                frame = self.buffer[4:4 + size]
                self.buffer = self.buffer[4 + size:]
                with self.server.lock:
                    self.handle_frame(frame)

    def send_due(self):
        while self.later and self.later[0][0] <= time.monotonic():
            _, charge, data, line = self.later.pop(0)
            self.in_flight -= charge
            self.log(line)
            self.send(data)

    def send(self, data):
        self.sock.sendall(data)

    def send_frame(self, frame):
        self.send(b"\x00" + len(frame).to_bytes(3, "big") + frame)

    def handle_frame(self, frame):
        sealed = frame[:4] == b"\xfdSMB"
        session_of_frame = None
        if sealed:
            need(len(frame) >= 52, "transform too short")
            identifier = struct.unpack_from("<Q", frame, 44)[0]
            session_of_frame = self.server.sessions.get(identifier)
            need(session_of_frame is not None, "unknown session of an encrypted frame")
            need(session_of_frame.keys is not None and self.cipher != 0, "encrypted frame without keys")
            _, frame = unseal(self.cipher, session_of_frame.keys[1], frame)
        position = 0
        while True:
            message = frame[position:]
            header = Header.read(message)
            if header.next_offset:
                need(header.next_offset % 8 == 0 and 64 <= header.next_offset < len(message), "NextCommand")
                message = message[:header.next_offset]
            if sealed:
                need(header.session == session_of_frame.identifier, "session id inside an encrypted frame")
            self.handle(Request(header, message, sealed))
            if not header.next_offset:
                return
            position += header.next_offset

    def handle(self, request):
        header = request.header
        name = request.name
        need(not header.flags & FLAG_RESPONSE, "request with the response flag")
        self.log("request %d %s mid=%d charge=%d credits=%d signed=%d sealed=%d related=%d tree=%d size=%d" % (
            self.number, name, header.message_id, header.charge, header.credits, request.signed,
            request.sealed, request.related, header.tree, len(request.message)))
        if not self.negotiated:
            need(name == "NEGOTIATE", "first message is not NEGOTIATE")
        else:
            need(name != "NEGOTIATE", "second NEGOTIATE")
        if name != "CANCEL":
            self.take_credits(header)
        self.check_body(request)

        # CANCEL has no answer; its signature is checked like any other.
        session = self.find_session(request)
        status = self.check_protection(request, session) if session is not None else None
        if name == "CANCEL":
            return
        if name != "NEGOTIATE" and name != "SESSION_SETUP":
            need(session is not None, "request before SESSION_SETUP")
            need(session.established or session.deleted, "request before the login ended")
        if self.server.faults.hit("cut-before", name, self.log, self.number):
            raise Cut()
        if session is not None and session.deleted:
            status = STATUS["USER_SESSION_DELETED"]
        if status is None and name in TREE_COMMANDS:
            need(header.tree in session.trees, "unknown tree")
        if status is None:
            status, body = getattr(self, "do_" + name, self.do_other)(request, session)
        else:
            body = error_body()
        if self.server.faults.hit("cut-after", name, self.log, self.number):
            raise Cut()
        self.answer(request, session, status, body)

    def take_credits(self, header):
        charge = header.charge or 1
        wanted = range(header.message_id, header.message_id + charge)
        need(all(number in self.window for number in wanted), "message id %d is not in the window" % header.message_id)
        self.window.difference_update(wanted)
        self.in_flight += charge

    def check_body(self, request):
        name = request.name
        body = request.body
        if name not in FIXED_SIZES:
            return
        need(len(body) >= FIXED_SIZES[name], name + " body too short")
        need(struct.unpack_from("<H", body, 0)[0] == REQUEST_SIZES[name], name + " StructureSize")
        size = payload_size(name, body)
        if not self.options.large_mtu:
            need(size <= 65536, "more than 64 KiB without LARGE_MTU")
        if size:
            need((request.header.charge or 1) >= (size - 1) // 65536 + 1, "credit charge too small for " + name)

    def find_session(self, request):
        name = request.name
        identifier = request.header.session
        if name == "NEGOTIATE" or (name == "SESSION_SETUP" and identifier == 0):
            return None
        need(identifier != 0, "request before SESSION_SETUP")
        session = self.server.sessions.get(identifier)
        need(session is not None, "unknown session")
        need(session.connection is self or session.deleted, "session of another connection")
        return session

    def check_protection(self, request, session):
        """Checks signature and encryption; a status refuses the request."""
        if request.name == "SESSION_SETUP":
            return None
        header = request.header
        if session.keys is None:
            need(not request.sealed, "encrypted request on a guest or anonymous session")
            need(not request.signed, "signed request without a key")
            if self.options.require_signing:
                return STATUS["ACCESS_DENIED"]
            return None
        if request.sealed:
            return None
        if request.signed:
            need(signature_is_right(self.signing, session.keys[0], request.message), "wrong signature of " + request.name)
        tree = session.trees.get(header.tree)
        if session.encrypt or (tree is not None and tree.encrypted and request.name in TREE_COMMANDS):
            return STATUS["ACCESS_DENIED"]
        if not request.signed:
            if request.name == "TREE_CONNECT" and self.dialect == 0x311:
                raise Violation("TREE_CONNECT neither signed nor encrypted")
            if self.options.require_signing:
                return STATUS["ACCESS_DENIED"]
        return None

    def grant(self, header):
        """The credits this answer gives, which join the window."""
        if self.no_credit:
            return 0
        room = self.options.credits - len(self.window) - self.in_flight
        count = max(0, min(max(header.credits, 1), room))
        if not count and not self.window and not self.in_flight:
            count = 1
        self.window.update(range(self.next_id, self.next_id + count))
        self.next_id += count
        return count

    def answer(self, request, session, status, body):
        header = request.header
        name = request.name
        faults = self.server.faults
        if faults.hit("no-credit", name, self.log, self.number):
            self.no_credit = True
        if faults.hit("expire", name, self.log, self.number):
            self.expired = True
        if self.expired and name != "NEGOTIATE" and name != "SESSION_SETUP":
            status = STATUS["NETWORK_SESSION_EXPIRED"]
            body = error_body()
        if faults.hit("pending", name, self.log, self.number):
            self.answer_pending(request, session, status, body)
            return

        self.in_flight -= header.charge or 1
        reply = Header(command=header.command, message_id=header.message_id, charge=header.charge or 1,
                       flags=FLAG_RESPONSE | (header.flags & FLAG_RELATED), status=status,
                       tree=header.tree, session=session.identifier if session else header.session)
        reply.credits = self.grant(header)
        if name == "SESSION_SETUP" and session is None:
            reply.session = self.pending_session
        if name == "TREE_CONNECT" and status == STATUS["SUCCESS"]:
            reply.tree = self.new_tree
        self.send_reply(request, session, reply, body)
        if name == "LOGOFF" and status == STATUS["SUCCESS"]:
            session.deleted = True
            self.server.sessions.pop(session.identifier, None)

    def answer_pending(self, request, session, status, body):
        header = request.header
        self.async_count += 1
        interim = Header(command=header.command, message_id=header.message_id, charge=header.charge or 1,
                         flags=FLAG_RESPONSE | FLAG_ASYNC, status=STATUS["PENDING"],
                         session=header.session, async_id=self.async_count)
        interim.credits = self.grant(header)
        self.send_reply(request, session, interim, error_body(), signing=False)
        final = Header(command=header.command, message_id=header.message_id, charge=header.charge or 1,
                       flags=FLAG_RESPONSE | FLAG_ASYNC, status=status, session=header.session,
                       async_id=self.async_count)
        data = self.make_frame(request, session, final, body, True)
        line = self.answer_line(request, final)
        self.later.append((time.monotonic() + ASYNC_DELAY, header.charge or 1, data, line))

    def send_reply(self, request, session, reply, body, signing=True):
        data = self.make_frame(request, session, reply, body, signing)
        self.log(self.answer_line(request, reply))
        self.send(data)

    def answer_line(self, request, reply):
        return "answer %d %s mid=%d status=%08x credits=%d signed=%d sealed=%d" % (
            self.number, request.name, request.header.message_id, reply.status, reply.credits,
            self.last_signed, self.last_sealed)

    def make_frame(self, request, session, reply, body, signing):
        """The bytes on the wire of one answer, with the faults applied."""
        name = request.name
        faults = self.server.faults
        keys = session.keys if session is not None else None
        sealed = request.sealed
        setup_done = name == "SESSION_SETUP" and reply.status == STATUS["SUCCESS"]
        wants_signature = signing and keys is not None and (request.signed or setup_done) and not sealed

        if faults.hit("unknown-message", name, self.log, self.number):
            reply.message_id += 1000000
        if faults.hit("wrong-command", name, self.log, self.number):
            reply.command = COMMANDS["LOGOFF"]
        if name == "TREE_CONNECT" and reply.status == STATUS["SUCCESS"] and faults.hit("short-body", name, self.log, self.number):
            body = body[:8]
        if faults.hit("bad-next", name, self.log, self.number):
            reply.next_offset = 12
        if name == "SESSION_SETUP" and setup_done:
            if faults.hit("guest-flag", name, self.log, self.number):
                body = body[:2] + struct.pack("<H", SESSION_GUEST) + body[4:]
                wants_signature = False
            if faults.hit("null-flag", name, self.log, self.number):
                body = body[:2] + struct.pack("<H", SESSION_NULL) + body[4:]
                wants_signature = False
        if name == "SESSION_SETUP" and faults.hit("bad-offset", name, self.log, self.number):
            body = body[:4] + struct.pack("<H", 0xFFF0) + body[6:]
        if wants_signature and faults.hit("unsigned", name, self.log, self.number):
            wants_signature = False

        message = reply.write() + body
        signed = False
        if wants_signature:
            message = signed_message(self.signing, keys[0], message)
            signed = True
            if faults.hit("bad-signature", name, self.log, self.number):
                message = message[:63] + bytes([message[63] ^ 1]) + message[64:]
        if name == "SESSION_SETUP" and reply.status == STATUS["MORE_PROCESSING_REQUIRED"]:
            self.preauth_session.preauth = preauth(self.preauth_session.preauth, message)
        if name == "NEGOTIATE" and reply.status == STATUS["SUCCESS"]:
            self.preauth = preauth(self.preauth, message)

        out_sealed = False
        if sealed and keys is not None:
            if not faults.hit("unsealed", name, self.log, self.number):
                identifier = session.identifier
                if faults.hit("wrong-session", name, self.log, self.number):
                    identifier += 1
                session.nonce += 1
                message = seal(self.cipher, keys[2], struct.pack("<Q", session.nonce), identifier, message)
                out_sealed = True
                if faults.hit("bad-tag", name, self.log, self.number):
                    message = message[:19] + bytes([message[19] ^ 1]) + message[20:]
        self.last_signed = signed
        self.last_sealed = out_sealed

        if faults.hit("huge-length", name, self.log, self.number):
            return b"\x00\xff\xff\xff" + bytes(64)
        if faults.hit("short-frame", name, self.log, self.number):
            return b"\x00\x00\x00\x3f" + bytes(63)
        return b"\x00" + len(message).to_bytes(3, "big") + message

    # -------------------------------------------------------- commands

    def do_other(self, request, session):
        return STATUS["NOT_SUPPORTED"], error_body()

    def do_NEGOTIATE(self, request, session):
        body = request.body
        count, security, _, capabilities = struct.unpack_from("<HHHI", body, 2)
        need(count > 0 and len(body) >= 36 + 2 * count, "NEGOTIATE dialects")
        dialects = list(struct.unpack_from("<%dH" % count, body, 36))
        self.client_negotiate = {
            "security": security, "capabilities": capabilities, "guid": body[12:28], "dialects": dialects}
        self.negotiated = True
        hashed = request.message
        if self.server.faults.hit("tampered-negotiate", "NEGOTIATE", self.log, self.number):
            hashed = hashed[:76] + bytes([hashed[76] ^ 0xFF]) + hashed[77:]
        self.preauth = preauth(bytes(64), hashed)
        if self.options.negotiate_status is not None:
            return self.options.negotiate_status, error_body()

        # The newest dialect both speak; the value VALIDATE answers with comes from the real list.
        common = [d for d in dialects if self.options.dialect_min <= d <= self.options.dialect]
        if not common:
            return STATUS["NOT_SUPPORTED"], error_body()
        real = max(common)
        downgraded = self.server.faults.hit("downgrade-210", "NEGOTIATE", self.log, self.number)
        chosen = 0x210 if downgraded else real
        self.dialect = chosen
        self.real_answer = (self.capabilities(real, capabilities), real)

        contexts = []
        if chosen == 0x311:
            contexts = self.negotiate_contexts(request)
        self.signing = SIGNING_HMAC if chosen == 0x210 else SIGNING_CMAC
        self.cipher = 0
        if chosen in (0x300, 0x302) and self.capabilities(chosen, capabilities) & 0x40:
            self.cipher = 1
        for kind, data in contexts:
            if kind == 2:
                self.cipher = struct.unpack_from("<H", data, 2)[0]
            elif kind == 8:
                self.signing = struct.unpack_from("<H", data, 2)[0]

        dialect = chosen
        if self.server.faults.hit("dialect-outside", "NEGOTIATE", self.log, self.number):
            dialect = 0x2FF
        if self.server.faults.hit("two-preauth", "NEGOTIATE", self.log, self.number):
            contexts = contexts[:1] + contexts
        if self.server.faults.hit("no-preauth", "NEGOTIATE", self.log, self.number):
            contexts = [item for item in contexts if item[0] != 1]
        if self.server.faults.hit("cipher-outside", "NEGOTIATE", self.log, self.number):
            contexts = [(2, struct.pack("<HH", 1, 9)) if item[0] == 2 else item for item in contexts]

        blob = self.negotiate_blob()
        offset = 0
        tail = blob
        if contexts:
            offset = (128 + len(blob) + 7) // 8 * 8
            tail += bytes(offset - 128 - len(blob))
            for index, (kind, data) in enumerate(contexts):
                entry = struct.pack("<HHI", kind, len(data), 0) + data
                if index + 1 < len(contexts):
                    entry += bytes((-len(entry)) % 8)
                tail += entry
        maximum = 65536 if not self.options.large_mtu else self.options.max_io
        reply = struct.pack("<HHHH", 65, 3 if self.options.require_signing else 1, dialect, len(contexts))
        reply += self.server.guid
        reply += struct.pack("<IIIIQQ", self.capabilities(chosen, capabilities), maximum, maximum, maximum,
                             self.server.now(), 0)
        reply += struct.pack("<HHI", 128, len(blob), offset) + tail
        return STATUS["SUCCESS"], reply

    def capabilities(self, dialect, client):
        value = 4 if self.options.large_mtu else 0
        if dialect in (0x300, 0x302) and 1 in self.options.ciphers and client & 0x40:
            value |= 0x40
        return value

    def negotiate_blob(self):
        if self.options.blob == "empty":
            return b""
        if self.options.blob == "junk":
            return b"\xff" * 16
        if self.options.blob == "no-ntlm":
            return spnego_write_init2([KERBEROS_OID])
        return spnego_write_init2([NTLM_OID])

    def negotiate_contexts(self, request):
        """Reads the client's contexts and makes the answer's."""
        body = request.body
        offset, count = struct.unpack_from("<IH", body, 28)
        need(count <= 32, "too many negotiate contexts")
        offered = {}
        position = offset
        for _ in range(count):
            need(position % 8 == 0 and position >= 64 and position + 8 <= len(request.message), "negotiate context position")
            kind, size = struct.unpack_from("<HH", request.message, position)
            data = payload_slice(request.message, position + 8, size, 64, "negotiate context")
            offered[kind] = data
            position += 8 + size
            position = (position + 7) // 8 * 8
        need(1 in offered, "NEGOTIATE 3.1.1 without PREAUTH_INTEGRITY")
        out = [(1, struct.pack("<HHH", 1, 32, 1) + self.server.random_bytes(32))]
        if 2 in offered:
            ciphers = self.read_list(offered[2], "ENCRYPTION")
            chosen = next((c for c in self.options.ciphers if c in ciphers), 0)
            out.append((2, struct.pack("<HH", 1, chosen)))
        if 8 in offered and self.options.signings:
            signings = self.read_list(offered[8], "SIGNING")
            chosen = next((s for s in self.options.signings if s in signings), None)
            if chosen is not None:
                out.append((8, struct.pack("<HH", 1, chosen)))
        return out

    def read_list(self, data, text):
        need(len(data) >= 2, text + " context")
        count = struct.unpack_from("<H", data, 0)[0]
        need(len(data) >= 2 + 2 * count, text + " context")
        return struct.unpack_from("<%dH" % count, data, 2)

    def do_SESSION_SETUP(self, request, session):
        body = request.body
        offset, size = struct.unpack_from("<HH", body, 12)
        previous = struct.unpack_from("<Q", body, 16)[0]
        blob = payload_slice(request.message, offset, size, 88, "security blob")
        if session is None:
            return self.setup_challenge(request, blob)
        self.preauth_session = session
        need(not session.established, "authentication again on the same connection")
        session.preauth = preauth(session.preauth, request.message)
        if self.server.faults.hit("setup-loop", "SESSION_SETUP", self.log, self.number):
            return STATUS["MORE_PROCESSING_REQUIRED"], self.setup_body(0, spnego_write_response(1, session.challenge, None, NTLM_OID))
        return self.setup_verify(request, session, blob, previous)

    def setup_body(self, flags, blob):
        return struct.pack("<HHHH", 9, flags, 72, len(blob)) + blob

    def setup_challenge(self, request, blob):
        mechanisms, has_ntlm, token = spnego_read_init(blob)
        need(has_ntlm and token is not None, "SPNEGO without an NTLM token")
        need(len(token) >= 16 and token[:8] == b"NTLMSSP\x00", "NTLM NEGOTIATE")
        need(struct.unpack_from("<I", token, 8)[0] == 1, "NTLM NEGOTIATE type")
        identifier = 0
        while identifier == 0 or identifier in self.server.sessions:
            identifier = int.from_bytes(self.server.random_bytes(8), "little")
        session = Session(identifier, self)
        session.negotiate = token
        session.mechanisms = mechanisms
        session.preauth = preauth(self.preauth, request.message)
        session.server_challenge = self.server.random_bytes(8)
        session.challenge = ntlm_challenge(struct.unpack_from("<I", token, 12)[0], session.server_challenge,
                                           self.server.now() if self.options.timestamp else None,
                                           self.options.key_exchange)
        self.server.sessions[identifier] = session
        self.pending_session = identifier
        self.preauth_session = session
        response = spnego_write_response(1, session.challenge, None, NTLM_OID)
        return STATUS["MORE_PROCESSING_REQUIRED"], self.setup_body(0, response)

    def setup_verify(self, request, session, blob, previous):
        response = spnego_read_response(blob)
        need(response["token"] is not None, "SPNEGO without an AUTHENTICATE")
        if self.options.login_status is not None:
            return self.refuse_login(session, self.options.login_status)
        token = response["token"]
        message = ntlm_authenticate_read(token)
        flags = message["flags"]
        user = from_utf16(message["user"], "user name")
        domain = from_utf16(message["domain"], "domain name")
        spn = "-"
        key = None
        final_mic = None
        if flags & NTLM_ANONYMOUS and user == "":
            if not self.options.anonymous:
                return self.refuse_login(session, STATUS["ACCESS_DENIED"])
            kind = "anonymous"
        else:
            password = next((p for n, p in self.options.users.items() if n.upper() == user.upper()), None)
            if password is None:
                if not self.options.guest:
                    return self.refuse_login(session, STATUS["LOGON_FAILURE"])
                kind = "guest"
            else:
                response_key = ntowf_v2(nt_hash(password), user, domain)
                proof, proof_blob = message["nt"][:16], message["nt"][16:]
                if len(proof_blob) < 28 or not hmac.compare_digest(
                        hmac_md5(response_key, session.server_challenge + proof_blob), proof):
                    return self.refuse_login(session, STATUS["LOGON_FAILURE"])
                base_key = hmac_md5(response_key, proof)
                key = ntlm_session_key(flags, base_key, message["key"])
                pairs = dict(av_pairs(proof_blob[28:]))
                target = pairs.get(9)
                need(target is not None, "AUTHENTICATE without a target name")
                spn = from_utf16(target, "target name")
                need(spn.startswith("cifs/"), "target name is not cifs/")
                need(6 not in pairs or len(pairs[6]) == 4, "AV flags size")
                if 6 in pairs and struct.unpack("<I", pairs[6])[0] & 2:
                    checked = token[:72] + bytes(16) + token[88:]
                    need(hmac.compare_digest(hmac_md5(key, session.negotiate + session.challenge + checked), message["mic"]),
                         "NTLM MIC")
                if response["mic"] is not None:
                    need(hmac.compare_digest(ntlm_signature(key, flags, True, session.mechanisms), response["mic"]),
                         "mechListMIC")
                    final_mic = ntlm_signature(key, flags, False, session.mechanisms)
                kind = "account"
        if self.options.require_signing and kind != "account":
            return self.refuse_login(session, STATUS["ACCESS_DENIED"])

        session.established = True
        session.kind = kind
        session.name = user
        session_flags = 0
        if kind == "guest":
            session_flags = SESSION_GUEST
        elif kind == "anonymous":
            session_flags = SESSION_NULL
        else:
            session.keys = session_keys(self.dialect, self.cipher, key, session.preauth)
            if self.options.encrypt_session:
                session.encrypt = True
                session_flags = SESSION_ENCRYPT
        if previous and session.keys is not None:
            old = self.server.sessions.get(previous)
            if old is not None and old.connection is not self and old.keys is not None and old.name.upper() == user.upper():
                old.deleted = True
        self.log("login %d %s %s dialect=%04x cipher=%d signing=%d spn=%s" % (
            self.number, user or "-", kind, self.dialect, self.cipher, self.signing, spn))
        answer = spnego_write_response(0, None, final_mic)
        return STATUS["SUCCESS"], self.setup_body(session_flags, answer)

    def refuse_login(self, session, status):
        self.server.sessions.pop(session.identifier, None)
        return status, error_body()

    def do_LOGOFF(self, request, session):
        return STATUS["SUCCESS"], struct.pack("<HH", 4, 0)

    def do_ECHO(self, request, session):
        return STATUS["SUCCESS"], struct.pack("<HH", 4, 0)

    def do_TREE_CONNECT(self, request, session):
        body = request.body
        offset, size = struct.unpack_from("<HH", body, 4)
        path = from_utf16(payload_slice(request.message, offset, size, 72, "tree path"), "tree path")
        parts = path.split("\\")
        if len(parts) != 4 or parts[0] or parts[1]:
            return STATUS["BAD_NETWORK_NAME"], error_body()
        share = parts[3]
        if share.upper() == "IPC$":
            kind, encrypted = 2, False
        else:
            share = next((n for n in self.options.shares if n.upper() == share.upper()), None)
            if share is None:
                return STATUS["BAD_NETWORK_NAME"], error_body()
            kind, encrypted = 1, self.options.encrypt_share
        self.tree_count += 1
        self.new_tree = self.tree_count
        session.trees[self.new_tree] = Tree(share, encrypted)
        share_flags = SHAREFLAG_ENCRYPT if encrypted else 0
        return STATUS["SUCCESS"], struct.pack("<HBBIII", 16, kind, 0, share_flags, 0, 0x001F01FF)

    def do_TREE_DISCONNECT(self, request, session):
        del session.trees[request.header.tree]
        return STATUS["SUCCESS"], struct.pack("<HH", 4, 0)

    def do_IOCTL(self, request, session):
        body = request.body
        code = struct.unpack_from("<I", body, 4)[0]
        if code != FSCTL_VALIDATE_NEGOTIATE_INFO:
            return STATUS["INVALID_DEVICE_REQUEST"], error_body()
        need(self.dialect != 0x311, "VALIDATE_NEGOTIATE_INFO on a 3.1.1 connection")
        offset, size = struct.unpack_from("<II", body, 24)
        data = payload_slice(request.message, offset, size, 120, "IOCTL input")
        need(len(data) >= 24, "VALIDATE_NEGOTIATE_INFO size")
        capabilities, guid, security, count = struct.unpack_from("<I16sHH", data, 0)
        need(len(data) == 24 + 2 * count, "VALIDATE_NEGOTIATE_INFO dialect count")
        dialects = list(struct.unpack_from("<%dH" % count, data, 24))
        sent = self.client_negotiate
        need(capabilities == sent["capabilities"] and guid == sent["guid"] and security == sent["security"]
             and dialects == sent["dialects"], "VALIDATE_NEGOTIATE_INFO differs from the NEGOTIATE")
        if self.options.validate_status:
            return self.options.validate_status, error_body()
        answered, dialect = self.real_answer
        if self.server.faults.hit("validate-mismatch", "IOCTL", self.log, self.number):
            answered ^= 1
        output = struct.pack("<I", answered) + self.server.guid + struct.pack(
            "<HH", 3 if self.options.require_signing else 1, dialect)
        head = struct.pack("<HHI", 49, 0, code) + body[8:24] + struct.pack("<IIIIII", 112, 0, 112, len(output), 0, 0)
        return STATUS["SUCCESS"], head + output


# ---------------------------------------------------------------- client

class Client:
    """A small client for the self test: it checks every answer it gets."""

    def __init__(self, port, user="kei", password="pw", domain="", dialect_min=0x210, dialect_max=0x311,
                 ciphers=(2, 4, 1, 3), signings=(2, 1, 0), anonymous=False, guest_ok=False, encrypt=False,
                 seed=None):
        self.user = user
        self.password = password
        self.domain = domain
        self.dialects = [d for d in (0x210, 0x300, 0x302, 0x311) if dialect_min <= d <= dialect_max]
        self.dialect_max = dialect_max
        self.ciphers = list(ciphers)
        self.signings = list(signings)
        self.anonymous = anonymous
        self.guest_ok = guest_ok
        self.encrypt = encrypt
        self.random = random.Random(seed) if seed is not None else None
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.sent = b""
        self.received = b""
        self.next_id = 0
        self.credit_count = 1
        self.session = 0
        self.keys = None
        self.kind = "account"
        self.encrypting = False
        self.dialect = 0
        self.cipher = 0
        self.signing = SIGNING_HMAC
        self.preauth = bytes(64)
        self.trees = {}
        self.nonce = 0
        self.guid = self.random_bytes(16)
        self.capabilities = 0x44 if dialect_max >= 0x300 else 0
        self.security = 1 if anonymous or guest_ok else 2

    def random_bytes(self, size):
        if self.random is None:
            return os.urandom(size)
        return bytes(self.random.getrandbits(8) for _ in range(size))

    def close(self):
        self.sock.close()

    def read_exact(self, size):
        data = b""
        while len(data) < size:
            part = self.sock.recv(size - len(data))
            if not part:
                raise ClientError("cut")
            data += part
        self.received += data
        return data

    def read_frame(self):
        try:
            prefix = self.read_exact(4)
            size = int.from_bytes(prefix[1:4], "big")
            if size > FRAME_MAXIMUM:
                raise ClientError("length")
            if size < FRAME_MINIMUM:
                raise ClientError("short-frame")
            return self.read_exact(size)
        except ConnectionError:
            raise ClientError("cut")
        except socket.timeout:
            raise ClientError("timeout")

    def send_bytes(self, frame):
        data = b"\x00" + len(frame).to_bytes(3, "big") + frame
        self.sent += data
        try:
            self.sock.sendall(data)
        except OSError:
            raise ClientError("cut")

    def build(self, command, body, tree=0, message_id=None, charge=1, flags=0):
        """One request message, not yet signed or sealed, and its message id."""
        if message_id is None:
            if self.credit_count < 1:
                raise ClientError("credit")
            message_id = self.next_id
            self.next_id += charge
            self.credit_count -= charge
        wanted = charge + max(0, 512 - self.credit_count)
        header = Header(command=COMMANDS[command], message_id=message_id, charge=charge, credits=wanted,
                        flags=flags, tree=tree, session=self.session)
        return header.write() + body, message_id

    def protect(self, message, tree, command, sign_it=None, seal_it=None):
        """Signs or seals a request as the session requires."""
        if self.keys is None or command == "SESSION_SETUP" or command == "NEGOTIATE":
            return message
        if seal_it is None:
            seal_it = self.encrypting or (tree in self.trees and self.trees[tree] & SHAREFLAG_ENCRYPT != 0)
        if seal_it:
            self.nonce += 1
            return seal(self.cipher, self.keys[1], struct.pack("<Q", self.nonce), self.session, message)
        if sign_it is False:
            return message
        return signed_message(self.signing, self.keys[0], message)

    def post(self, command, body, tree=0, **options):
        message, message_id = self.build(command, body, tree, **options)
        frame = self.protect(message, tree, command)
        self.send_bytes(frame)
        return message_id, message, frame[:4] == b"\xfdSMB"

    def receive(self, command, message_id, sealed, check=True):
        """The answer to one request: (header, body, message)."""
        while True:
            frame = self.read_frame()
            was_sealed = frame[:4] == b"\xfdSMB"
            if was_sealed:
                if self.keys is None:
                    raise ClientError("tag")
                if struct.unpack_from("<Q", frame, 44)[0] != self.session:
                    raise ClientError("session")
                try:
                    _, message = unseal(self.cipher, self.keys[2], frame)
                except Violation:
                    raise ClientError("tag")
            else:
                if sealed and command != "SESSION_SETUP":
                    raise ClientError("unsealed")
                message = frame
            try:
                header = Header.read(message)
            except Violation:
                raise ClientError("format")
            if header.next_offset:
                raise ClientError("next")
            if header.command != COMMANDS[command]:
                raise ClientError("command")
            if header.message_id != message_id:
                raise ClientError("message-id")
            self.credit_count += header.credits
            if header.status == STATUS["PENDING"] and header.flags & FLAG_ASYNC:
                continue
            if check and self.keys is not None and not was_sealed and command != "SESSION_SETUP":
                self.check_signature(header, message)
            if header.status == STATUS["NETWORK_SESSION_EXPIRED"]:
                raise ClientError("expired")
            return header, message[64:], message

    def check_signature(self, header, message):
        if not header.flags & FLAG_SIGNED:
            raise ClientError("unsigned")
        if not signature_is_right(self.signing, self.keys[0], message):
            raise ClientError("signature")

    def call(self, command, body, tree=0, expect=0, **options):
        message_id, _, sealed = self.post(command, body, tree, **options)
        header, reply, message = self.receive(command, message_id, sealed)
        if self.credit_count < 1:
            raise ClientError("credit")
        if header.status != expect:
            raise ClientError("status", "%08x" % header.status)
        return header, reply, message

    # -------------------------------------------------------- steps

    def negotiate_body(self):
        body = struct.pack("<HHHHI", 36, len(self.dialects), self.security, 0, self.capabilities) + self.guid
        contexts = []
        if 0x311 in self.dialects:
            salt = self.random_bytes(32)
            contexts.append((1, struct.pack("<HHH", 1, 32, 1) + salt))
            contexts.append((2, struct.pack("<H", len(self.ciphers)) + b"".join(struct.pack("<H", c) for c in self.ciphers)))
            contexts.append((8, struct.pack("<H", len(self.signings)) + b"".join(struct.pack("<H", s) for s in self.signings)))
            contexts.append((5, utf16("127.0.0.1")))
        dialect_bytes = struct.pack("<%dH" % len(self.dialects), *self.dialects)
        offset = 0
        tail = b""
        if contexts:
            offset = (64 + 36 + len(dialect_bytes) + 7) // 8 * 8
            tail = bytes(offset - 64 - 36 - len(dialect_bytes))
            for index, (kind, data) in enumerate(contexts):
                entry = struct.pack("<HHI", kind, len(data), 0) + data
                if index + 1 < len(contexts):
                    entry += bytes((-len(entry)) % 8)
                tail += entry
        return body + struct.pack("<IHH", offset, len(contexts), 0) + dialect_bytes + tail

    def negotiate(self, expect=0):
        message_id, request, sealed = self.post("NEGOTIATE", self.negotiate_body())
        header, body, message = self.receive("NEGOTIATE", message_id, sealed)
        if header.status != expect:
            raise ClientError("status", "%08x" % header.status)
        if expect:
            return
        if len(body) < 64:
            raise ClientError("short-body")
        _, security, dialect, count = struct.unpack_from("<HHHH", body, 0)
        if dialect not in self.dialects:
            raise ClientError("dialect")
        self.dialect = dialect
        self.server_guid = body[8:24]
        self.server_capabilities = struct.unpack_from("<I", body, 24)[0]
        self.server_security = security
        self.server_time = struct.unpack_from("<Q", body, 40)[0]
        offset, size, context_offset = struct.unpack_from("<HHI", body, 56)
        blob = message[offset:offset + size]
        if blob and blob[0] in (0x60, 0xA0):
            _, has_ntlm, _ = spnego_read_init(blob)
            if not has_ntlm:
                raise ClientError("mechanism")
        self.signing = SIGNING_HMAC if dialect == 0x210 else SIGNING_CMAC
        self.cipher = 0
        if dialect in (0x300, 0x302) and self.server_capabilities & 0x40:
            self.cipher = 1
        if dialect == 0x311:
            self.read_contexts(message, context_offset, count)
            self.preauth = preauth(preauth(bytes(64), request), message)
        if self.encrypt and not self.cipher:
            raise ClientError("encryption")

    def read_contexts(self, message, position, count):
        seen = {}
        preauths = 0
        for _ in range(count):
            kind, size = struct.unpack_from("<HH", message, position)
            data = message[position + 8:position + 8 + size]
            preauths += 1 if kind == 1 else 0
            seen[kind] = data
            position += 8 + size
            position = (position + 7) // 8 * 8
        if preauths != 1:
            raise ClientError("preauth")
        if 2 in seen:
            self.cipher = struct.unpack_from("<H", seen[2], 2)[0]
            if self.cipher and self.cipher not in self.ciphers:
                raise ClientError("cipher")
        if 8 in seen:
            self.signing = struct.unpack_from("<H", seen[8], 2)[0]
            if self.signing not in self.signings:
                raise ClientError("signing")

    def setup(self, blob, previous=0):
        body = struct.pack("<HBBIIHHQ", 25, 0, self.security, 0, 0, 88, len(blob), previous) + blob
        message_id, request, sealed = self.post("SESSION_SETUP", body)
        header, reply, message = self.receive("SESSION_SETUP", message_id, sealed)
        return header, reply, message, request

    def security_blob(self, message, body):
        if len(body) < 8:
            raise ClientError("short-body")
        offset, size = struct.unpack_from("<HH", body, 4)
        if offset < 72 or offset + size > len(message):
            raise ClientError("offset")
        return message[offset:offset + size]

    def login(self, previous=0, tamper=None):
        """The two SESSION_SETUP exchanges; tamper spoils the AUTHENTICATE."""
        token = ntlm_negotiate(NTLM_CLIENT_FLAGS)
        header, body, message, request = self.setup(spnego_write_init(token), previous)
        if header.status != STATUS["MORE_PROCESSING_REQUIRED"]:
            raise ClientError("status", "%08x" % header.status)
        self.session = header.session
        response = spnego_read_response(self.security_blob(message, body))
        challenge = response["token"]
        session_preauth = preauth(preauth(self.preauth, request), message)
        authenticate, key, mic = self.authenticate(token, challenge, tamper)
        state = 1
        header, body, message, request = self.setup(spnego_write_response(state, authenticate, mic), previous)
        if header.status == STATUS["MORE_PROCESSING_REQUIRED"]:
            raise ClientError("loop")
        if header.status != STATUS["SUCCESS"]:
            raise ClientError("status", "%08x" % header.status)
        session_preauth = preauth(session_preauth, request)
        answer = self.security_blob(message, body)
        flags = struct.unpack_from("<H", body, 2)[0]
        if flags & (SESSION_GUEST | SESSION_NULL) and not self.anonymous:
            if not self.guest_ok:
                raise ClientError("guest")
        if self.anonymous or flags & (SESSION_GUEST | SESSION_NULL):
            self.kind = "guest" if flags & SESSION_GUEST else "anonymous"
            self.keys = None
            if self.encrypt:
                raise ClientError("encryption")
            return
        self.kind = "account"
        self.keys = session_keys(self.dialect, self.cipher, key, session_preauth)
        if self.dialect >= 0x300 and not header.flags & FLAG_SIGNED:
            raise ClientError("unsigned")
        if header.flags & FLAG_SIGNED:
            self.check_signature(header, message)
        final = spnego_read_response(answer)
        if final["mic"] is not None:
            if final["mic"] != ntlm_signature(key, self.challenge_flags, False, MECHANISMS):
                raise ClientError("mechlist")
        if flags & SESSION_ENCRYPT or self.encrypt:
            if not self.cipher:
                raise ClientError("encryption")
            self.encrypting = True

    def authenticate(self, negotiate, challenge, tamper=None):
        """The AUTHENTICATE message, the session key and the mechListMIC."""
        flags, server_challenge, pairs = ntlm_challenge_read(challenge)
        self.challenge_flags = flags
        flags &= NTLM_CLIENT_FLAGS | NTLM_TARGET_INFO
        if self.anonymous:
            flags |= NTLM_ANONYMOUS
            message = ntlm_authenticate_message(flags, b"\x00", b"", "", "", "CLIENT", b"", bytes(16))
            return message, bytes(16), None
        timestamps = [value for identifier, value in pairs if identifier == 7]
        stamp = struct.unpack("<Q", timestamps[0])[0] if timestamps else self.server_time
        client_challenge = self.random_bytes(8)
        kept = [(i, v) for i, v in pairs if i not in (6, 9, 10)]
        values = [struct.unpack("<I", v)[0] for i, v in pairs if i == 6]
        av_flags = (values[0] if values else 0) | (2 if timestamps else 0)
        if av_flags:
            kept.append((6, struct.pack("<I", av_flags)))
        kept.append((10, bytes(16)))
        if tamper != "no-target":
            kept.append((9, utf16("http/x" if tamper == "wrong-target" else "cifs/127.0.0.1")))
        blob = b"\x01\x01" + bytes(6) + struct.pack("<Q", stamp) + client_challenge + bytes(4) + av_bytes(kept) + bytes(4)
        response_key = ntowf_v2(nt_hash(self.password), self.user, self.domain)
        proof = hmac_md5(response_key, server_challenge + blob)
        base_key = hmac_md5(response_key, proof)
        lm = bytes(24) if timestamps else hmac_md5(response_key, server_challenge + client_challenge) + client_challenge
        encrypted = b""
        key = base_key
        if flags & NTLM_KEY_EXCHANGE and flags & (NTLM_SIGN | NTLM_SEAL):
            key = self.random_bytes(16)
            encrypted = rc4(base_key, key)
        message = ntlm_authenticate_message(flags, lm, proof + blob, self.domain, self.user, "CLIENT", encrypted, bytes(16))
        if timestamps:
            mic = hmac_md5(key, negotiate + challenge + message)
            if tamper == "bad-mic":
                mic = bytes([mic[0] ^ 1]) + mic[1:]
            message = message[:72] + mic + message[88:]
        list_mic = ntlm_signature(key, self.challenge_flags, True, MECHANISMS) if self.challenge_flags & NTLM_SIGN else None
        return message, key, list_mic

    def tree_connect(self, share, expect=0):
        path = utf16("\\\\127.0.0.1\\" + share)
        body = struct.pack("<HHHH", 9, 0, 72, len(path)) + path
        message_id, _, sealed = self.post("TREE_CONNECT", body)
        header, reply, _ = self.receive("TREE_CONNECT", message_id, sealed)
        if header.status != expect:
            raise ClientError("status", "%08x" % header.status)
        if expect:
            return 0
        if len(reply) < 16:
            raise ClientError("short-body")
        self.trees[header.tree] = struct.unpack_from("<I", reply, 4)[0]
        return header.tree

    def validate(self, tree, tamper=False):
        dialects = struct.pack("<%dH" % len(self.dialects), *self.dialects)
        capabilities = self.capabilities ^ (1 if tamper else 0)
        data = struct.pack("<I", capabilities) + self.guid + struct.pack("<HH", self.security, len(self.dialects)) + dialects
        body = struct.pack("<HHI", 57, 0, FSCTL_VALIDATE_NEGOTIATE_INFO) + b"\xff" * 16
        body += struct.pack("<IIIIIIII", 120, len(data), 0, 0, 0, 24, 1, 0) + data
        message_id, _, sealed = self.post("IOCTL", body, tree)
        header, reply, message = self.receive("IOCTL", message_id, sealed)
        if header.status != STATUS["SUCCESS"]:
            raise ClientError("downgrade" if header.status == STATUS["ACCESS_DENIED"] else "status", "%08x" % header.status)
        offset, size = struct.unpack_from("<II", reply, 32)
        out = message[offset:offset + size]
        if size != 24 or len(out) != 24:
            raise ClientError("short-body")
        capabilities, guid, security, dialect = struct.unpack("<I16sHH", out)
        if (capabilities != self.server_capabilities or guid != self.server_guid
                or security != self.server_security or dialect != self.dialect):
            raise ClientError("downgrade")

    def echo(self, expect=0):
        self.call("ECHO", struct.pack("<HH", 4, 0), expect=expect)

    def tree_disconnect(self, tree):
        self.call("TREE_DISCONNECT", struct.pack("<HH", 4, 0), tree)
        del self.trees[tree]

    def logoff(self):
        self.call("LOGOFF", struct.pack("<HH", 4, 0))

    def session_run(self, share="data", echoes=3):
        """NEGOTIATE to LOGOFF, as the engine under test does it."""
        self.negotiate()
        self.login()
        tree = self.tree_connect(share)
        if self.keys is not None and self.dialect_max >= 0x300 and self.dialect != 0x311:
            self.validate(tree)
        for _ in range(echoes):
            self.echo()
        self.tree_disconnect(tree)
        self.logoff()


# ---------------------------------------------------------------- self test

class Checks:
    """Counts the checks of the self test and prints the ones that fail."""

    def __init__(self):
        self.count = 0
        self.failed = 0

    def check(self, name, condition):
        self.count += 1
        if not condition:
            self.failed += 1
            print("FAIL " + name)
        return condition


def read_vectors(path):
    values = {}
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            name, _, text = line.partition(" =")
            values[name] = bytes.fromhex(text.strip())
    return values


def test_vectors(checks, vectors):
    checks.check("md4 empty", md4(b"").hex() == "31d6cfe0d16ae931b73c59d7e0c089c0")
    checks.check("nt hash", nt_hash("Password01!") == vectors["ntlm311.nt_hash"])
    final = {}
    for name, cipher in (("ntlm311", 2), ("gcm311", 2), ("ccm311", 1)):
        value = bytes(64)
        for step in ("negotiate_request", "negotiate_response", "setup1_request", "setup1_response", "setup2_request"):
            value = preauth(value, vectors[name + "." + step])
            checks.check(name + " preauth " + step, value == vectors[name + ".preauth_after_" + step])
        keys = session_keys(0x311, cipher, vectors[name + ".session_key"], value)
        checks.check(name + " keys", keys == (vectors[name + ".signing_key"], vectors[name + ".encryption_key"],
                                               vectors[name + ".decryption_key"]))
        checks.check(name + " final CMAC", signature_is_right(SIGNING_CMAC, vectors[name + ".signing_key"],
                                                              vectors[name + ".setup2_response"]))
        final[name] = value
    for dialect in (0x300, 0x302):
        keys = session_keys(dialect, 1, vectors["kdf300.session_key"], None)
        checks.check("kdf %x" % dialect, keys == (vectors["kdf300.signing_key"], vectors["kdf300.encryption_key"],
                                                  vectors["kdf300.decryption_key"]))
    for name, cipher in (("gcm311", 2), ("ccm311", 1)):
        for kind, key in (("write_request", "encryption_key"), ("write_response", "decryption_key"),
                          ("read_request", "encryption_key"), ("read_response", "decryption_key")):
            frame = vectors["%s.%s_sealed" % (name, kind)]
            try:
                _, plain = unseal(cipher, vectors[name + "." + key], frame)
            except Violation:
                plain = None
            checks.check(name + " unseal " + kind, plain == vectors["%s.%s_plain" % (name, kind)])
    test_vectors_ntlm(checks, vectors)
    test_vectors_aes(checks, vectors)
    test_fixed(checks, vectors, final)


def test_vectors_ntlm(checks, vectors):
    checks.check("mechanisms", MECHANISMS == vectors["ntlm311.mech_types"])
    negotiate = spnego_read_init(vectors["ntlm311.spnego_init"])[2]
    checks.check("spnego init written", spnego_write_init(negotiate) == vectors["ntlm311.spnego_init"])
    challenge = spnego_read_response(vectors["ntlm311.spnego_challenge"])
    token = challenge["token"]
    checks.check("spnego challenge written",
                 spnego_write_response(1, token, None, NTLM_OID) == vectors["ntlm311.spnego_challenge"])
    response = spnego_read_response(vectors["ntlm311.spnego_authenticate"])
    message = ntlm_authenticate_read(response["token"])
    checks.check("spnego authenticate written", spnego_write_response(
        1, response["token"], response["mic"]) == vectors["ntlm311.spnego_authenticate"])
    flags, server_challenge, _ = ntlm_challenge_read(token)
    response_key = ntowf_v2(vectors["ntlm311.nt_hash"], from_utf16(message["user"], "user"),
                            from_utf16(message["domain"], "domain"))
    proof = hmac_md5(response_key, server_challenge + message["nt"][16:])
    checks.check("ntlm proof", proof == message["nt"][:16])
    key = ntlm_session_key(message["flags"], hmac_md5(response_key, proof), message["key"])
    checks.check("ntlm session key", key == vectors["ntlm311.exported_session_key"])
    zeroed = response["token"][:72] + bytes(16) + response["token"][88:]
    checks.check("ntlm MIC", hmac_md5(key, negotiate + token + zeroed) == message["mic"])
    checks.check("mechListMIC to server", ntlm_signature(key, flags, True, MECHANISMS) == response["mic"])
    final = spnego_read_response(vectors["ntlm311.spnego_final"])
    checks.check("mechListMIC to client", ntlm_signature(key, flags, False, MECHANISMS) == final["mic"])
    checks.check("spnego final written", spnego_write_response(0, None, final["mic"]) == vectors["ntlm311.spnego_final"])


def test_vectors_aes(checks, vectors):
    message = vectors["cmac.message"]
    for bits in ("aes128", "aes256"):
        for length in (0, 16, 40, 64):
            checks.check("cmac %s %d" % (bits, length), aes_cmac(
                vectors["cmac.%s.key" % bits], message[:length]) == vectors["cmac.%s.mac_%d" % (bits, length)])
    mac = AESGCM(vectors["aes256.key"][:16]).encrypt(vectors["gmac.nonce"], b"", vectors["ccm311.write_request_plain"])
    checks.check("gmac", mac == vectors["gmac.mac"])


def test_fixed(checks, vectors, final):
    """Values computed once on the host, not recorded ones."""
    key = vectors["gcm311.signing_key"]
    for name, expected in (
            ("write_request_plain", ("ccaa5ac924b3b10e23e515a55d99efa0", "18c21921aca28a77787c6670f20c9817",
                                     "32e8c1c0d814298bb009899649850d92")),
            ("write_response_plain", ("66d2eacc19ef81bcbfefe5a6e234a10e", "e9f0cc39efb3bdffc24494c1389ae55f",
                                      "14b53644ea5c0fe91d2e9d5db5e25560"))):
        message = bytearray(vectors["gcm311." + name])
        struct.pack_into("<I", message, 16, struct.unpack_from("<I", message, 16)[0] | FLAG_SIGNED)
        for algorithm, value in zip((SIGNING_HMAC, SIGNING_CMAC, SIGNING_GMAC), expected):
            checks.check("fixed %s %d" % (name, algorithm), sign(algorithm, key, message).hex() == value)
    message = bytearray(vectors["gcm311.write_request_plain"])
    struct.pack_into("<I", message, 16, struct.unpack_from("<I", message, 16)[0] | FLAG_SIGNED)
    struct.pack_into("<H", message, 12, COMMANDS["CANCEL"])
    checks.check("fixed cancel GMAC", sign(SIGNING_GMAC, key, message).hex() == "7b88b90328b73c7cee2b372781f8dcf2")
    for cipher in (3, 4):
        keys = session_keys(0x311, cipher, vectors["gcm311.session_key"], final["gcm311"])
        checks.check("fixed 256 signing %d" % cipher, keys[0].hex() == "c3cfabfae897556aeb9cc60449460847")
        checks.check("fixed 256 sending %d" % cipher,
                     keys[1].hex() == "cb61eb110446fbcaeb6a83beedb92779130b833a706e5b3495879d52195b90ed")
        checks.check("fixed 256 receiving %d" % cipher,
                     keys[2].hex() == "f8cae3069ffcdc7662e2941207af463614d520a1a204aaf6b9ead136de931111")


def make_options(directory, **changes):
    options = Options()
    options.shares = {"data": directory}
    options.users = {"kei": "pw"}
    for name, value in changes.items():
        setattr(options, name, value)
    return options


def run_session(checks, name, directory, client=None, server=None, share="data", echoes=3):
    """One whole session: the client must end it and the server see no violation."""
    instance = Server(make_options(directory, **(server or {})))
    port = instance.start()
    handle = None
    reason = None
    try:
        handle = Client(port, **(client or {}))
        handle.session_run(share, echoes)
    except ClientError as error:
        reason = error.reason
    except Violation as error:
        reason = "client violation " + str(error)
    finally:
        if handle is not None:
            handle.close()
        instance.stop()
    checks.check("%s (client %s)" % (name, reason), reason is None)
    checks.check("%s violations %s" % (name, instance.violations()), not instance.violations())
    return instance


def test_combinations(checks, directory):
    count = 0
    for signing in ("gmac", "cmac", "hmac", "none"):
        for cipher in ("128-gcm", "256-gcm", "128-ccm", "256-ccm", "none"):
            for mode in ("plain", "session", "share"):
                if cipher == "none" and mode != "plain":
                    continue
                server = {"signings": [SIGNINGS[signing]] if signing != "none" else [],
                          "ciphers": [CIPHERS[cipher]] if cipher != "none" else []}
                if mode == "session":
                    server["encrypt_session"] = True
                if mode == "share":
                    server["encrypt_share"] = True
                run_session(checks, "311 %s %s %s" % (signing, cipher, mode), directory, server=server)
                count += 1
    run_session(checks, "210", directory, client={"dialect_max": 0x210}, server={"dialect": 0x210})
    count += 1
    for dialect in ("300", "302"):
        for mode in ("plain", "session", "share"):
            server = {"dialect": DIALECTS[dialect]}
            if mode == "session":
                server["encrypt_session"] = True
            if mode == "share":
                server["encrypt_share"] = True
            run_session(checks, "%s %s" % (dialect, mode), directory, server=server)
            count += 1
    return count


def attempt(checks, name, directory, expected, client=None, server=None, echoes=3, share="data", action=None):
    """A session that must end with the client's reason expected (None: no error)."""
    instance = Server(make_options(directory, **(server or {})))
    port = instance.start()
    handle = None
    reason = None
    try:
        handle = Client(port, **(client or {}))
        if action is None:
            handle.session_run(share, echoes)
        else:
            action(handle)
    except ClientError as error:
        reason = error.reason
    except Violation as error:
        reason = "client violation " + str(error)
    finally:
        if handle is not None:
            handle.close()
        instance.stop()
    checks.check("%s: client says %s, expected %s" % (name, reason, expected), reason == expected)
    return instance


def test_accounts(checks, directory):
    run_session(checks, "guest", directory, client={"user": "nobody", "guest_ok": True}, server={"guest": True})
    attempt(checks, "unknown name without guest", directory, "status", client={"user": "nobody"})
    attempt(checks, "guest not wanted", directory, "guest", client={"user": "nobody"}, server={"guest": True})
    attempt(checks, "wrong password", directory, "status", client={"password": "no"}, server={"guest": True})
    attempt(checks, "name in another case", directory, None, client={"user": "KEI"})
    run_session(checks, "anonymous", directory, client={"anonymous": True}, server={"anonymous": True})
    attempt(checks, "anonymous refused", directory, "status", client={"anonymous": True})
    instance = attempt(checks, "guest under required signing", directory, "status",
                       client={"user": "nobody", "guest_ok": True}, server={"guest": True, "require_signing": True})
    checks.check("guest under required signing violations", not instance.violations())
    attempt(checks, "missing share", directory, "status", share="absent")

    def missing_share(client):
        client.negotiate()
        client.login()
        client.tree_connect("absent", expect=STATUS["BAD_NETWORK_NAME"])
        client.tree_connect("IPC$")
        client.echo()

    attempt(checks, "missing share then IPC$", directory, None, action=missing_share)

    def unsigned_echo(client):
        client.negotiate()
        client.login()
        message, message_id = client.build("ECHO", struct.pack("<HH", 4, 0))
        client.send_bytes(message)
        client.receive("ECHO", message_id, False, check=False)
        client.echo()

    attempt(checks, "unsigned ECHO allowed", directory, None, action=unsigned_echo)

    def unsigned_echo_required(client):
        client.negotiate()
        client.login()
        message, message_id = client.build("ECHO", struct.pack("<HH", 4, 0))
        client.send_bytes(message)
        header, _, _ = client.receive("ECHO", message_id, False, check=False)
        if header.status != STATUS["ACCESS_DENIED"]:
            raise ClientError("status")

    attempt(checks, "unsigned ECHO refused", directory, None, server={"require_signing": True}, action=unsigned_echo_required)

    def plain_under_encryption(client):
        client.negotiate()
        client.login()
        client.encrypting = False
        message, message_id = client.build("ECHO", struct.pack("<HH", 4, 0))
        client.send_bytes(client.protect(message, 0, "ECHO", seal_it=False))
        header, _, _ = client.receive("ECHO", message_id, False, check=False)
        if header.status != STATUS["ACCESS_DENIED"]:
            raise ClientError("status")

    attempt(checks, "plain request under session encryption", directory, None, server={"encrypt_session": True},
            action=plain_under_encryption)
    attempt(checks, "no timestamp", directory, None, server={"timestamp": False})
    attempt(checks, "no key exchange", directory, None, server={"key_exchange": False})
    attempt(checks, "no large MTU", directory, None, server={"large_mtu": False})
    attempt(checks, "one credit", directory, None, server={"credits": 1})
    attempt(checks, "negotiate refused", directory, "status", server={"negotiate_status": STATUS["NOT_SUPPORTED"]})
    attempt(checks, "no common dialect", directory, "status", client={"dialect_max": 0x210},
            server={"dialect_min": 0x300})
    attempt(checks, "login status", directory, "status", server={"login_status": STATUS["LOGON_FAILURE"]})
    attempt(checks, "validate unknown", directory, "status", server={"dialect": 0x302, "validate_status": STATUS["NOT_SUPPORTED"]})
    attempt(checks, "validate refused", directory, "downgrade", server={"dialect": 0x302, "validate_status": STATUS["ACCESS_DENIED"]})
    attempt(checks, "blob empty", directory, None, server={"blob": "empty"})
    attempt(checks, "blob junk", directory, None, server={"blob": "junk"})
    attempt(checks, "blob without NTLM", directory, "mechanism", server={"blob": "no-ntlm"})
    attempt(checks, "encryption without cipher", directory, "encryption", client={"encrypt": True},
            server={"ciphers": []})

    # A second login naming the first session ends it at once.
    instance = Server(make_options(directory))
    port = instance.start()
    first = Client(port)
    second = Client(port)
    try:
        first.negotiate()
        first.login()
        second.negotiate()
        second.login(previous=first.session)
        try:
            first.echo()
            checks.check("previous session ends the old one", False)
        except ClientError as error:
            checks.check("previous session ends the old one", error.reason == "status")
        second.echo()
    finally:
        first.close()
        second.close()
        instance.stop()
    checks.check("previous session violations", not instance.violations())


def test_faults(checks, directory):
    """Every fault of the table, seen on the client's side."""
    encrypted = {"encrypt_session": True}
    cases = [
        ("bad-signature", "signature", {}, {}),
        ("unsigned", "unsigned", {}, {}),
        ("unsealed", "unsealed", {}, encrypted),
        ("bad-tag", "tag", {}, encrypted),
        ("wrong-session", "session", {}, encrypted),
        ("guest-flag", "guest", {}, {}),
        ("null-flag", "guest", {}, {}),
        ("validate-mismatch", "downgrade", {}, {"dialect": 0x302}),
        ("downgrade-210", "downgrade", {}, {}),
        ("tampered-negotiate", "signature", {}, {}),
        ("dialect-outside", "dialect", {}, {}),
        ("two-preauth", "preauth", {}, {}),
        ("no-preauth", "preauth", {}, {}),
        ("cipher-outside", "cipher", {}, {}),
        ("setup-loop", "loop", {}, {}),
        ("huge-length", "length", {}, {}),
        ("short-frame", "short-frame", {}, {}),
        ("bad-offset", "offset", {}, {}),
        ("short-body", "short-body", {}, {}),
        ("bad-next", "next", {}, {}),
        ("unknown-message", "message-id", {}, {}),
        ("wrong-command", "command", {}, {}),
        ("expire", "expired", {}, {}),
        ("cut-before", "cut", {}, {}),
        ("cut-after", "cut", {}, {}),
    ]
    covered = set()
    for fault, expected, client, server in cases:
        server = dict(server, faults=[fault])
        instance = attempt(checks, "fault " + fault, directory, expected, client=client, server=server)
        checks.check("fault %s logged" % fault, any(line.startswith("fault ") and line.endswith(" " + fault)
                                                    for line in instance.lines))
        covered.add(fault)

    # no-credit: the window empties after its last grant.
    instance = attempt(checks, "fault no-credit", directory, "credit", server={"credits": 4, "faults": ["no-credit"]},
                       echoes=10)
    checks.check("fault no-credit logged", any(line.endswith(" no-credit") for line in instance.lines))
    covered.add("no-credit")

    def pending(client):
        client.negotiate()
        client.login()
        first_id, _, sealed = client.post("ECHO", struct.pack("<HH", 4, 0))
        second_id, _, _ = client.post("ECHO", struct.pack("<HH", 4, 0))
        frame = client.read_frame()
        if frame[:4] == b"\xfdSMB":
            _, frame = unseal(client.cipher, client.keys[2], frame)
        header = Header.read(frame)
        if header.status != STATUS["PENDING"] or not header.flags & FLAG_ASYNC or header.async_id != 1:
            raise ClientError("pending")
        client.credit_count += header.credits
        second, _, _ = client.receive("ECHO", second_id, sealed)
        first, _, _ = client.receive("ECHO", first_id, sealed)
        if not first.flags & FLAG_ASYNC or first.async_id != 1 or first.credits != 0:
            raise ClientError("pending")
        client.echo()

    for label, server in (("plain", {}), ("encrypted", dict(encrypted))):
        server["faults"] = ["pending"]
        instance = attempt(checks, "fault pending " + label, directory, None, server=server, action=pending)
        checks.check("fault pending " + label + " violations", not instance.violations())
    covered.add("pending")
    checks.check("every fault is tried %s" % (set(FAULTS) - covered), covered == set(FAULTS))


def expect_violation(checks, name, directory, action, server=None, word=""):
    """The client breaks a rule: the server logs a violation and closes."""
    instance = Server(make_options(directory, **(server or {})))
    port = instance.start()
    handle = None
    closed = False
    try:
        handle = Client(port)
        try:
            action(handle)
            handle.read_frame()
        except ClientError as error:
            closed = error.reason == "cut"
    finally:
        if handle is not None:
            handle.close()
        instance.stop()
    lines = instance.violations()
    checks.check("violation %s closes" % name, closed)
    checks.check("violation %s logged %s" % (name, lines), len(lines) == 1 and word in lines[0])


def test_violations(checks, directory):
    echo = struct.pack("<HH", 4, 0)

    def started(client):
        client.negotiate()
        client.login()

    def reuse_id(client):
        started(client)
        client.echo()
        client.send_bytes(client.protect(client.build("ECHO", echo, message_id=client.next_id - 1)[0], 0, "ECHO"))

    def bad_signature(client):
        started(client)
        frame = client.protect(client.build("ECHO", echo)[0], 0, "ECHO")
        client.send_bytes(frame[:-1] + bytes([frame[-1] ^ 1]))

    def bad_tag(client):
        started(client)
        frame = client.protect(client.build("ECHO", echo)[0], 0, "ECHO")
        client.send_bytes(frame[:4] + bytes([frame[4] ^ 1]) + frame[5:])

    def bad_validate(client):
        started(client)
        tree = client.tree_connect("data")
        client.validate(tree, tamper=True)

    def bad_mic(client):
        client.negotiate()
        client.login(tamper="bad-mic")

    def wrong_target(client):
        client.negotiate()
        client.login(tamper="wrong-target")

    def no_target(client):
        client.negotiate()
        client.login(tamper="no-target")

    def first_not_negotiate(client):
        client.send_bytes(client.build("ECHO", echo)[0])

    def negotiate_twice(client):
        client.negotiate()
        client.send_bytes(client.build("NEGOTIATE", client.negotiate_body())[0])

    def before_setup(client):
        client.negotiate()
        client.send_bytes(client.build("ECHO", echo)[0])

    def short_frame(client):
        client.send_bytes(bytes(63))

    def long_frame(client):
        client.sock.sendall(b"\x00" + (FRAME_MAXIMUM + 1).to_bytes(3, "big"))

    def bad_magic(client):
        client.send_bytes(b"XXXX" + bytes(64))

    def bad_header_size(client):
        message = bytearray(client.build("NEGOTIATE", client.negotiate_body())[0])
        message[4] = 63
        client.send_bytes(bytes(message))

    def bad_structure_size(client):
        started(client)
        client.send_bytes(client.protect(client.build("ECHO", struct.pack("<HH", 6, 0))[0], 0, "ECHO"))

    def bad_offset(client):
        started(client)
        body = struct.pack("<HHHH", 9, 0, 72, 40) + utf16("\\\\a\\data")
        client.send_bytes(client.protect(client.build("TREE_CONNECT", body)[0], 0, "TREE_CONNECT"))

    def unknown_session(client):
        started(client)
        client.session ^= 1
        client.send_bytes(client.protect(client.build("ECHO", echo)[0], 0, "ECHO"))

    def unknown_tree(client):
        started(client)
        client.send_bytes(client.protect(client.build("TREE_DISCONNECT", echo, tree=99)[0], 99, "TREE_DISCONNECT"))

    def small_charge(client):
        started(client)
        tree = client.tree_connect("data")
        body = struct.pack("<HBBIQ16sIIIHH", 49, 80, 0, 131072, 0, bytes(16), 0, 0, 0, 0, 0) + b"\x00"
        client.send_bytes(client.protect(client.build("READ", body, tree=tree)[0], tree, "READ"))

    def unsigned_tree(client):
        started(client)
        path = utf16("\\\\a\\data")
        body = struct.pack("<HHHH", 9, 0, 72, len(path)) + path
        client.send_bytes(client.build("TREE_CONNECT", body)[0])

    def big_without_mtu(client):
        started(client)
        tree = client.tree_connect("data")
        body = struct.pack("<HBBIQ16sIIIHH", 49, 80, 0, 131072, 0, bytes(16), 0, 0, 0, 0, 0) + b"\x00"
        client.send_bytes(client.protect(client.build("READ", body, tree=tree, charge=2)[0], tree, "READ"))

    def validate_on_311(client):
        started(client)
        tree = client.tree_connect("data")
        client.validate(tree)

    old = {"dialect": 0x302}
    cases = [
        ("reused message id", reuse_id, {}, "window"),
        ("one signature bit", bad_signature, {}, "signature"),
        ("frame that cannot be decrypted", bad_tag, {"encrypt_session": True}, "decryption"),
        ("other VALIDATE", bad_validate, old, "VALIDATE"),
        ("other MIC", bad_mic, {}, "MIC"),
        ("target name", wrong_target, {}, "target name"),
        ("no target name", no_target, {}, "target name"),
        ("not NEGOTIATE first", first_not_negotiate, {}, "NEGOTIATE"),
        ("NEGOTIATE twice", negotiate_twice, {}, "NEGOTIATE"),
        ("request before SESSION_SETUP", before_setup, {}, "SESSION_SETUP"),
        ("frame of 63", short_frame, {}, "frame length"),
        ("frame too long", long_frame, {}, "frame length"),
        ("header magic", bad_magic, {}, "magic"),
        ("header size", bad_header_size, {}, "magic"),
        ("body StructureSize", bad_structure_size, {}, "StructureSize"),
        ("length outside", bad_offset, {}, "outside"),
        ("unknown session", unknown_session, {}, "session"),
        ("unknown tree", unknown_tree, {}, "tree"),
        ("charge too small", small_charge, {}, "charge"),
        ("unsigned TREE_CONNECT", unsigned_tree, {}, "TREE_CONNECT"),
        ("64 KiB without LARGE_MTU", big_without_mtu, {"large_mtu": False}, "LARGE_MTU"),
        ("VALIDATE on 3.1.1", validate_on_311, {}, "3.1.1"),
    ]
    for name, action, server, word in cases:
        expect_violation(checks, name, directory, action, server=server, word=word)
    return len(cases)


def test_determinism(checks, directory):
    """The same seed on both sides gives the same bytes twice."""
    traces = []
    for _ in range(2):
        instance = Server(make_options(directory, seed=7, dialect=0x311, encrypt_share=True))
        port = instance.start()
        client = Client(port, seed=7)
        try:
            client.session_run("data", 2)
        finally:
            client.close()
            instance.stop()
        traces.append((client.sent, client.received))
    checks.check("same seed, same bytes", traces[0] == traces[1])


def test_process(checks, directory):
    """The program as a whole: its port line and its end."""
    command = [sys.executable, os.path.abspath(__file__)]
    done = subprocess.run(command + ["--share", "data=" + directory, "--user", "kei:pw"], input=b"",
                          capture_output=True, timeout=30)
    checks.check("ends with its input", done.returncode == 0 and done.stdout.startswith(b"port "))
    process = subprocess.Popen(command + ["--share", "data=" + directory, "--user", "kei:pw",
                                          "--log", os.path.join(directory, "log")],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        port = int(process.stdout.readline().split()[1])
        client = Client(port)
        client.session_run()
        client.close()
    finally:
        process.stdin.close()
        process.wait(30)
        process.stdout.close()
    with open(os.path.join(directory, "log"), "r", encoding="utf-8") as handle:
        lines = handle.read()
    checks.check("log", "login 1 kei account dialect=0311" in lines and "end 1 window=" in lines
                 and "violation" not in lines and " pw" not in lines)
    for arguments in ([], ["--share", "data"], ["--share", "data=" + directory, "--fault", "nothing"]):
        done = subprocess.run(command + arguments, input=b"", capture_output=True, timeout=30)
        checks.check("usage error %s" % arguments, done.returncode == 2 and not done.stdout)


def self_test(vectors_path):
    checks = Checks()
    test_vectors(checks, read_vectors(vectors_path))
    directory = tempfile.mkdtemp(prefix="share-")
    combinations = test_combinations(checks, directory)
    test_accounts(checks, directory)
    test_faults(checks, directory)
    violations = test_violations(checks, directory)
    test_determinism(checks, directory)
    test_process(checks, directory)
    print("self-test: %d combinations, %d faults, %d violations" % (combinations, len(FAULTS), violations))
    print("self-test: %d checks" % checks.count)
    return 1 if checks.failed else 0


# ---------------------------------------------------------------- program

def parse_list(text, names):
    """A comma list of names, or "none", as the numbers."""
    if text == "none":
        return []
    return [names[item] for item in text.split(",")]


def parse_arguments(arguments):
    parser = argparse.ArgumentParser(description="A fake SMB server for tests.")
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--vectors", default=os.path.join(HERE, "data", "smb-vectors.txt"))
    parser.add_argument("--share", action="append", default=[], metavar="NAME=DIRECTORY")
    parser.add_argument("--user", action="append", default=[], metavar="NAME:PASSWORD")
    parser.add_argument("--log")
    parser.add_argument("--guest", action="store_true")
    parser.add_argument("--anonymous", action="store_true")
    parser.add_argument("--dialect", choices=sorted(DIALECTS), default="311")
    parser.add_argument("--dialect-min", choices=sorted(DIALECTS), default="210")
    parser.add_argument("--cipher", default="128-gcm,256-gcm,128-ccm,256-ccm")
    parser.add_argument("--signing", default="gmac,cmac,hmac")
    parser.add_argument("--require-signing", action="store_true")
    parser.add_argument("--encrypt-session", action="store_true")
    parser.add_argument("--encrypt-share", action="store_true")
    parser.add_argument("--credits", type=int, default=512)
    parser.add_argument("--max-io", type=int, default=1048576)
    parser.add_argument("--no-large-mtu", action="store_true")
    parser.add_argument("--validate-status", default="0", metavar="HEX")
    parser.add_argument("--login-status", metavar="HEX")
    parser.add_argument("--negotiate-status", metavar="HEX")
    parser.add_argument("--no-timestamp", action="store_true")
    parser.add_argument("--no-key-exchange", action="store_true")
    parser.add_argument("--blob", choices=("init2", "empty", "junk", "no-ntlm"), default="init2")
    parser.add_argument("--seed", type=int)
    parser.add_argument("--fault", action="append", default=[], metavar="NAME[@COMMAND][:N]")
    values = parser.parse_args(arguments)
    if values.self_test:
        return values, None

    options = Options()
    for text in values.share:
        name, separator, directory = text.partition("=")
        if not separator or not name or not os.path.isdir(directory):
            parser.error("--share needs NAME=DIRECTORY: " + text)
        options.shares[name] = os.path.abspath(directory)
    if not options.shares:
        parser.error("at least one --share is needed")
    for text in values.user:
        name, separator, password = text.partition(":")
        if not separator or not name:
            parser.error("--user needs NAME:PASSWORD")
        options.users[name] = password
    try:
        options.ciphers = parse_list(values.cipher, CIPHERS)
        options.signings = parse_list(values.signing, SIGNINGS)
        options.validate_status = int(values.validate_status, 16)
        if values.login_status is not None:
            options.login_status = int(values.login_status, 16)
        if values.negotiate_status is not None:
            options.negotiate_status = int(values.negotiate_status, 16)
        for text in values.fault:
            parse_fault(text)
    except (KeyError, ValueError) as error:
        parser.error("bad value: %s" % error)
    if values.credits < 1 or values.max_io < 1:
        parser.error("--credits and --max-io are 1 or more")
    options.log = values.log
    options.guest = values.guest
    options.anonymous = values.anonymous
    options.dialect = DIALECTS[values.dialect]
    options.dialect_min = DIALECTS[values.dialect_min]
    options.require_signing = values.require_signing
    options.encrypt_session = values.encrypt_session
    options.encrypt_share = values.encrypt_share
    options.credits = values.credits
    options.max_io = values.max_io
    options.large_mtu = not values.no_large_mtu
    options.timestamp = not values.no_timestamp
    options.key_exchange = not values.no_key_exchange
    options.blob = values.blob
    options.seed = values.seed
    options.faults = values.fault
    return values, options


def serve(options):
    """Serves until the standard input ends."""
    server = Server(options)
    port = server.start()
    sys.stdout.write("port %d\n" % port)
    sys.stdout.flush()
    try:
        while os.read(0, 4096):
            pass
    except (KeyboardInterrupt, OSError):
        pass
    server.stop()
    return 0


def main():
    values, options = parse_arguments(sys.argv[1:])
    if crypto_cmac is None:
        print("smb-server-fake: the Python package cryptography is needed", file=sys.stderr)
        return 2
    if values.self_test:
        return self_test(values.vectors)
    return serve(options)


if __name__ == "__main__":
    sys.exit(main())
