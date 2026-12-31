# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""The false chip of tests/tpm2-session-fake.py, served on a UNIX socket for
the programs that speak to it through tests/passkey-tpm-node.c.

A connection is one claim of the chip: the server answers 4 bytes of errno (0
when the claim is taken, EBUSY while another connection holds it, or the next
of claim_errnos).  A command is 4 bytes of length and its bytes; the answer is
4 bytes of errno, 4 bytes of length and the bytes.  All numbers are big endian.

ServedChip has, beside the chip's own state:
  silent        command codes that are never answered
  errnos        command code to a list of errno values, each used once
  claim_errnos  errno values for the claims to come, each used once
  hooks         command code to a function called before the command is done
  left          for each claim that ended, how many objects were still loaded
  claims        how many claims were taken
  replay        with True, TPM2_Sign answers the signature it gave before,
                under a session's HMAC that holds
"""

import base64
import errno
import hashlib
import importlib.util
import os
import socket
import struct
import threading

from cryptography.hazmat.primitives.asymmetric import ec

# The fake chip's script, which stands beside this file.
_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "tpm2-session-fake.py")
_spec = importlib.util.spec_from_file_location("tpm2_session_fake", _path)
fake = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(fake)


class ServedChip(fake.Chip):
    def __init__(self):
        super().__init__()
        self.keys = True
        self.silent = set()
        self.errnos = {}
        self.claim_errnos = []
        self.hooks = {}
        self.left = []
        self.claims = 0
        self.replay = False
        self.signature = None

    def real_command(self, code, handle, plain):
        made = super().real_command(code, handle, plain)
        if code != fake.CC_SIGN or isinstance(made, int):
            return made
        if self.replay and self.signature is not None:
            return b"", self.signature
        self.signature = made[1]
        return made


def secret_value(uid, pin):
    """The value that opens a key, by the formula of the account's PIN."""
    digest = bytearray(hashlib.sha256(b"zedBSD passkey-tpm 1\0" + struct.pack(">I", uid) +
                                      pin.encode("ascii")).digest())
    digest[31] |= 1
    return bytes(digest)


def _base64url(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def enrolled_line(chip, name, uid, pin, date="20000101"):
    """Makes a key in the chip that pin opens and gives the account's line."""
    private = ec.generate_private_key(ec.SECP256R1())
    numbers = private.public_key().public_numbers()
    area = fake.key_area(numbers.x.to_bytes(32, "big"), numbers.y.to_bytes(32, "big"))
    blob = os.urandom(100)
    chip.blobs[blob] = (private, secret_value(uid, pin), area)
    parent = chip.query("name")[2:]
    return "%s:%u:tpm:1:o:%s:%s:%s:%s" % (name, uid, _base64url(parent), _base64url(fake.sized(area)),
                                         _base64url(fake.sized(blob)), date)


class Server:
    """Listens on a path and serves the chip that is set in self.chip."""

    def __init__(self, path):
        self.chip = None
        self.errors = []
        self.condition = threading.Condition()
        self.owner = None
        self.listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.listener.bind(path)
        self.listener.listen(8)
        threading.Thread(target=self._accept, daemon=True).start()

    def settle(self, chip, claims, seconds=10.0):
        """Waits until claims of the chip's claims ended; False when they did not."""
        with self.condition:
            return self.condition.wait_for(lambda: len(chip.left) >= claims, seconds)

    def _accept(self):
        while True:
            connection, _ = self.listener.accept()
            threading.Thread(target=self._claim, args=(connection,), daemon=True).start()

    def _claim(self, connection):
        with self.condition:
            chip = self.chip
            if chip.claim_errnos:
                refused = chip.claim_errnos.pop(0)
            elif self.owner is not None:
                refused = errno.EBUSY
            else:
                refused = 0
                self.owner = connection
                chip.claims += 1
        try:
            connection.sendall(struct.pack(">I", refused))
            if refused == 0:
                self._serve(connection, chip)
        except OSError:
            pass
        except Exception as error:
            self.errors.append(repr(error))
        finally:
            connection.close()
            if refused == 0:
                self._release(chip)

    def _release(self, chip):
        with self.condition:
            chip.left.append(int(chip.parent_loaded) + int(chip.key_loaded) + len(chip.sessions))
            chip.parent_loaded = False
            chip.key_loaded = False
            chip.sessions.clear()
            self.owner = None
            self.condition.notify_all()

    def _read(self, connection, size):
        data = b""
        while len(data) < size:
            part = connection.recv(size - len(data))
            if not part:
                return None
            data += part
        return data

    def _serve(self, connection, chip):
        while True:
            head = self._read(connection, 4)
            if head is None:
                return
            command = self._read(connection, struct.unpack(">I", head)[0])
            if command is None:
                return
            code = struct.unpack(">I", command[6:10])[0]
            if code in chip.silent:
                chip.codes.append(code)
                while connection.recv(4096):
                    pass
                return
            if chip.errnos.get(code):
                chip.codes.append(code)
                connection.sendall(struct.pack(">II", chip.errnos[code].pop(0), 0))
                continue
            if code in chip.hooks:
                chip.hooks[code]()
            response = chip.command(command)
            connection.sendall(struct.pack(">II", 0, len(response)) + response)
