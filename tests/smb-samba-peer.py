# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""The other person of the host test of the SMB client against Samba: it opens a
file with the share access and the oplock it is told, which the client under
test never asks for, and holds it.

    smb-samba-peer.py PORT PASSWORD_FILE

One command per line of the standard input, one "ok" or "status XXXXXXXX" line
for each on the standard output:

    hold NAME ACCESS SHARE OPLOCK    ACCESS is hex; NAME uses "\\" between folders
    close                            closes what hold opened
    quit
"""

import os
import pwd
import struct
import sys

from smb_fake_client import Client, ClientError
from smb_fake_wire import COMMANDS, FLAG_ASYNC, Header, STATUS

# The message id of an unsolicited message, an oplock break.
UNSOLICITED = 0xFFFFFFFFFFFFFFFF


def ask(client, command, body, tree):
    """Sends one request and returns the header and body of its answer; a break
    the server sends meanwhile is left unanswered."""
    message_id, _, _ = client.post(command, body, tree)
    while True:
        frame = client.read_frame()
        header = Header.read(frame)
        if header.message_id == UNSOLICITED:
            continue
        if header.command != COMMANDS[command] or header.message_id != message_id:
            raise ClientError("unexpected")
        client.credit_count += header.credits
        if header.status == STATUS["PENDING"] and header.flags & FLAG_ASYNC:
            continue
        return header, frame[64:]


def main():
    port = int(sys.argv[1])
    with open(sys.argv[2], "r", encoding="ascii") as stream:
        password = stream.read()
    client = Client(port, pwd.getpwuid(os.getuid()).pw_name, password)
    client.negotiate()
    client.login()
    tree = client.tree_connect("files")
    held = None
    for line in sys.stdin:
        words = line.split()
        if not words or words[0] == "quit":
            break
        if words[0] == "hold":
            name, access, share, oplock = words[1], int(words[2], 16), int(words[3]), int(words[4])
            body = bytearray(client.create_body(name, access, 1, 0))
            body[3] = oplock
            struct.pack_into("<I", body, 32, share)
            header, reply = ask(client, "CREATE", bytes(body), tree)
            if header.status:
                print("status %08x" % header.status, flush=True)
                continue
            held = reply[64:80]
        elif words[0] == "close" and held is not None:
            header, _ = ask(client, "CLOSE", client.close_body(held), tree)
            held = None
            if header.status:
                print("status %08x" % header.status, flush=True)
                continue
        print("ok", flush=True)
    client.close()


if __name__ == "__main__":
    main()
