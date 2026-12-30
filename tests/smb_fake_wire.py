# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""The wire of the fake SMB server and of its test client: constants, the
computations (MD4, RC4, the key derivation, signing and encryption), SPNEGO,
NTLM and the message header."""

import hashlib
import hmac
import struct

try:
    from cryptography.hazmat.primitives import cmac as crypto_cmac
    from cryptography.hazmat.primitives.ciphers import algorithms
    from cryptography.hazmat.primitives.ciphers.aead import AESCCM, AESGCM
except ImportError:
    crypto_cmac = None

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


class Violation(Exception):
    """The other side broke the protocol."""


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
