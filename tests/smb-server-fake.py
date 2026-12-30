#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""A fake SMB 2.1 / 3.x server for the host tests of the SMB client."""

import argparse
import hashlib
import hmac
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def md4(data):
    raise NotImplementedError("md4")


def nt_hash(password):
    raise NotImplementedError("nt_hash")


def preauth(value, message):
    raise NotImplementedError("preauth")


def session_keys(dialect, cipher, session_key, preauth_value):
    raise NotImplementedError("session_keys")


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
    for name, cipher in (("ntlm311", 2), ("gcm311", 2), ("ccm311", 1)):
        value = bytes(64)
        for step in ("negotiate_request", "negotiate_response", "setup1_request", "setup1_response", "setup2_request"):
            value = preauth(value, vectors[name + "." + step])
            checks.check(name + " preauth " + step, value == vectors[name + ".preauth_after_" + step])
        keys = session_keys(0x311, cipher, vectors[name + ".session_key"], value)
        checks.check(name + " keys", keys == (vectors[name + ".signing_key"], vectors[name + ".encryption_key"], vectors[name + ".decryption_key"]))


def main():
    parser = argparse.ArgumentParser(description="A fake SMB server.")
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--vectors", default=os.path.join(HERE, "data", "smb-vectors.txt"))
    arguments = parser.parse_args()
    checks = Checks()
    test_vectors(checks, read_vectors(arguments.vectors))
    print("self-test: %d checks" % checks.count)
    return 1 if checks.failed else 0


if __name__ == "__main__":
    sys.exit(main())
