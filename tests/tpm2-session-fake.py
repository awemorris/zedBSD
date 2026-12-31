# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""A false TPM 2.0 for tests/tpm2-session-host-test.c and
tests/tpm2-key-host-test.c.

It is written from the formulas of the TPM 2.0 Library (Part 1, revision
1.59, sections 11.4.10, 18.7, 18.8, 19.6 and 21) with Python's hmac and
hashlib and the cryptography package, not from the code under test.  It
checks the HMAC of every command as a chip does and answers AUTH_FAIL when it
does not hold.

For the session's test TPM2_Create, TPM2_Load and TPM2_Sign answer random
bytes of the right form.  After a K frame they behave as a chip's: a key is
made, its private part opens only as it was given out, a signature is a real
ECDSA signature, and a wrong secret is counted.

Frames on standard input: one byte of kind, 4 bytes of length, the payload.
  T  a command for the chip          the answer is the response
  F  set the fault mode (its name)   the answer is empty
  A  the authValue of the next key   the answer is empty
  Q  ask a value by its name         the answer is the value
  K  make and use real keys          the answer is empty
  L  the count of tries and the settings, five numbers of 4 bytes: tries, max,
     interval, the permanent and the startup-clear attributes
                                     the answer is empty
  V  check a signature of the last key made: hash, r, s (32 bytes each)
                                     the answer is one byte, 1 when it holds
Every answer is 4 bytes of length and the bytes.
"""

import hashlib
import hmac
import os
import struct
import sys

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec, utils
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

CC_CREATE_PRIMARY = 0x131
CC_CREATE = 0x153
CC_LOAD = 0x157
CC_SIGN = 0x15d
CC_FLUSH_CONTEXT = 0x165
CC_START_AUTH_SESSION = 0x176
CC_GET_CAPABILITY = 0x17a

ST_NO_SESSIONS = 0x8001
ST_SESSIONS = 0x8002

PARENT_HANDLE = 0x80000001
SESSION_HANDLE = 0x02000000
KEY_HANDLE = 0x80000002


def u16(value):
    return struct.pack(">H", value)


def u32(value):
    return struct.pack(">I", value)


def sized(data):
    return u16(len(data)) + data


class Reader:
    """A bounded reader of a command."""

    def __init__(self, data):
        self.data = data
        self.offset = 0

    def take(self, size):
        if self.offset + size > len(self.data):
            raise ValueError("short command")
        part = self.data[self.offset:self.offset + size]
        self.offset += size
        return part

    def u8(self):
        return self.take(1)[0]

    def u16(self):
        return struct.unpack(">H", self.take(2))[0]

    def u32(self):
        return struct.unpack(">I", self.take(4))[0]

    def sized(self):
        return self.take(self.u16())

    def rest(self):
        return self.take(len(self.data) - self.offset)

    def done(self):
        if self.offset != len(self.data):
            raise ValueError("bytes left over")


def kdfa(key, label, context_u, context_v, size):
    out = b""
    counter = 1
    while len(out) < size:
        message = u32(counter) + label + b"\0" + context_u + context_v + u32(size * 8)
        out += hmac.new(key, message, hashlib.sha256).digest()
        counter += 1
    return out[:size]


def kdfe(shared, label, party_u, party_v):
    return hashlib.sha256(u32(1) + shared + label + b"\0" + party_u + party_v).digest()


def cfb(encrypt, key_iv, data):
    cipher = Cipher(algorithms.AES(key_iv[:32]), modes.CFB(key_iv[32:48]))
    context = cipher.encryptor() if encrypt else cipher.decryptor()
    return context.update(data) + context.finalize()


def error_response(code, extra=b"", tag=ST_NO_SESSIONS):
    return u16(tag) + u32(10 + len(extra)) + u32(code) + extra


def success(body, tag):
    return u16(tag) + u32(10 + len(body)) + u32(0) + body


def parent_area(x, y, attributes=0x00030472):
    """The TPMT_PUBLIC of the parent's template with a point."""
    return (u16(0x23) + u16(0x0b) + u32(attributes) + sized(b"") +
            u16(0x06) + u16(128) + u16(0x43) + u16(0x10) + u16(0x03) +
            u16(0x10) + sized(x) + sized(y))


def key_area(x, y, attributes=0x00040072):
    """The TPMT_PUBLIC of the signing key's template with a point."""
    return (u16(0x23) + u16(0x0b) + u32(attributes) + sized(b"") +
            u16(0x10) + u16(0x18) + u16(0x0b) + u16(0x03) + u16(0x10) +
            sized(x) + sized(y))


class Chip:
    def __init__(self):
        self.mode = "ok"
        self.next_auth = b""
        self.make_parent_key(False)
        self.parent_loaded = False
        self.sessions = {}
        self.auths = {}
        self.names = {}
        self.plain = b""
        self.last_reply = b""
        self.session_key = b""
        self.flushed = []
        self.nonces = []
        self.commands = []
        self.retries = 0
        self.keys = False
        self.blobs = {}
        self.key_loaded = False
        self.loaded_key = None
        self.last_key = None
        self.codes = []
        self.attributes = {}
        self.tries = 0
        self.max_tries = 32
        self.interval = 7200
        self.permanent = 0x404
        self.startup = 0x8000000f

    def make_parent_key(self, short_x):
        while True:
            self.private = ec.generate_private_key(ec.SECP256R1())
            numbers = self.private.public_key().public_numbers()
            self.x = numbers.x.to_bytes(32, "big")
            self.y = numbers.y.to_bytes(32, "big")
            if not short_x or (self.x[0] == 0 and self.x[1] != 0):
                break
        self.sent_x = self.x[1:] if short_x else self.x

    def parent_public(self, attributes=0x00030472):
        return parent_area(self.sent_x, self.y, attributes)

    def set_mode(self, mode):
        self.mode = mode
        self.retries = 0
        self.commands = []
        if mode == "short-x":
            self.make_parent_key(True)

    def query(self, name):
        area = self.parent_public()
        values = {
            "name": b"\x00\x0b" + hashlib.sha256(area).digest(),
            "public": sized(area),
            "x": self.x,
            "y": self.y,
            "session-key": self.session_key,
            "plain": self.plain,
            "key-name": b"\x00\x0b" + hashlib.sha256(b"a key").digest(),
            "reply": self.last_reply,
            "flushed": b"".join(u32(h) for h in self.flushed),
            "commands": u32(len(self.commands)),
            "same-commands": u32(1 if len(set(self.commands)) <= 1 else 0),
            "new-nonces": u32(1 if len(set(self.nonces)) == len(self.nonces) else 0),
            "codes": b"".join(u32(c) for c in self.codes),
            "attributes": b"".join(u32(c) + u32(a) for c, a in sorted(self.attributes.items())),
            "loaded": u32(int(self.parent_loaded) + int(self.key_loaded) + len(self.sessions)),
            "tries": u32(self.tries),
            "permanent": u32(self.permanent),
        }
        return values[name]

    def command(self, data):
        self.commands.append(data)
        reader = Reader(data)
        tag = reader.u16()
        if reader.u32() != len(data):
            return error_response(0x142)
        code = reader.u32()
        self.codes.append(code)

        # The answers of a chip that is not ready for a command.
        if self.mode == "retry-once" and self.retries == 0:
            self.retries += 1
            return error_response(0x922)
        if self.mode == "retry-always":
            return error_response(0x922)

        try:
            if code == CC_CREATE_PRIMARY:
                return self.create_primary(tag, reader)
            if code == CC_START_AUTH_SESSION:
                return self.start_session(tag, reader)
            if code == CC_FLUSH_CONTEXT:
                return self.flush(tag, reader)
            if code == CC_GET_CAPABILITY:
                return self.capability(tag, reader)
            if code in (CC_CREATE, CC_LOAD, CC_SIGN):
                return self.session_command(code, tag, reader)
        except ValueError:
            return error_response(0x095)
        return error_response(0x143)

    def flush(self, tag, reader):
        handle = reader.u32()
        reader.done()
        if tag != ST_NO_SESSIONS:
            return error_response(0x1e)
        self.flushed.append(handle)
        self.sessions.pop(handle, None)
        if handle == PARENT_HANDLE:
            self.parent_loaded = False
        if handle == KEY_HANDLE:
            self.key_loaded = False
        return success(b"", ST_NO_SESSIONS)

    def capability(self, tag, reader):
        capability, first, count = reader.u32(), reader.u32(), reader.u32()
        reader.done()
        if tag != ST_NO_SESSIONS or capability != 6:
            return error_response(0x1c4)
        if self.mode == "cap-error":
            return error_response(0x101)
        values = {0x200: self.permanent, 0x201: self.startup, 0x20e: self.tries,
                  0x20f: self.max_tries, 0x210: self.interval, 0x211: 86400}
        for index in range(0x202, 0x20e):
            values[index] = 0
        found = [(p, values[p]) for p in sorted(values) if p >= first][:count]
        if self.mode == "cap-short":
            found = found[:-1]
        if self.mode == "cap-other":
            found[-1] = (found[-1][0] + 1, found[-1][1])
        listed = 5 if self.mode == "cap-capability" else 6
        body = b"\x00" + u32(listed) + u32(len(found)) + b"".join(u32(p) + u32(v) for p, v in found)
        if self.mode == "cap-extra":
            body += b"\x00"
        return success(body, ST_SESSIONS if self.mode == "cap-tag" else ST_NO_SESSIONS)

    def create_primary(self, tag, reader):
        if self.mode == "owned-auth":
            return error_response(0x9a2)
        if self.mode == "hierarchy":
            return error_response(0x185)
        if tag != ST_SESSIONS or reader.u32() != 0x40000001:
            return error_response(0x084)
        area = Reader(reader.take(reader.u32()))
        if area.u32() != 0x40000009 or area.sized() != b"" or area.u8() != 0 or area.sized() != b"":
            return error_response(0x98e)
        area.done()
        if reader.sized() != sized(b"") + sized(b""):
            return error_response(0x1d5)
        expected = parent_area(bytes(32), bytes(32))
        if reader.sized() != expected:
            return error_response(0x2d5)
        if reader.sized() != b"" or reader.u32() != 0:
            return error_response(0x3d5)
        reader.done()

        attributes = 0x00030472
        if self.mode == "bad-public":
            attributes = 0x00030072
        public = sized(self.parent_public(attributes))
        parameters = (public + sized(b"\x01" * 20) + sized(bytes(32)) +
                      u16(0x8021) + u32(0x40000001) + sized(bytes(32)) +
                      sized(b"\x00\x0b" + bytes(32)))
        body = (u32(PARENT_HANDLE) + u32(len(parameters)) + parameters +
                sized(b"") + b"\x00" + sized(b""))
        self.parent_loaded = True
        self.auths[PARENT_HANDLE] = b""
        self.names[PARENT_HANDLE] = self.query("name")
        response = success(body, ST_SESSIONS)
        if self.mode == "cut":
            response = response[:40]
            response = response[:2] + u32(len(response)) + response[6:]
        return response

    def start_session(self, tag, reader):
        if self.mode == "open-error":
            return error_response(0x4d6)
        if tag != ST_NO_SESSIONS:
            return error_response(0x1e)
        if reader.u32() != PARENT_HANDLE or not self.parent_loaded:
            return error_response(0x18b)
        if reader.u32() != 0x40000007:
            return error_response(0x28b)
        nonce_caller = reader.sized()
        secret = Reader(reader.sized())
        x = secret.sized()
        y = secret.sized()
        secret.done()
        if reader.u8() != 0:
            return error_response(0x384)
        if (reader.u16(), reader.u16(), reader.u16(), reader.u16()) != (0x06, 256, 0x43, 0x0b):
            return error_response(0x4d6)
        reader.done()
        if len(nonce_caller) != 32 or len(x) != 32 or len(y) != 32:
            return error_response(0x0d5)

        point = ec.EllipticCurvePublicNumbers(int.from_bytes(x, "big"), int.from_bytes(y, "big"), ec.SECP256R1())
        shared = self.private.exchange(ec.ECDH(), point.public_key())
        # PartyVInfo is the parent's x in 32 bytes (tpm2.h).
        salt = kdfe(shared, b"SECRET", x, self.x)
        nonce_chip = os.urandom(32)
        self.session_key = kdfa(salt, b"ATH", nonce_chip, nonce_caller, 32)
        self.nonces.append(nonce_caller)
        self.sessions[SESSION_HANDLE] = [self.session_key, nonce_chip]
        response = success(u32(SESSION_HANDLE) + sized(nonce_chip), ST_NO_SESSIONS)
        if self.mode == "open-short-nonce":
            response = success(u32(SESSION_HANDLE) + sized(nonce_chip[:16]), ST_NO_SESSIONS)
        if self.mode == "open-extra":
            response = success(u32(SESSION_HANDLE) + sized(nonce_chip) + b"\x00", ST_NO_SESSIONS)
        if self.mode == "open-cut":
            response = response[:20]
            response = response[:2] + u32(len(response)) + response[6:]
        return response

    def session_command(self, code, tag, reader):
        if tag != ST_SESSIONS:
            return error_response(0x1e)
        handle = reader.u32()
        area = Reader(reader.take(reader.u32()))
        parameters = reader.rest()
        session = area.u32()
        nonce_caller = area.sized()
        attributes = area.u8()
        mac = area.sized()
        area.done()
        if session not in self.sessions:
            return error_response(0x98b)
        session_key, nonce_chip = self.sessions[session]

        name = self.names.get(handle)
        if name is None:
            return error_response(0x18b)
        auth = self.auths.get(handle, b"").rstrip(b"\0")
        key = session_key + auth
        self.attributes[code] = attributes
        if self.keys and code == CC_SIGN and self.tries >= self.max_tries:
            return error_response(0x921)
        command_hash = hashlib.sha256(u32(code) + name + parameters).digest()
        expected = hmac.new(key, command_hash + nonce_caller + nonce_chip + bytes([attributes]),
                            hashlib.sha256).digest()
        if len(nonce_caller) != 32 or not hmac.compare_digest(expected, mac):
            if self.keys and code == CC_SIGN:
                self.tries += 1
            return error_response(0x98e)
        self.nonces.append(nonce_caller)

        # A chip that refuses an authorized command, each in its own way.
        refusals = {"lockout": 0x921, "unfit": 0x2d6, "binding": 0x1e5, "failure": 0x101}
        if self.mode in refusals:
            return error_response(refusals[self.mode])

        # An error answer of a command that was authorized: no HMAC at all.
        if self.mode == "error":
            return error_response(0x9a2)
        if self.mode == "error-extra":
            return error_response(0x101, b"\x00\x00", ST_SESSIONS)

        if attributes & 0x20:
            size = struct.unpack(">H", parameters[:2])[0]
            data = cfb(False, kdfa(key, b"CFB", nonce_caller, nonce_chip, 48), parameters[2:2 + size])
            self.plain = u16(size) + data + parameters[2 + size:]
        else:
            self.plain = parameters

        handles = b""
        if self.keys:
            made = self.real_command(code, handle, self.plain)
            if isinstance(made, int):
                return error_response(made)
            handles, out = made
        elif code == CC_LOAD:
            handles = u32(KEY_HANDLE)
            out = sized(b"\x00\x0b" + os.urandom(32))
        elif code == CC_CREATE:
            out = sized(os.urandom(70)) + sized(os.urandom(88))
        else:
            out = u16(0x18) + u16(0x0b) + sized(os.urandom(32)) + sized(os.urandom(32))
        self.last_reply = out

        new_nonce = os.urandom(32)
        sent = out
        if attributes & 0x40:
            size = struct.unpack(">H", out[:2])[0]
            key_iv = kdfa(key, b"CFB", new_nonce, nonce_caller, 48)
            sent = u16(size) + cfb(True, key_iv, out[2:2 + size]) + out[2 + size:]

        response_hash = hashlib.sha256(u32(0) + u32(code) + sent).digest()
        used_caller = nonce_caller
        if self.mode == "old-nonce":
            used_caller = bytes(32)
        response_mac = hmac.new(key, response_hash + new_nonce + used_caller + bytes([attributes]),
                                hashlib.sha256).digest()

        sent_nonce = new_nonce
        sent_attributes = attributes
        if self.mode == "hmac-bit":
            response_mac = bytes([response_mac[0] ^ 1]) + response_mac[1:]
        elif self.mode == "param-bit":
            sent = sent[:-1] + bytes([sent[-1] ^ 1])
        elif self.mode == "attr-bit":
            sent_attributes ^= 0x80
        elif self.mode == "nonce":
            sent_nonce = bytes([sent_nonce[0] ^ 1]) + sent_nonce[1:]
        elif self.mode == "short-nonce":
            sent_nonce = sent_nonce[:16]

        trailer = sized(sent_nonce) + bytes([sent_attributes]) + sized(response_mac)
        if self.mode == "extra":
            trailer += b"\x00"
        parameter_size = u32(len(sent))
        if self.mode == "long-parameters":
            parameter_size = u32(0xffffffff)
        body = handles + parameter_size + sent + trailer
        response = success(body, ST_SESSIONS)
        if self.mode == "no-session-tag":
            response = success(body, ST_NO_SESSIONS)
        elif self.mode == "cut":
            response = response[:len(response) - 5]
            response = response[:2] + u32(len(response)) + response[6:]
        elif self.mode == "size-short":
            response = response[:len(response) - 5]
        elif self.mode == "header-only":
            response = response[:6]

        # The chip carried the command out, whatever happens to the answer.
        if attributes & 0x01:
            self.sessions[session][1] = new_nonce
        else:
            self.sessions.pop(session)
        return response


    def real_command(self, code, handle, plain):
        """Create, Load and Sign as a chip does them: (handles, parameters) or a code."""
        reader = Reader(plain)
        if code == CC_CREATE:
            sensitive = Reader(reader.sized())
            auth = sensitive.sized()
            data = sensitive.sized()
            sensitive.done()
            template = reader.sized()
            if handle != PARENT_HANDLE or data != b"" or len(auth) > 32:
                return 0x1d5
            if template != key_area(b"", b""):
                return 0x2d5
            if reader.sized() != b"" or reader.u32() != 0:
                return 0x3d5
            reader.done()
            private = ec.generate_private_key(ec.SECP256R1())
            numbers = private.public_key().public_numbers()
            attributes = 0x00040472 if self.mode == "public-bad" else 0x00040072
            area = key_area(numbers.x.to_bytes(32, "big"), numbers.y.to_bytes(32, "big"), attributes)
            blob = os.urandom(600 if self.mode == "private-huge" else 100)
            self.blobs[blob] = (private, auth, area)
            self.last_key = private
            out = (sized(blob) + sized(area) + sized(os.urandom(60)) + sized(os.urandom(32)) +
                   u16(0x8021) + u32(0x40000001) + sized(os.urandom(32)))
            return b"", out
        if code == CC_LOAD:
            blob = reader.sized()
            area = reader.sized()
            reader.done()
            if handle != PARENT_HANDLE or blob not in self.blobs or self.blobs[blob][2] != area:
                return 0x1df
            private, auth, area = self.blobs[blob]
            self.loaded_key = private
            self.key_loaded = True
            self.auths[KEY_HANDLE] = auth
            name = b"\x00\x0b" + hashlib.sha256(area).digest()
            self.names[KEY_HANDLE] = name
            if self.mode == "wrong-name":
                name = name[:-1] + bytes([name[-1] ^ 1])
            return u32(KEY_HANDLE), sized(name)
        digest = reader.sized()
        if (reader.u16(), reader.u16()) != (0x18, 0x0b):
            return 0x2d2
        if (reader.u16(), reader.u32(), reader.sized()) != (0x8024, 0x40000007, b""):
            return 0x3d4
        reader.done()
        if handle != KEY_HANDLE or not self.key_loaded or len(digest) != 32:
            return 0x1d5
        signature = self.loaded_key.sign(digest, ec.ECDSA(utils.Prehashed(hashes.SHA256())))
        r, s = utils.decode_dss_signature(signature)
        scheme = 0x16 if self.mode == "sig-scheme" else 0x18
        out = u16(scheme) + u16(0x0b) + sized(r.to_bytes(32, "big")) + sized(s.to_bytes(32, "big"))
        if self.mode == "sig-extra":
            out += b"\x00"
        return b"", out

    def verify(self, payload):
        digest, r, s = payload[:32], payload[32:64], payload[64:]
        signature = utils.encode_dss_signature(int.from_bytes(r, "big"), int.from_bytes(s, "big"))
        try:
            self.last_key.public_key().verify(signature, digest, ec.ECDSA(utils.Prehashed(hashes.SHA256())))
        except InvalidSignature:
            return b"\x00"
        return b"\x01"


def main():
    chip = Chip()
    stdin = sys.stdin.buffer
    stdout = sys.stdout.buffer
    while True:
        head = stdin.read(5)
        if len(head) < 5:
            return
        kind = head[:1]
        payload = stdin.read(struct.unpack(">I", head[1:])[0])
        answer = b""
        if kind == b"T":
            answer = chip.command(payload)
        elif kind == b"F":
            chip.set_mode(payload.decode())
        elif kind == b"A":
            chip.auths[KEY_HANDLE] = payload
            chip.names[KEY_HANDLE] = chip.query("key-name")
        elif kind == b"Q":
            answer = chip.query(payload.decode())
        elif kind == b"K":
            chip.keys = True
        elif kind == b"L":
            values = struct.unpack(">IIIII", payload)
            chip.tries, chip.max_tries, chip.interval, chip.permanent, chip.startup = values
        elif kind == b"V":
            answer = chip.verify(payload)
        stdout.write(u32(len(answer)) + answer)
        stdout.flush()


if __name__ == "__main__":
    main()
