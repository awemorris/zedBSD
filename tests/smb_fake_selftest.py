# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""The self test of the fake SMB server: the recorded values, every
combination of dialect, signing and encryption, every fault and every rule."""

import os
import struct
import subprocess
import sys
import tempfile

from smb_fake_wire import (
    aes_cmac, AESGCM, CIPHERS, COMMANDS, DIALECTS, FLAG_ASYNC, FLAG_SIGNED, FRAME_MAXIMUM, from_utf16,
    Header, hmac_md5, md4, MECHANISMS, nt_hash, ntlm_authenticate_read, ntlm_challenge_read, NTLM_OID,
    ntlm_session_key, ntlm_signature, ntowf_v2, preauth, session_keys, sign, signature_is_right,
    SIGNING_CMAC, SIGNING_GMAC, SIGNING_HMAC, SIGNINGS, spnego_read_init, spnego_read_response,
    spnego_write_init, spnego_write_response, STATUS, unseal, utf16, Violation,
)
from smb_fake_server import FAULTS, Options, Server
from smb_fake_client import Client, ClientError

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
    command = [sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), "smb-server-fake.py")]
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
