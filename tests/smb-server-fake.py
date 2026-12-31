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
negotiation), ECHO, LOGOFF and the file commands CREATE, CLOSE, FLUSH, READ,
WRITE, SET_INFO, QUERY_INFO, QUERY_DIRECTORY and CANCEL, compounds included,
on the directory of each share.  It signs and encrypts as the options say, and
closes the connection of a client that breaks the protocol.  --fault makes it
misbehave in one chosen answer.  --self-test checks the computations against
recorded values and runs every combination against a small client of its own.

Files: a name is mapped back from the private use characters that Services for
Macintosh uses for the characters a server name may not have; symbolic links
are shown as reparse points and never followed.  With --list-follows-links a
listing shows a link as what it leads to instead, and leaves out one that
leads nowhere or out of the share.  --many NAME=N shows at the
top of every share a read only folder NAME of N empty files f000000 up.
--reparse PATH=TAGHEX shows PATH (with "/") of every share as a reparse point.
--deny-share NAME refuses a TREE_CONNECT to a share of --share with access denied.
The pipe "srvsvc" of IPC$ answers the bind of its interface and NetrShareEnum
at level 1.  It lists the shares of --share, IPC$, and those of --share-info
NAME=TYPEHEX[:COMMENT] (without ":" the comment is a null pointer), which may
name a share of --share to change it; --share-many N adds N shares "s0000" up.
--rpc-fragment N sends the answer in fragments of N bytes of its stub.  The
faults rpc-nak, rpc-fault, rpc-status, rpc-length and rpc-cut spoil the bind
or the list.
The handles of every connection share the files they hold: a file marked to
be removed stays until its last CLOSE, which says so when it cannot remove it,
ShareAccess is kept, and a rename is refused as a Samba server refuses it.
The fault close-refused keeps a marked file and refuses that CLOSE,
partial-write writes the first quarter and says the disk is full,
short-write writes the first half and answers success with that count, and
lost-name says once that a name that is there is not.
In a compound, the related requests after a failed CREATE fail as it did;
after another failure this server goes on with the handle, unless the fault
chain-error makes it carry that status too.

With --log FILE every event is appended to the file, one per line (C is the
number of the connection, from 1):

    connect C
    request C COMMAND mid=N charge=N credits=N signed=0|1 sealed=0|1 related=0|1 tree=N size=N
    answer C COMMAND mid=N status=%08x credits=N signed=0|1 sealed=0|1
    login C NAME account|guest|anonymous dialect=%04x cipher=N signing=N spn=TEXT
    session C id=%016x previous=%016x
    fault C NAME
    open C FID SHARE/PATH
    close C FID
    violation C TEXT
    left C N
    end C window=N

"session" follows each "login": the number of the session, and the number the
client named as the session it replaces (0 when it named none).
FID is the number of the handle; "close" is written for a CLOSE, and "left"
gives the handles still open when the connection ended.

No password, key or hash is written anywhere.

The server is a test fixture: it serves the protocol as the public
specification describes it and checks what the client does; it is not a
server to share files with anybody.
"""

import argparse
import os
import sys

# The other parts of this server are beside it; no compiled copy is left in the tree.
sys.dont_write_bytecode = True

from smb_fake_wire import CIPHERS, crypto_cmac, DIALECTS, SIGNINGS  # noqa: E402
from smb_fake_server import Options, parse_fault, Server  # noqa: E402
from smb_fake_selftest import self_test  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))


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
    parser.add_argument("--deny-share", action="append", default=[], metavar="NAME")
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
    parser.add_argument("--many", action="append", default=[], metavar="NAME=N")
    parser.add_argument("--reparse", action="append", default=[], metavar="PATH=TAGHEX")
    parser.add_argument("--list-follows-links", action="store_true")
    parser.add_argument("--share-info", action="append", default=[], metavar="NAME=TYPEHEX[:COMMENT]")
    parser.add_argument("--share-many", type=int, default=0, metavar="N")
    parser.add_argument("--rpc-fragment", type=int, default=4256, metavar="N")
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
    options.denied = set(values.deny_share)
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
        for text in values.many:
            name, _, count = text.rpartition("=")
            if not name or int(count) < 0:
                raise ValueError("--many needs NAME=N: " + text)
            options.many[name] = int(count)
        for text in values.reparse:
            path, _, tag = text.rpartition("=")
            if not path:
                raise ValueError("--reparse needs PATH=TAGHEX: " + text)
            options.reparse[path] = int(tag, 16)
        for text in values.share_info:
            name, separator, rest = text.partition("=")
            kind, colon, comment = rest.partition(":")
            if not name or not separator:
                raise ValueError("--share-info needs NAME=TYPEHEX[:COMMENT]: " + text)
            options.share_info.append((name, int(kind, 16), comment if colon else None))
    except (KeyError, ValueError) as error:
        parser.error("bad value: %s" % error)
    if values.credits < 1 or values.max_io < 1:
        parser.error("--credits and --max-io are 1 or more")
    if not 0 <= values.share_many <= 10000 or not 1 <= values.rpc_fragment <= 4256:
        parser.error("--share-many is 0 to 10000 and --rpc-fragment 1 to 4256")
    options.list_follows_links = values.list_follows_links
    options.share_many = values.share_many
    options.rpc_fragment = values.rpc_fragment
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
