# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""The server of smb-server-fake.py: its faults, sessions and connections."""

import hmac
import os
import random
import select
import socket
import struct
import threading
import time
import traceback

from smb_fake_wire import (
    ASYNC_DELAY, av_pairs, COMMANDS, error_body, FIXED_FILETIME, FIXED_SIZES, FLAG_ASYNC, FLAG_RELATED,
    FLAG_RESPONSE, FRAME_MAXIMUM, FRAME_MINIMUM, from_utf16, FSCTL_VALIDATE_NEGOTIATE_INFO, Header,
    hmac_md5, KERBEROS_OID, need, nt_hash, NTLM_ANONYMOUS, ntlm_authenticate_read, ntlm_challenge,
    NTLM_OID, ntlm_session_key, ntlm_signature, ntowf_v2, payload_size, payload_slice, preauth, Request,
    REQUEST_SIZES, seal, SESSION_ENCRYPT, SESSION_GUEST, session_keys, SESSION_NULL, SHAREFLAG_ENCRYPT,
    signature_is_right, signed_message, SIGNING_CMAC, SIGNING_HMAC, spnego_read_init, spnego_read_response,
    spnego_write_init2, spnego_write_response, STATUS, TREE_COMMANDS, unseal, Violation,
)
from smb_fake_files import FID_OFFSETS, FileCommands, PREVIOUS, Refused, status_of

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
    "cut-after": "ECHO", "short-read": "READ", "split-compound": "CREATE",
    "bad-entry": "QUERY_DIRECTORY", "long-read": "READ", "long-write": "WRITE",
    "stall": "READ", "chain-error": "CLOSE", "encrypt-flag": "SESSION_SETUP",
    "bad-mic": "SESSION_SETUP", "plain-pending": "ECHO",
    "rpc-nak": "IOCTL", "rpc-fault": "IOCTL", "rpc-status": "IOCTL",
    "rpc-length": "IOCTL", "rpc-cut": "IOCTL",
    # "REMOVE" is not an SMB command: the CLOSE that would remove a marked file.
    "close-refused": "REMOVE", "partial-write": "WRITE", "lost-name": "CREATE",
    "short-write": "WRITE",
}


class Cut(Exception):
    """The connection is to be closed now, without an answer."""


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
    if command not in COMMANDS and command != FAULTS[name]:
        raise ValueError("unknown command " + command)
    return name, command, number


# ---------------------------------------------------------------- server

class Options:
    """What a server is started with."""

    def __init__(self):
        self.shares = {}
        # The shares a TREE_CONNECT is refused for.
        self.denied = set()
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
        # The virtual folders at the top of every share, with their number of files,
        # and the paths shown as reparse points, with their tags.
        self.many = {}
        self.reparse = {}
        # Whether a listing shows a symbolic link as what it leads to, and leaves
        # out one that leads nowhere or out of the share.
        self.list_follows_links = False
        # What the srvsvc pipe lists besides the shares: (name, type, comment or
        # None) of each, a number of more of them, and the most bytes of the
        # stub of one fragment of an answer.
        self.share_info = []
        self.share_many = 0
        self.rpc_fragment = 4256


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
        self.handles = {}


class Chain:
    """What the related requests of one compound share, and their answers."""

    def __init__(self, header):
        self.session = header.session
        self.tree = header.tree
        self.file_id = None
        self.create_failed = None
        self.error = None
        self.replies = []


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
        # The handles of every connection by the file or folder of the disk they
        # hold, and the ones marked to be removed by the last CLOSE.
        self.opens = {}
        self.pending = set()
        self.connections = []
        self.stopping = False
        self.count = 0
        self.random = random.Random(options.seed) if options.seed is not None else None
        self.guid = self.random_bytes(16)
        self.started = self.now()
        self.issued = set()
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


class Connection(FileCommands):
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
        self.chain = None
        self.stalled = {}
        self.made = []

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
            with self.server.lock:
                self.log("left %d %d" % (self.number, sum(len(session.handles) for session in self.made)))
                for session in self.made:
                    self.release_handles(session)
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
        self.chain = None
        while True:
            message = frame[position:]
            header = Header.read(message)
            if header.next_offset:
                need(header.next_offset % 8 == 0 and 64 <= header.next_offset < len(message), "NextCommand")
                message = message[:header.next_offset]
            if sealed:
                need(header.session == session_of_frame.identifier, "session id inside an encrypted frame")
            request = Request(header, message, sealed)
            if not position:
                need(not request.related, "the first message is related")
                if header.next_offset:
                    self.chain = Chain(header)
            elif request.related:
                need(header.session == self.chain.session and header.tree == self.chain.tree,
                     "a related message names another session or tree")
            self.handle(request)
            if not header.next_offset:
                break
            position += header.next_offset
        if self.chain is not None:
            chain, self.chain = self.chain, None
            self.send_chain(chain)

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
        if request.related and name in FID_OFFSETS:
            offset = FID_OFFSETS[name]
            need(request.body[offset:offset + 16] == PREVIOUS, "a related request with its own FileId")

        # CANCEL has no answer; its signature is checked like any other.
        session = self.find_session(request)
        status = self.check_protection(request, session) if session is not None else None
        if name == "CANCEL":
            self.cancel(header)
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
        # In a compound, a failed CREATE leaves no handle for what follows: it fails the
        # same way. After another failure this server goes on with the handle, unless
        # asked to carry that status too.
        chain = self.chain
        if status is None and chain is not None and request.related:
            if chain.create_failed is not None:
                status = chain.create_failed
            elif chain.error is not None and self.server.faults.hit("chain-error", name, self.log, self.number):
                status = chain.error
        if status is None and chain is None and self.server.faults.hit("stall", name, self.log, self.number):
            async_id = self.send_interim(request, session)
            self.stalled[header.message_id] = (request, session, async_id)
            return
        if status is None:
            try:
                status, body = getattr(self, "do_" + name, self.do_other)(request, session)
            except Refused as refusal:
                status, body = refusal.status, error_body()
            except OSError as error:
                status, body = status_of(error), error_body()
        else:
            body = error_body()
        if chain is not None:
            failed = status not in (STATUS["SUCCESS"], STATUS["BUFFER_OVERFLOW"])
            if name == "CREATE":
                chain.create_failed = status if failed else None
                if failed:
                    chain.file_id = None
            elif failed:
                chain.error = status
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

    def grant(self, wanted):
        """The credits an answer gives, which join the window."""
        if self.no_credit:
            return 0
        room = self.options.credits - len(self.window) - self.in_flight
        count = max(0, min(max(wanted, 1), room))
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
        if self.chain is None and faults.hit("pending", name, self.log, self.number):
            self.answer_pending(request, session, status, body)
            return
        if self.chain is None and faults.hit("plain-pending", name, self.log, self.number):
            self.send_interim(request, session, FLAG_RESPONSE)
            return

        self.in_flight -= header.charge or 1
        reply = Header(command=header.command, message_id=header.message_id, charge=header.charge or 1,
                       flags=FLAG_RESPONSE | (header.flags & FLAG_RELATED), status=status,
                       tree=header.tree, session=session.identifier if session else header.session)
        if name == "SESSION_SETUP" and session is None:
            reply.session = self.pending_session
        if name == "TREE_CONNECT" and status == STATUS["SUCCESS"]:
            reply.tree = self.new_tree
        if self.chain is None:
            reply.credits = self.grant(header.credits)
            self.send_reply(request, session, reply, body)
        else:
            reply.credits = 0
            self.chain.replies.append((request, session, reply, body))
        if name == "LOGOFF" and status == STATUS["SUCCESS"]:
            session.deleted = True
            self.server.sessions.pop(session.identifier, None)

    def send_interim(self, request, session, flags=FLAG_RESPONSE | FLAG_ASYNC):
        """The PENDING answer of a request answered later; returns its async id."""
        header = request.header
        self.async_count += 1
        interim = Header(command=header.command, message_id=header.message_id, charge=header.charge or 1,
                         flags=flags, status=STATUS["PENDING"],
                         session=header.session, async_id=self.async_count)
        interim.credits = self.grant(header.credits)
        self.send_reply(request, session, interim, error_body(), signing=False)
        return self.async_count

    def final_header(self, request, status, async_id):
        header = request.header
        return Header(command=header.command, message_id=header.message_id, charge=header.charge or 1,
                      flags=FLAG_RESPONSE | FLAG_ASYNC, status=status, session=header.session, async_id=async_id)

    def answer_pending(self, request, session, status, body):
        async_id = self.send_interim(request, session)
        final = self.final_header(request, status, async_id)
        data = self.make_frame(request, session, final, body, True)
        line = self.answer_line(request, final)
        self.later.append((time.monotonic() + ASYNC_DELAY, request.header.charge or 1, data, line))

    def cancel(self, header):
        """Ends a stalled request that a CANCEL names; other CANCELs do nothing."""
        for message_id, (request, session, async_id) in list(self.stalled.items()):
            if header.flags & FLAG_ASYNC:
                named = header.async_id == async_id
            else:
                named = header.message_id == message_id
            if named:
                del self.stalled[message_id]
                self.in_flight -= request.header.charge or 1
                final = self.final_header(request, STATUS["CANCELLED"], async_id)
                self.send_reply(request, session, final, error_body())

    def send_chain(self, chain):
        """The answers to a compound in one frame, the credits on the last one."""
        split = False
        for request, _, _, _ in chain.replies:
            if self.server.faults.hit("split-compound", request.name, self.log, self.number):
                split = True
        last_reply = chain.replies[-1][2]
        last_reply.credits = self.grant(sum(max(request.header.credits, 1) for request, _, _, _ in chain.replies))
        if split:
            for request, session, reply, body in chain.replies:
                self.send_reply(request, session, reply, body)
            return
        messages = []
        signed = []
        for index, (request, session, reply, body) in enumerate(chain.replies):
            body, wants_signature = self.spoil(request, session, reply, body, True)
            if index + 1 < len(chain.replies):
                body += bytes((-len(body)) % 8)
                reply.next_offset = 64 + len(body)
            message, was_signed = self.finish(request, session, reply, body, wants_signature)
            messages.append(message)
            signed.append(was_signed)
        request, session = chain.replies[0][0], chain.replies[0][1]
        message, self.last_sealed = self.wrap(request, session, b"".join(messages))
        for (each, _, reply, _), was_signed in zip(chain.replies, signed):
            self.last_signed = was_signed
            self.log(self.answer_line(each, reply))
        self.send(self.frame(request.name, message))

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
        body, wants_signature = self.spoil(request, session, reply, body, signing)
        message, self.last_signed = self.finish(request, session, reply, body, wants_signature)
        message, self.last_sealed = self.wrap(request, session, message)
        return self.frame(request.name, message)

    def spoil(self, request, session, reply, body, signing):
        """The faults on an answer's header and body; returns the body and whether to sign."""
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
        if name == "SESSION_SETUP" and setup_done and faults.hit("encrypt-flag", name, self.log, self.number):
            body = body[:2] + struct.pack("<H", struct.unpack_from("<H", body, 2)[0] | SESSION_ENCRYPT) + body[4:]
        if name == "SESSION_SETUP" and faults.hit("bad-offset", name, self.log, self.number):
            body = body[:4] + struct.pack("<H", 0xFFF0) + body[6:]
        if wants_signature and faults.hit("unsigned", name, self.log, self.number):
            wants_signature = False
        return body, wants_signature

    def finish(self, request, session, reply, body, wants_signature):
        """One message, signed when asked, and counted in the preauthentication hash."""
        name = request.name
        faults = self.server.faults
        keys = session.keys if session is not None else None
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
        return message, signed

    def wrap(self, request, session, message):
        """Encrypts an answer to an encrypted request; returns it and whether it was."""
        name = request.name
        faults = self.server.faults
        keys = session.keys if session is not None else None
        out_sealed = False
        if request.sealed and keys is not None:
            if not faults.hit("unsealed", name, self.log, self.number):
                identifier = session.identifier
                if faults.hit("wrong-session", name, self.log, self.number):
                    identifier += 1
                session.nonce += 1
                message = seal(self.cipher, keys[2], struct.pack("<Q", session.nonce), identifier, message)
                out_sealed = True
                if faults.hit("bad-tag", name, self.log, self.number):
                    message = message[:19] + bytes([message[19] ^ 1]) + message[20:]
        return message, out_sealed

    def frame(self, name, message):
        """The message with its length in front, with the faults on the length."""
        faults = self.server.faults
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
        self.made.append(session)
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
                self.release_handles(old)
        self.log("login %d %s %s dialect=%04x cipher=%d signing=%d spn=%s" % (
            self.number, user or "-", kind, self.dialect, self.cipher, self.signing, spn))
        self.log("session %d id=%016x previous=%016x" % (self.number, session.identifier, previous))
        if final_mic is not None and self.server.faults.hit("bad-mic", "SESSION_SETUP", self.log, self.number):
            final_mic = final_mic[:4] + bytes([final_mic[4] ^ 1]) + final_mic[5:]
        answer = spnego_write_response(0, None, final_mic)
        return STATUS["SUCCESS"], self.setup_body(session_flags, answer)

    def refuse_login(self, session, status):
        self.server.sessions.pop(session.identifier, None)
        return status, error_body()

    def do_LOGOFF(self, request, session):
        self.release_handles(session)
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
            if share in self.options.denied:
                return STATUS["ACCESS_DENIED"], error_body()
            kind, encrypted = 1, self.options.encrypt_share
        self.tree_count += 1
        self.new_tree = self.tree_count
        session.trees[self.new_tree] = Tree(share, encrypted)
        share_flags = SHAREFLAG_ENCRYPT if encrypted else 0
        return STATUS["SUCCESS"], struct.pack("<HBBIII", 16, kind, 0, share_flags, 0, 0x001F01FF)

    def do_TREE_DISCONNECT(self, request, session):
        self.release_handles(session, request.header.tree)
        del session.trees[request.header.tree]
        return STATUS["SUCCESS"], struct.pack("<HH", 4, 0)

    def do_IOCTL(self, request, session):
        body = request.body
        code = struct.unpack_from("<I", body, 4)[0]
        if code == 0x0011C017:
            return self.transceive(request, session)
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
