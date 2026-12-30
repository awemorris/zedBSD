# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""A false TPM 2.0 for tests/tpm2-session-host-test.c.

It is written from the formulas of the TPM 2.0 Library (Part 1, revision
1.59, sections 11.4.10, 18.7, 18.8, 19.6 and 21) with Python's hmac and
hashlib and the cryptography package, not from the code under test.  It
checks the HMAC of every command as a chip does and answers AUTH_FAIL when it
does not hold.

Frames on standard input: one byte of kind, 4 bytes of length, the payload.
  T  a command for the chip          the answer is the response
  F  set the fault mode (its name)   the answer is empty
  A  the authValue of the next key   the answer is empty
  Q  ask a value by its name         the answer is the value
Every answer is 4 bytes of length and the bytes.
"""

import hashlib
import hmac
import os
import struct
import sys

from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

CC_CREATE_PRIMARY = 0x131
CC_CREATE = 0x153
CC_LOAD = 0x157
CC_SIGN = 0x15d
CC_FLUSH_CONTEXT = 0x165
CC_START_AUTH_SESSION = 0x176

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
        }
        return values[name]

    def command(self, data):
        self.commands.append(data)
        reader = Reader(data)
        tag = reader.u16()
        if reader.u32() != len(data):
            return error_response(0x142)
        code = reader.u32()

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
        return success(b"", ST_NO_SESSIONS)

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
        command_hash = hashlib.sha256(u32(code) + name + parameters).digest()
        expected = hmac.new(key, command_hash + nonce_caller + nonce_chip + bytes([attributes]),
                            hashlib.sha256).digest()
        if len(nonce_caller) != 32 or not hmac.compare_digest(expected, mac):
            return error_response(0x98e)
        self.nonces.append(nonce_caller)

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
        if code == CC_LOAD:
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
        stdout.write(u32(len(answer)) + answer)
        stdout.flush()


main()
