# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""The small SMB client that the self test of the fake server drives; it checks
every answer it gets."""

import os
import random
import socket
import struct

from smb_fake_wire import (
    av_bytes, COMMANDS, FLAG_ASYNC, FLAG_RELATED, FLAG_SIGNED, FRAME_MAXIMUM, FRAME_MINIMUM,
    FSCTL_VALIDATE_NEGOTIATE_INFO, Header, hmac_md5, MECHANISMS, nt_hash, NTLM_ANONYMOUS,
    ntlm_authenticate_message, ntlm_challenge_read, NTLM_CLIENT_FLAGS, NTLM_KEY_EXCHANGE, ntlm_negotiate,
    NTLM_SEAL, NTLM_SIGN, ntlm_signature, NTLM_TARGET_INFO, ntowf_v2, preauth, rc4, seal, SESSION_ENCRYPT,
    SESSION_GUEST, session_keys, SESSION_NULL, SHAREFLAG_ENCRYPT, signature_is_right, signed_message,
    SIGNING_CMAC, SIGNING_HMAC, spnego_read_init, spnego_read_response, spnego_write_init,
    spnego_write_response, STATUS, unseal, utf16, Violation,
)

class ClientError(Exception):
    """The test client found the server's answer wrong; reason says how."""

    def __init__(self, reason, detail=""):
        Exception.__init__(self, reason + (" " + detail if detail else ""))
        self.reason = reason


# The rights a request asks: to read, FILE_READ_DATA, attributes and SYNCHRONIZE; to write,
# the writing rights besides; and DELETE to remove or rename.
ACCESS_READ = 0x00120089
ACCESS_WRITE = 0x00120196
ACCESS_DELETE = 0x00110080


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
            if self.encrypt or flags & SESSION_ENCRYPT:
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

    # -------------------------------------------------------- files

    def create_body(self, name, access, disposition, options, attributes=0x80):
        encoded = utf16(name)
        body = struct.pack("<HBBIQQIIIIIHHII", 57, 0, 0, 2, 0, 0, access, attributes, 7, disposition, options,
                           120, len(encoded), 0, 0)
        return body + (encoded or b"\x00")

    def create(self, tree, name, access=ACCESS_READ, disposition=1, options=0, expect=0):
        """Opens or makes a file; name is the wire form, with "\\" between folders."""
        header, body, _ = self.call("CREATE", self.create_body(name, access, disposition, options), tree, expect)
        if expect:
            return None
        return parse_create(body)

    def close_body(self, file_id, flags=1):
        return struct.pack("<HHI", 24, flags, 0) + file_id

    def close_handle(self, tree, file_id, flags=1, expect=0):
        _, body, _ = self.call("CLOSE", self.close_body(file_id, flags), tree, expect)
        if expect:
            return None
        if len(body) < 60:
            raise ClientError("short-body")
        values = struct.unpack_from("<HHIQQQQQQI", body, 0)
        return {"flags": values[1], "write": values[5], "size": values[8], "attributes": values[9]}

    def flush(self, tree, file_id, expect=0):
        self.call("FLUSH", struct.pack("<HHI", 24, 0, 0) + file_id, tree, expect)

    def read_body(self, file_id, offset, length, minimum=0):
        return struct.pack("<HBBIQ16sIIIHH", 49, 80, 0, length, offset, file_id, minimum, 0, 0, 0, 0) + b"\x00"

    def read(self, tree, file_id, offset, length, minimum=0, expect=0):
        body = self.read_body(file_id, offset, length, minimum)
        charge = max(0, length - 1) // 65536 + 1
        _, reply, message = self.call("READ", body, tree, expect, charge=charge)
        if expect:
            return None
        start, size = struct.unpack_from("<BxI", reply, 2)
        data = message[start:start + size]
        if len(data) != size:
            raise ClientError("short-body")
        if size > length:
            raise ClientError("long-read")
        return data

    def write_body(self, file_id, offset, data):
        return struct.pack("<HHIQ16sIIHHI", 49, 112, len(data), offset, file_id, 0, 0, 0, 0, 0) + (data or b"\x00")

    def write(self, tree, file_id, offset, data, expect=0):
        charge = max(0, len(data) - 1) // 65536 + 1
        _, reply, _ = self.call("WRITE", self.write_body(file_id, offset, data), tree, expect, charge=charge)
        if expect:
            return None
        count = struct.unpack_from("<I", reply, 4)[0]
        if count > len(data):
            raise ClientError("long-write")
        return count

    def set_info_body(self, file_id, info_class, data, info_type=1):
        return struct.pack("<HBBIHHI", 33, info_type, info_class, len(data), 96, 0, 0) + file_id + (data or b"\x00")

    def set_info(self, tree, file_id, info_class, data, info_type=1, expect=0):
        self.call("SET_INFO", self.set_info_body(file_id, info_class, data, info_type), tree, expect)

    def rename_data(self, name, replace):
        encoded = utf16(name)
        data = struct.pack("<B7xQI", replace, 0, len(encoded)) + encoded
        return data + bytes(max(0, 24 - len(data)))

    def rename(self, tree, file_id, name, replace=0, expect=0):
        self.set_info(tree, file_id, 10, self.rename_data(name, replace), expect=expect)

    def query_info_body(self, file_id, info_class, length, info_type=1):
        return struct.pack("<HBBIHHIII", 41, info_type, info_class, length, 0, 0, 0, 0, 0) + file_id + b"\x00"

    def query_info(self, tree, file_id, info_class, length=4096, info_type=1, expect=0):
        body = self.query_info_body(file_id, info_class, length, info_type)
        _, reply, message = self.call("QUERY_INFO", body, tree, expect)
        if expect and expect != STATUS["BUFFER_OVERFLOW"]:
            return None
        offset, size = struct.unpack_from("<HI", reply, 2)
        if size > length:
            raise ClientError("entry")
        return message[offset:offset + size]

    def query_directory_body(self, file_id, flags, length, pattern="*", info_class=0x25):
        encoded = utf16(pattern)
        return struct.pack("<HBBI16sHHI", 33, info_class, flags, 0, file_id, 96, len(encoded), length) + encoded

    def query_directory(self, tree, file_id, flags, length, pattern="*", info_class=0x25, expect=0):
        """One page of a listing as entries, or None when there are no more."""
        body = self.query_directory_body(file_id, flags, length, pattern, info_class)
        message_id, _, sealed = self.post("QUERY_DIRECTORY", body, tree, charge=max(0, length - 1) // 65536 + 1)
        header, reply, message = self.receive("QUERY_DIRECTORY", message_id, sealed)
        if header.status == STATUS["NO_MORE_FILES"] and not expect:
            return None
        if header.status != expect:
            raise ClientError("status", "%08x" % header.status)
        if expect:
            return None
        offset, size = struct.unpack_from("<HI", reply, 2)
        if size > length:
            raise ClientError("entry")
        return parse_entries(message[offset:offset + size])

    def listing(self, tree, name, length=4096):
        """All the entries of a folder, and the number of pages they took."""
        folder = self.create(tree, name, options=1)
        entries = []
        pages = 0
        flags = 1
        while True:
            page = self.query_directory(tree, folder["id"], flags, length)
            if page is None:
                break
            entries += page
            pages += 1
            flags = 0
        self.close_handle(tree, folder["id"])
        return entries, pages

    # -------------------------------------------------------- compounds and CANCEL

    def post_compound(self, tree, parts, related=True):
        """Sends (command, body) pairs as one frame; returns the message ids."""
        sealing = self.encrypting or (tree in self.trees and self.trees[tree] & SHAREFLAG_ENCRYPT != 0)
        messages = []
        ids = []
        for index, (command, body) in enumerate(parts):
            flags = FLAG_RELATED if related and index else 0
            message, message_id = self.build(command, body, tree, flags=flags)
            if index + 1 < len(parts):
                message += bytes((-len(message)) % 8)
                message = message[:20] + struct.pack("<I", len(message)) + message[24:]
            if self.keys is not None and not sealing:
                message = signed_message(self.signing, self.keys[0], message)
            messages.append(message)
            ids.append(message_id)
        frame = b"".join(messages)
        if sealing:
            self.nonce += 1
            frame = seal(self.cipher, self.keys[1], struct.pack("<Q", self.nonce), self.session, frame)
        self.send_bytes(frame)
        return ids

    def receive_compound(self, commands, ids):
        """The answers to a compound, (header, body, message) each, and the number of frames."""
        answers = []
        frames = 0
        while len(answers) < len(ids):
            frame = self.read_frame()
            frames += 1
            was_sealed = frame[:4] == b"\xfdSMB"
            if was_sealed:
                _, frame = unseal(self.cipher, self.keys[2], frame)
            position = 0
            while True:
                if len(answers) >= len(ids):
                    raise ClientError("next")
                header = Header.read(frame[position:])
                end = position + header.next_offset if header.next_offset else len(frame)
                if header.next_offset % 8 or end > len(frame):
                    raise ClientError("next")
                message = frame[position:end]
                index = len(answers)
                if header.command != COMMANDS[commands[index]] or header.message_id != ids[index]:
                    raise ClientError("message-id")
                if self.keys is not None and not was_sealed:
                    self.check_signature(header, message)
                self.credit_count += header.credits
                answers.append((header, message[64:], message))
                if not header.next_offset:
                    break
                position = end
        return answers, frames

    def compound(self, tree, parts, related=True):
        ids = self.post_compound(tree, parts, related)
        answers, self.frames = self.receive_compound([command for command, _ in parts], ids)
        return answers

    def cancel(self, message_id, async_id=None, tree=0):
        """CANCEL of the request with this message id, by its async id once that is known."""
        header = Header(command=COMMANDS["CANCEL"], message_id=message_id, charge=0, tree=tree, session=self.session)
        if async_id is not None:
            header.flags = FLAG_ASYNC
            header.async_id = async_id
        message = header.write() + struct.pack("<HH", 4, 0)
        self.send_bytes(self.protect(message, tree, "CANCEL"))


def parse_create(body):
    if len(body) < 88:
        raise ClientError("short-body")
    values = struct.unpack_from("<HBBIQQQQQQII16sII", body, 0)
    return {"action": values[3], "created": values[4], "accessed": values[5], "write": values[6],
            "change": values[7], "allocation": values[8], "size": values[9], "attributes": values[10],
            "id": values[12]}


def parse_entries(data):
    """The FileIdBothDirectoryInformation entries of one page."""
    entries = []
    position = 0
    while True:
        if position + 104 > len(data):
            raise ClientError("entry")
        step, _, created, accessed, write, change, size, allocation, attributes, length, tag = struct.unpack_from(
            "<IIQQQQQQIII", data, position)
        if position + 104 + length > len(data) or (step and (step % 8 or step < 104 + length)):
            raise ClientError("entry")
        file_id = struct.unpack_from("<Q", data, position + 96)[0]
        name = data[position + 104:position + 104 + length].decode("utf-16-le", "surrogatepass")
        entries.append({"name": name, "size": size, "attributes": attributes, "tag": tag, "write": write,
                        "id": file_id, "change": change, "created": created, "accessed": accessed,
                        "allocation": allocation})
        if not step:
            return entries
        position += step
