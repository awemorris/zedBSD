#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""An IMAP4rev1 and SMTP server for Mail's host tests, with a control port
that sets the mailboxes and plans failures.

    mail-imap-fake.py --cert PEM --key PEM --bad-cert PEM --bad-key PEM
                      --port-file FILE --data FILE
    mail-imap-fake.py --self-test --cert PEM --key PEM

Listens on 127.0.0.1 with five free ports and writes them to the port file as
"imaps imap smtps submission control": IMAP with TLS from the start, IMAP with
STARTTLS, SMTP with TLS from the start, SMTP submission with STARTTLS, and the
control port (plain HTTP, JSON).

The data is {"user", "password", "caps", "smtp_auth", "smtp_starttls",
"cert", "greeting_delay", "folders": [{"name", "use", "validity", "literal",
"noselect", "mail": [{"subject", "from", "date", "mid", "body", "flags",
"raw64", "large"}], "count"}]}.

Control: POST /reset {"data":...}, POST /change {"op": put, flag, remove, move,
folder_put, folder_remove, folder_rename, validity or set}, POST /plan [{"on",
"do", "times", "match", ...}]; GET /state, /stats, /transcript.  A plan's "do"
is no, bad, drop, done_drop, silent, slow, bye, cut or extra.

No password or address is kept in the statistics or the transcript.
"""

import argparse
import base64
import calendar
import email
import email.policy
import email.utils
import http.server
import json
import os
import re
import select
import socket
import ssl
import sys
import threading
import time

MONTHS = "Jan Feb Mar Apr May Jun Jul Aug Sep Oct Nov Dec".split()
DEFAULT_CAPS = "IMAP4rev1 IDLE STARTTLS UIDPLUS MOVE"
START_DATE = 1790894700
LITERAL = re.compile(r"\{(\d+)\}$")
TOKEN = re.compile(r'\x00(\d+)\x00|"((?:[^"\\]|\\.)*)"|(\([^()]*\))|([^\s]+)')
ITEM = re.compile(r"BODY(?:\.PEEK)?\[([^\]]*)\](?:<(\d+)(?:\.(\d+))?>)?|RFC822\.SIZE|INTERNALDATE|BODYSTRUCTURE|FLAGS|UID", re.I)


class Cut(Exception):
    """The connection is to be closed now."""


def header_word(text):
    if all(32 <= ord(c) < 127 for c in text):
        return text
    return "=?UTF-8?B?%s?=" % base64.b64encode(text.encode("utf-8")).decode("ascii")


def large_message():
    """A message of about 1.5 MiB: a file first, then its words in ISO-2022-JP."""
    words = "大きな添付のメールです。".encode("iso-2022-jp")
    data = base64.encodebytes(bytes(range(256)) * 6144).replace(b"\n", b"\r\n")
    head = ["From: Big <big@example.org>", "To: kei@example.net", "Subject: large",
            "Date: Wed, 7 Oct 2026 08:00:00 +0000", "Message-ID: <large@example.org>", "MIME-Version: 1.0",
            'Content-Type: multipart/mixed; boundary="L1"', "", "--L1",
            'Content-Type: application/octet-stream; name="big.bin"',
            'Content-Disposition: attachment; filename="big.bin"', "Content-Transfer-Encoding: base64", "", ""]
    middle = ["--L1", "Content-Type: text/plain; charset=iso-2022-jp", "Content-Transfer-Encoding: 7bit", "", ""]
    return "\r\n".join(head).encode() + data + "\r\n".join(middle).encode() + words + b"\r\n--L1--\r\n"


def make_raw(spec):
    """The bytes of a message described by the data."""
    if "raw64" in spec:
        return base64.b64decode(spec["raw64"])
    if spec.get("large"):
        return large_message()
    date = spec.get("date", START_DATE)
    lines = ["From: %s" % spec.get("from", "a@example.org"), "To: %s" % spec.get("to", "kei@example.net"),
             "Subject: %s" % header_word(spec.get("subject", "")), "Date: %s" % email.utils.formatdate(date),
             "Message-ID: %s" % spec.get("mid", "<%d@example.org>" % date), "MIME-Version: 1.0",
             "Content-Type: text/plain; charset=utf-8", "Content-Transfer-Encoding: 8bit", "", spec.get("body", "")]
    return ("\r\n".join(lines) + "\r\n").encode("utf-8")


def message_id(raw):
    head = raw.partition(b"\r\n\r\n")[0]
    return str(email.message_from_bytes(head, policy=email.policy.compat32).get("Message-ID", "")).strip()


class Mail:
    def __init__(self, uid, raw, flags, date):
        self.uid = uid
        self.raw = raw
        self.flags = flags
        self.date = date


class Folder:
    def __init__(self, item):
        self.name = item["name"]
        self.use = item.get("use", "")
        self.validity = item.get("validity", 1)
        self.literal = item.get("literal", False)
        self.noselect = item.get("noselect", False)
        self.next_uid = 1
        self.mails = []
        for spec in item.get("mail", []):
            self.add(make_raw(spec), set(spec.get("flags", [])), spec.get("date", START_DATE))
        for index in range(item.get("count", 0)):
            number = len(self.mails) + 1
            date = START_DATE + index * 3600
            spec = {"subject": "m%d" % number, "date": date, "mid": "<m%d.%s@example.org>" % (number, self.name)}
            self.add(make_raw(spec), set(), date)

    def add(self, raw, flags, date):
        mail = Mail(self.next_uid, raw, flags, date)
        self.next_uid += 1
        self.mails.append(mail)
        return mail

    def find(self, uid):
        return next((mail for mail in self.mails if mail.uid == uid), None)


class Store:
    """The mailboxes, settings, plans and counts, under one lock."""

    def __init__(self, data):
        self.lock = threading.RLock()
        self.waiters = []
        self.connections = 0
        self.reset(data)

    def reset(self, data):
        with self.lock:
            self.user = data.get("user", "kei@example.net")
            self.password = data.get("password", "")
            self.caps = data.get("caps", DEFAULT_CAPS)
            self.smtp_auth = data.get("smtp_auth", "PLAIN LOGIN")
            self.smtp_starttls = data.get("smtp_starttls", True)
            self.cert = data.get("cert", "good")
            self.greeting_delay = data.get("greeting_delay", 0)
            self.folders = {item["name"]: Folder(item) for item in data.get("folders", [])}
            self.smtp = []
            self.stats = {}
            self.transcript = []
            self.plans = []
            self.wake()

    def wake(self):
        """Tells the connections that are idling that something changed."""
        for waiter in self.waiters:
            try:
                waiter.send(b"x")
            except OSError:
                pass

    def change(self, request):
        with self.lock:
            op = request["op"]
            folder = self.folders.get(request.get("folder"))
            if op == "put":
                folder.add(make_raw(request), set(request.get("flags", [])), request.get("date", START_DATE))
            elif op == "flag":
                mail = folder.find(request["uid"])
                mail.flags.update(request.get("add", []))
                mail.flags.difference_update(request.get("remove", []))
            elif op == "remove":
                folder.mails.remove(folder.find(request["uid"]))
            elif op == "move":
                mail = folder.find(request["uid"])
                folder.mails.remove(mail)
                self.folders[request["to"]].add(mail.raw, mail.flags, mail.date)
            elif op == "folder_put":
                self.folders[request["folder"]] = Folder(dict(request, name=request["folder"]))
            elif op == "folder_remove":
                del self.folders[request["folder"]]
            elif op == "folder_rename":
                folder.name = request["to"]
                self.folders = {entry.name: entry for entry in self.folders.values()}
            elif op == "validity":
                folder.validity = request["value"]
                for number, mail in enumerate(folder.mails, 1):
                    mail.uid = number
                folder.next_uid = len(folder.mails) + 1
            elif op == "set":
                for key in ("caps", "password", "cert", "greeting_delay", "smtp_auth", "smtp_starttls"):
                    if key in request:
                        setattr(self, key, request[key])
            else:
                raise ValueError("unknown op")
            self.wake()

    def plan_and_count(self, on, line):
        with self.lock:
            self.stats[on] = self.stats.get(on, 0) + 1
            for plan in self.plans:
                if plan["on"] == on and plan.get("times", 1) > 0 and plan.get("match", "") in line:
                    plan["times"] = plan.get("times", 1) - 1
                    return plan
            return None

    def note(self, line):
        with self.lock:
            self.transcript.append(line)

    def state(self):
        with self.lock:
            folders = {}
            for folder in self.folders.values():
                rows = [[m.uid, sorted(m.flags), message_id(m.raw), len(m.raw)] for m in folder.mails]
                folders[folder.name] = {"mail": rows, "validity": folder.validity}
            return {"folders": folders, "smtp": self.smtp}


class Server:
    """The store and what every connection needs."""

    def __init__(self, store, contexts):
        self.store = store
        self.contexts = contexts


class Session:
    """A connection: its lines, and the one place every command goes through."""

    def __init__(self, server, conn):
        self.server = server
        self.store = server.store
        self.sock = conn
        self.buffer = b""

    def start_tls(self):
        context = self.server.contexts[self.store.cert]
        self.sock = context.wrap_socket(self.sock, server_side=True)
        self.buffer = b""

    def fill(self):
        data = self.sock.recv(4096)
        if not data:
            raise Cut
        self.buffer += data

    def line(self):
        while b"\r\n" not in self.buffer:
            self.fill()
        line, self.buffer = self.buffer.split(b"\r\n", 1)
        return line

    def exact(self, count):
        while len(self.buffer) < count:
            self.fill()
        data, self.buffer = self.buffer[:count], self.buffer[count:]
        return data

    def send(self, data):
        self.sock.sendall(data)

    def act(self, on, line, run, refuse, bye):
        """Looks up the plan, counts, does the deed and replies; True when the deed's reply was sent."""
        plan = self.store.plan_and_count(on, line)
        do = plan["do"] if plan else ""
        if do == "drop":
            raise Cut
        if do == "silent":
            time.sleep(plan.get("seconds", 5))
            raise Cut
        if do in ("no", "bad"):
            self.send(refuse(do, plan))
            return False
        if do == "bye":
            self.send(bye(plan))
            raise Cut
        if do == "slow":
            time.sleep(plan.get("seconds", 0.3))
        reply = run()
        if do == "done_drop":
            raise Cut
        if do == "cut":
            self.send(reply[:plan.get("bytes", 0)])
            raise Cut
        if do == "extra":
            reply = "".join(text + "\r\n" for text in plan.get("lines", [])).encode() + reply
        self.send(reply)
        return True


def section_bytes(raw, section):
    """BODY[section]: HEADER, TEXT, HEADER.FIELDS (...), a part's number, or "" for the whole."""
    head, _, body = raw.partition(b"\r\n\r\n")
    upper = section.upper()
    if upper == "":
        return raw
    if upper == "HEADER":
        return head + b"\r\n\r\n"
    if upper == "TEXT":
        return body
    if upper.startswith("HEADER.FIELDS"):
        wanted = [word.lower() for word in re.findall(r"[^\s()]+", section[len("HEADER.FIELDS"):])]
        kept, take = b"", False
        for line in head.split(b"\r\n"):
            if not line[:1].isspace():
                take = line.partition(b":")[0].decode("latin-1").lower() in wanted
            if take:
                kept += line + b"\r\n"
        return kept + b"\r\n"
    message = email.message_from_bytes(raw, policy=email.policy.compat32)
    part = message
    for number in section.split("."):
        if part.is_multipart():
            part = part.get_payload()[int(number) - 1]
        elif number != "1":
            return b""
    if part is message and not part.is_multipart():
        return body
    return part_body(part)


def part_body(part):
    payload = part.get_payload(decode=False)
    if isinstance(payload, str):
        return payload.encode("ascii", "surrogateescape")
    return b""


def imap_string(text):
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def body_structure(part):
    """BODYSTRUCTURE of a part (RFC 3501 7.4.2)."""
    if part.is_multipart():
        inner = "".join(body_structure(child) for child in part.get_payload())
        return "(%s %s)" % (inner, imap_string(part.get_content_subtype().upper()))
    params = []
    for key in ("charset", "name"):
        value = part.get_param(key)
        if value is not None:
            params += [imap_string(key.upper()), imap_string(str(value))]
    params_text = "(" + " ".join(params) + ")" if params else "NIL"
    encoding = str(part.get("Content-Transfer-Encoding", "7bit")).strip().upper()
    body = part_body(part)
    fields = "%s %s %s NIL NIL %s %d" % (imap_string(part.get_content_maintype().upper()),
                                         imap_string(part.get_content_subtype().upper()),
                                         params_text, imap_string(encoding), len(body))
    if part.get_content_maintype() == "text":
        fields += " %d" % body.count(b"\n")
    disposition = "NIL"
    if part.get_content_disposition() is not None:
        filename = part.get_param("filename", header="content-disposition")
        names = "(" + imap_string("FILENAME") + " " + imap_string(str(filename)) + ")" if filename else "NIL"
        disposition = "(%s %s)" % (imap_string(part.get_content_disposition().upper()), names)
    return "(%s NIL %s NIL NIL)" % (fields, disposition)


def number_set(spec, top):
    """A test of the numbers of a set such as "1,3:5,9:*"; "*" is top."""
    ranges = []
    for part in spec.split(","):
        first, _, last = part.partition(":")
        first = top if first == "*" else int(first)
        last = first if not last else (top if last == "*" else int(last))
        ranges.append((min(first, last), max(first, last)))
    return lambda number: any(low <= number <= high for low, high in ranges)


def decoded_words(raw):
    message = email.message_from_bytes(raw, policy=email.policy.default)
    words = [str(value) for value in message.values()]
    for part in message.walk():
        if not part.is_multipart() and part.get_content_maintype() == "text":
            words.append(part.get_content())
    return " ".join(words).casefold()


def search_tests(tokens, folder):
    """The tests of SEARCH criteria, all of which a message has to pass; None when not understood."""
    if tokens and tokens[0].upper() == "CHARSET":
        tokens = tokens[2:]
    top = folder.mails[-1].uid if folder.mails else 0
    tests = []
    while tokens:
        key = tokens.pop(0).upper()
        if key == "ALL":
            continue
        if key == "DELETED":
            tests.append(lambda m: "\\Deleted" in m.flags)
        elif key == "SINCE":
            day, month, year = tokens.pop(0).split("-")
            start = calendar.timegm((int(year), MONTHS.index(month) + 1, int(day), 0, 0, 0))
            tests.append(lambda m, start=start: m.date >= start)
        elif key == "UID":
            wanted = number_set(tokens.pop(0), top)
            tests.append(lambda m, wanted=wanted: wanted(m.uid))
        elif key == "HEADER":
            field, text = tokens.pop(0), tokens.pop(0).casefold()
            tests.append(lambda m, field=field, text=text: text in str(
                email.message_from_bytes(m.raw, policy=email.policy.default).get(field, "")).casefold())
        elif key in ("TEXT", "SUBJECT"):
            text = tokens.pop(0).casefold()
            if key == "TEXT":
                tests.append(lambda m, text=text: text in decoded_words(m.raw))
            else:
                tests.append(lambda m, text=text: text in str(
                    email.message_from_bytes(m.raw, policy=email.policy.default).get("Subject", "")).casefold())
        else:
            return None
    return tests


class ImapSession(Session):
    def __init__(self, server, conn, secure):
        super().__init__(server, conn)
        self.secure = secure
        self.selected = None
        self.readonly = False
        self.view = []
        self.logged_in = False
        self.upgrade = False
        self.ended = False

    def run(self):
        if self.secure:
            self.start_tls()
        time.sleep(self.store.greeting_delay)
        self.act("IMAP connect", "", lambda: b"* OK fake IMAP ready\r\n",
                 lambda do, plan: b"* BYE refused\r\n", lambda plan: b"* BYE refused\r\n")
        while not self.ended:
            self.command()

    def read_command(self):
        """A command's text, its literals put in as markers, and the literals."""
        text, literals = "", []
        while True:
            piece = self.line().decode("utf-8", "replace")
            found = LITERAL.search(piece)
            if not found:
                return text + piece, literals
            self.send(b"+ go ahead\r\n")
            text += piece[:found.start()] + "\x00%d\x00" % len(literals)
            literals.append(self.exact(int(found.group(1))))

    def command(self):
        text, literals = self.read_command()
        tag, _, rest = text.partition(" ")
        name, _, args = rest.partition(" ")
        name = name.upper()
        if name == "UID":
            sub, _, args = args.partition(" ")
            name = "UID " + sub.upper()
        if name in ("LOGIN", "AUTHENTICATE"):
            self.store.note("LOGIN <hidden>")
        else:
            self.store.note(re.sub("\x00\\d+\x00", "{literal}", text))
        sent = self.act(name, text, lambda: self.body(tag, name, args, literals),
                        lambda do, plan: ("%s %s %s\r\n" % (tag, do.upper(), plan.get("text", "refused"))).encode(),
                        lambda plan: ("* BYE %s\r\n" % plan.get("text", "going")).encode())
        if sent and self.upgrade:
            self.upgrade = False
            self.start_tls()
        if sent and name == "IDLE":
            self.idle(tag)

    def sync(self, name):
        """The untagged lines that bring the client's view of the selected folder up to date."""
        folder = self.selected
        if folder is None:
            return []
        lines = []
        if name.startswith("UID ") or name in ("NOOP", "EXPUNGE", "IDLE"):
            present = {mail.uid for mail in folder.mails}
            index = 0
            while index < len(self.view):
                if self.view[index] not in present:
                    del self.view[index]
                    lines.append("* %d EXPUNGE" % (index + 1))
                else:
                    index += 1
        known = set(self.view)
        fresh = [mail.uid for mail in folder.mails if mail.uid not in known]
        if fresh:
            self.view.extend(fresh)
            lines.append("* %d EXISTS" % len(self.view))
        return lines

    def body(self, tag, name, args, literals):
        """Does a command; its whole reply."""
        if name == "IDLE":
            return b"+ idling\r\n"
        open_to_all = ("CAPABILITY", "NOOP", "STARTTLS", "LOGIN", "LOGOUT")
        with self.store.lock:
            before = self.sync(name) if name not in ("SELECT", "EXAMINE") else []
            tokens = []
            for found in TOKEN.finditer(args):
                marker, quoted, group, atom = found.groups()
                if marker is not None:
                    tokens.append(literals[int(marker)].decode("utf-8", "replace"))
                elif quoted is not None:
                    tokens.append(re.sub(r"\\(.)", r"\1", quoted))
                else:
                    tokens.append(group or atom)
            if not self.logged_in and name not in open_to_all:
                out, status = b"", "BAD log in first"
            else:
                handler = getattr(self, "do_" + name.lower().replace(" ", "_"), None)
                out, status = handler(tokens, args, literals) if handler else (b"", "BAD unknown command")
            after = self.sync(name)
        head = "".join(line + "\r\n" for line in before).encode()
        tail = "".join(line + "\r\n" for line in after).encode()
        return head + out + tail + ("%s %s\r\n" % (tag, status)).encode()

    def do_capability(self, tokens, args, literals):
        return ("* CAPABILITY %s\r\n" % self.store.caps).encode(), "OK done"

    def do_noop(self, tokens, args, literals):
        return b"", "OK done"

    def do_starttls(self, tokens, args, literals):
        if self.secure or "STARTTLS" not in self.store.caps.split():
            return b"", "BAD no STARTTLS"
        self.upgrade = True
        self.secure = True
        return b"", "OK begin TLS"

    def do_login(self, tokens, args, literals):
        if len(tokens) != 2 or tokens[0] != self.store.user or tokens[1] != self.store.password:
            return b"", "NO [AUTHENTICATIONFAILED] wrong password"
        self.logged_in = True
        return b"", "OK logged in"

    def do_logout(self, tokens, args, literals):
        self.ended = True
        return b"* BYE bye\r\n", "OK bye"

    def do_list(self, tokens, args, literals):
        out = b""
        for folder in self.store.folders.values():
            attributes = ["\\HasNoChildren"] + ([folder.use] if folder.use else []) + (["\\Noselect"] if folder.noselect else [])
            line = '* LIST (%s) "/" ' % " ".join(attributes)
            if folder.literal:
                line += "{%d}\r\n%s" % (len(folder.name.encode()), folder.name)
            else:
                line += imap_string(folder.name)
            out += (line + "\r\n").encode()
        return out, "OK listed"

    def do_select(self, tokens, args, literals, readonly=False):
        folder = self.store.folders.get(tokens[0]) if tokens else None
        if folder is None or folder.noselect:
            self.selected = None
            return b"", "NO no such folder"
        self.selected = folder
        self.readonly = readonly
        self.view = [mail.uid for mail in folder.mails]
        out = "* %d EXISTS\r\n* 0 RECENT\r\n* OK [UIDVALIDITY %d]\r\n* OK [UIDNEXT %d]\r\n" % (
            len(self.view), folder.validity, folder.next_uid)
        return out.encode(), "OK [%s] selected" % ("READ-ONLY" if readonly else "READ-WRITE")

    def do_examine(self, tokens, args, literals):
        return self.do_select(tokens, args, literals, True)

    def fetch_items(self, mail, items, with_uid):
        """The data of one FETCH response, in the order asked for."""
        parts = []
        found_uid = False
        for found in ITEM.finditer(items):
            word = found.group(0).upper()
            if word == "UID":
                found_uid = True
                parts.append(b"UID %d" % mail.uid)
            elif word == "FLAGS":
                parts.append(("FLAGS (%s)" % " ".join(sorted(mail.flags))).encode())
            elif word == "RFC822.SIZE":
                parts.append(b"RFC822.SIZE %d" % len(mail.raw))
            elif word == "INTERNALDATE":
                t = time.gmtime(mail.date)
                parts.append(('INTERNALDATE "%02d-%s-%04d %02d:%02d:%02d +0000"'
                              % (t.tm_mday, MONTHS[t.tm_mon - 1], t.tm_year, t.tm_hour, t.tm_min, t.tm_sec)).encode())
            elif word == "BODYSTRUCTURE":
                message = email.message_from_bytes(mail.raw, policy=email.policy.compat32)
                parts.append(("BODYSTRUCTURE " + body_structure(message)).encode())
            else:
                section, start, length = found.group(1), found.group(2), found.group(3)
                data = section_bytes(mail.raw, section)
                label = "BODY[%s]" % section
                if start is not None:
                    label += "<%s>" % start
                    data = data[int(start):] if length is None else data[int(start):int(start) + int(length)]
                parts.append(("%s {%d}\r\n" % (label, len(data))).encode() + data)
        if with_uid and not found_uid:
            parts.insert(0, b"UID %d" % mail.uid)
        return b" ".join(parts)

    def fetch(self, args, by_uid):
        spec, _, items = args.partition(" ")
        if self.selected is None:
            return b"", "NO nothing selected"
        folder = self.selected
        top = (folder.mails[-1].uid if folder.mails else 0) if by_uid else len(self.view)
        wanted = number_set(spec, top)
        out = b""
        for number, uid in enumerate(self.view, 1):
            mail = folder.find(uid)
            if mail is None or not wanted(uid if by_uid else number):
                continue
            out += b"* %d FETCH (" % number + self.fetch_items(mail, items, by_uid) + b")\r\n"
        return out, "OK fetched"

    def do_fetch(self, tokens, args, literals):
        return self.fetch(args, False)

    def do_uid_fetch(self, tokens, args, literals):
        return self.fetch(args, True)

    def do_uid_search(self, tokens, args, literals):
        if self.selected is None:
            return b"", "NO nothing selected"
        tests = search_tests(tokens, self.selected)
        if tests is None:
            return b"", "BAD unknown criterion"
        found = [str(mail.uid) for mail in self.selected.mails if all(test(mail) for test in tests)]
        return ("* SEARCH %s\r\n" % " ".join(found)).replace(" \r\n", "\r\n").encode(), "OK searched"

    def chosen(self, spec):
        """The selected folder's messages of a UID set."""
        mails = self.selected.mails
        wanted = number_set(spec, mails[-1].uid if mails else 0)
        return [mail for mail in mails if wanted(mail.uid)]

    def do_uid_store(self, tokens, args, literals):
        if self.selected is None or self.readonly:
            return b"", "NO cannot store"
        mode, names = tokens[1].upper(), tokens[2].strip("()").split()
        out = b""
        for mail in self.chosen(tokens[0]):
            if mode.startswith("+"):
                mail.flags.update(names)
            elif mode.startswith("-"):
                mail.flags.difference_update(names)
            else:
                mail.flags = set(names)
            if "SILENT" not in mode and mail.uid in self.view:
                out += ("* %d FETCH (UID %d FLAGS (%s))\r\n"
                        % (self.view.index(mail.uid) + 1, mail.uid, " ".join(sorted(mail.flags)))).encode()
        self.store.wake()
        return out, "OK stored"

    def copy_to(self, tokens):
        """Copies the chosen messages; the COPYUID code (or ""), or None when the folder is missing."""
        target = self.store.folders.get(tokens[1])
        if target is None:
            return None, []
        sources = self.chosen(tokens[0])
        copies = [target.add(mail.raw, set(mail.flags), mail.date) for mail in sources]
        code = ""
        if "UIDPLUS" in self.store.caps.split() and sources:
            code = "[COPYUID %d %s %s] " % (target.validity, ",".join(str(m.uid) for m in sources),
                                           ",".join(str(m.uid) for m in copies))
        return code, sources

    def do_uid_copy(self, tokens, args, literals):
        if self.selected is None:
            return b"", "NO nothing selected"
        code, _ = self.copy_to(tokens)
        if code is None:
            return b"", "NO [TRYCREATE] no such folder"
        self.store.wake()
        return b"", "OK %scopied" % code

    def do_uid_move(self, tokens, args, literals):
        if "MOVE" not in self.store.caps.split():
            return b"", "BAD unknown command"
        if self.selected is None or self.readonly:
            return b"", "NO cannot move"
        code, sources = self.copy_to(tokens)
        if code is None:
            return b"", "NO [TRYCREATE] no such folder"
        for mail in sources:
            self.selected.mails.remove(mail)
        self.store.wake()
        return ("* OK %smoved\r\n" % code).encode() if code else b"", "OK moved"

    def expunge(self, mails):
        if self.selected is None or self.readonly:
            return b"", "NO cannot expunge"
        for mail in mails:
            if "\\Deleted" in mail.flags:
                self.selected.mails.remove(mail)
        self.store.wake()
        return b"", "OK expunged"

    def do_expunge(self, tokens, args, literals):
        return self.expunge(list(self.selected.mails) if self.selected else [])

    def do_uid_expunge(self, tokens, args, literals):
        if "UIDPLUS" not in self.store.caps.split():
            return b"", "BAD unknown command"
        return self.expunge(self.chosen(tokens[0]) if self.selected else [])

    def do_append(self, tokens, args, literals):
        folder = self.store.folders.get(tokens[0]) if tokens else None
        if folder is None or not literals:
            return b"", "NO [TRYCREATE] no such folder"
        flags = set(tokens[1].strip("()").split()) if len(tokens) > 2 and tokens[1].startswith("(") else set()
        mail = folder.add(literals[-1], flags, int(time.time()))
        self.store.wake()
        code = "[APPENDUID %d %d] " % (folder.validity, mail.uid) if "UIDPLUS" in self.store.caps.split() else ""
        return b"", "OK %sappended" % code

    def idle(self, tag):
        """Tells the changes of the selected folder until DONE."""
        wake_read, wake_write = socket.socketpair()
        wake_write.setblocking(False)
        with self.store.lock:
            self.store.waiters.append(wake_write)
        try:
            while True:
                with self.store.lock:
                    lines = self.sync("IDLE")
                if lines:
                    self.send("".join(line + "\r\n" for line in lines).encode())
                pending = getattr(self.sock, "pending", lambda: 0)()
                if b"\r\n" not in self.buffer and not pending:
                    ready = select.select([self.sock, wake_read], [], [])[0]
                    if wake_read in ready:
                        wake_read.recv(4096)
                    if self.sock not in ready:
                        continue
                self.line()
                break
        finally:
            with self.store.lock:
                self.store.waiters.remove(wake_write)
            wake_read.close()
            wake_write.close()
        self.send(("%s OK idle done\r\n" % tag).encode())


class SmtpSession(Session):
    def __init__(self, server, conn, secure):
        super().__init__(server, conn)
        self.secure = secure
        self.authed = False
        self.sender = None
        self.receivers = []

    def step(self, on, line, run):
        """One SMTP command through the plan; True when its reply was sent."""
        return self.act(on, line, run,
                        lambda do, plan: ("%d %s\r\n" % (plan.get("code", 550 if do == "no" else 500),
                                                        plan.get("text", "refused"))).encode(),
                        lambda plan: b"421 going\r\n")

    def run(self):
        if self.secure:
            self.start_tls()
        time.sleep(self.store.greeting_delay)
        self.step("SMTP connect", "", lambda: b"220 fake SMTP ready\r\n")
        while True:
            text = self.line().decode("utf-8", "replace")
            verb = text.split(" ", 1)[0].upper()
            if verb == "EHLO":
                self.store.note("EHLO")
                self.step("SMTP EHLO", text, self.hello)
            elif verb == "STARTTLS":
                self.store.note("STARTTLS")
                offered = not self.secure and self.store.smtp_starttls
                sent = self.step("SMTP STARTTLS", text, lambda: b"220 go ahead\r\n" if offered else b"502 not offered\r\n")
                if sent and offered:
                    self.start_tls()
                    self.secure = True
            elif verb == "AUTH":
                self.auth(text)
            elif verb == "MAIL":
                self.store.note("MAIL <hidden>")
                self.step("SMTP MAIL", text, lambda: self.envelope(text, True))
            elif verb == "RCPT":
                self.store.note("RCPT <hidden>")
                self.step("SMTP RCPT", text, lambda: self.envelope(text, False))
            elif verb == "DATA":
                self.store.note("DATA")
                if self.step("SMTP DATA", text, lambda: b"354 go\r\n"):
                    self.message()
            elif verb == "QUIT":
                self.store.note("QUIT")
                self.step("SMTP QUIT", text, lambda: b"221 bye\r\n")
                return
            else:
                self.send(b"502 unknown\r\n")

    def hello(self):
        out = "250-fake\r\n"
        if not self.secure and self.store.smtp_starttls:
            out += "250-STARTTLS\r\n"
        return (out + "250-8BITMIME\r\n250 AUTH %s\r\n" % self.store.smtp_auth).encode()

    def auth(self, text):
        words = text.split(" ")
        method = words[1].upper() if len(words) > 1 else ""
        self.store.note("LOGIN <hidden>")
        if not self.secure:
            self.send(b"530 TLS first\r\n")
            return
        if method == "LOGIN":
            self.send(b"334 VXNlcm5hbWU6\r\n")
            user = base64.b64decode(self.line())
            self.send(b"334 UGFzc3dvcmQ6\r\n")
            password = base64.b64decode(self.line())
            self.store.note("LOGIN <hidden>")
        else:
            blob = base64.b64decode(words[2]) if len(words) > 2 else b""
            _, user, password = (blob.split(b"\0") + [b"", b""])[:3]
        good = user.decode("utf-8", "replace") == self.store.user and password.decode("utf-8", "replace") == self.store.password

        def check():
            with self.store.lock:
                key = "SMTP AUTH " + method
                self.store.stats[key] = self.store.stats.get(key, 0) + 1
            self.authed = good
            return b"235 ok\r\n" if good else b"535 bad credentials\r\n"

        self.step("SMTP AUTH", text.split(" ")[0], check)

    def envelope(self, text, is_sender):
        if not self.authed:
            return b"530 auth first\r\n"
        address = text[text.find("<") + 1:text.rfind(">")]
        if is_sender:
            self.sender, self.receivers = address, []
        else:
            self.receivers.append(address)
        return b"250 ok\r\n"

    def message(self):
        lines = []
        while True:
            line = self.line()
            if line == b".":
                break
            lines.append(line[1:] if line.startswith(b".") else line)
        raw = b"".join(line + b"\r\n" for line in lines)

        def keep():
            with self.store.lock:
                self.store.smtp.append({"from": self.sender, "mid": message_id(raw), "size": len(raw), "to": list(self.receivers)})
                sent = next((f for f in self.store.folders.values() if f.use == "\\Sent"), None)
                if "X-GM-EXT-1" in self.store.caps.split() and sent is not None:
                    sent.add(raw, {"\\Seen"}, int(time.time()))
                    self.store.wake()
            return b"250 queued\r\n"

        self.step("SMTP .", "", keep)


class Control(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def answer(self, value):
        data = json.dumps(value, separators=(",", ":")).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        store = self.server.store
        with store.lock:
            if self.path == "/state":
                self.answer(store.state())
            elif self.path == "/stats":
                self.answer({"commands": store.stats, "connections": store.connections})
            elif self.path == "/transcript":
                self.answer({"lines": store.transcript})
            else:
                self.send_error(404)

    def do_POST(self):
        store = self.server.store
        request = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
        if self.path == "/reset":
            store.reset(request["data"])
        elif self.path == "/change":
            store.change(request)
        elif self.path == "/plan":
            with store.lock:
                store.plans = request
        else:
            self.send_error(404)
            return
        self.answer({})


def serve(server, listener, kind, secure):
    while True:
        conn, _ = listener.accept()
        threading.Thread(target=handle, args=(server, conn, kind, secure), daemon=True).start()


def handle(server, conn, kind, secure):
    with server.store.lock:
        server.store.connections += 1
    session = kind(server, conn, secure)
    try:
        session.run()
    except (Cut, ssl.SSLError, OSError):
        pass
    finally:
        session.sock.close()
        with server.store.lock:
            server.store.connections -= 1


def start(data, contexts):
    """Opens the five ports; the store and their numbers."""
    server = Server(Store(data), contexts)
    ports = []
    for kind, secure in ((ImapSession, True), (ImapSession, False), (SmtpSession, True), (SmtpSession, False)):
        listener = socket.create_server(("127.0.0.1", 0))
        ports.append(listener.getsockname()[1])
        threading.Thread(target=serve, args=(server, listener, kind, secure), daemon=True).start()
    control = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Control)
    control.daemon_threads = True
    control.store = server.store
    ports.append(control.server_address[1])
    threading.Thread(target=control.serve_forever, daemon=True).start()
    return server.store, ports


def context_of(cert, key):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    return context


class Client:
    """The self-test's side of an IMAP connection over the plain port."""

    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.file = self.sock.makefile("rb")
        self.number = 0
        self.until(b"* OK")

    def until(self, prefix):
        lines = []
        while True:
            line = self.file.readline()
            assert line, "closed"
            lines.append(line)
            if line.startswith(prefix):
                return b"".join(lines)

    def command(self, text, literal=None):
        self.number += 1
        tag = "t%d " % self.number
        if literal is None:
            self.sock.sendall((tag + text + "\r\n").encode())
        else:
            self.sock.sendall((tag + text + " {%d}\r\n" % len(literal)).encode())
            self.until(b"+")
            self.sock.sendall(literal + b"\r\n")
        return self.until(tag.encode())


def self_test(contexts):
    """Checks what Mail's parts do not use yet, over a socket."""
    day = 86400
    data = {"password": "self", "folders": [
        {"name": "INBOX", "validity": 7, "mail": [
            {"subject": "one", "date": START_DATE - 3 * day, "mid": "<one@x>", "body": "plain"},
            {"subject": "two", "date": START_DATE, "mid": "<two@x>", "body": "東京の天気"}]},
        {"name": "Archive", "validity": 9, "use": "\\Archive"}]}
    store, ports = start(data, contexts)
    client = Client(ports[1])
    assert b" OK" in client.command('LOGIN "kei@example.net" "self"')
    client.command("SELECT INBOX")
    since = time.gmtime(START_DATE - day)
    reply = client.command("UID SEARCH SINCE %d-%s-%d" % (since.tm_mday, MONTHS[since.tm_mon - 1], since.tm_year))
    assert b"* SEARCH 2\r\n" in reply, reply
    reply = client.command('UID SEARCH HEADER Message-ID "<one@x>"')
    assert b"* SEARCH 1\r\n" in reply, reply
    reply = client.command("UID SEARCH CHARSET UTF-8 TEXT", "天気".encode())
    assert b"* SEARCH 2\r\n" in reply, reply
    reply = client.command("UID COPY 2 Archive")
    assert b"[COPYUID 9 2 1]" in reply, reply
    reply = client.command("APPEND Archive (\\Seen)", b"Subject: added\r\n\r\ntext\r\n")
    assert b"[APPENDUID 9 2]" in reply, reply
    reply = client.command("UID FETCH 1 (BODY.PEEK[HEADER.FIELDS (Subject)] BODY.PEEK[TEXT])")
    assert len(re.findall(rb"\{\d+\}\r\n", reply)) == 2, reply
    assert b"BODY[HEADER.FIELDS (Subject)] {16}\r\nSubject: one\r\n\r\n" in reply, reply
    assert b"BODY[TEXT] {7}\r\nplain\r\n" in reply, reply
    client.number += 1
    client.sock.sendall(("t%d IDLE\r\n" % client.number).encode())
    client.until(b"+")
    store.change({"op": "remove", "folder": "INBOX", "uid": 1})
    assert b"* 1 EXPUNGE\r\n" in client.until(b"* 1 EXPUNGE")
    client.sock.sendall(b"DONE\r\n")
    client.until(("t%d OK" % client.number).encode())
    print("self-test: ok")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--self-test", action="store_true")
    for name in ("cert", "key", "bad-cert", "bad-key", "port-file", "data"):
        parser.add_argument("--" + name)
    options = parser.parse_args()
    contexts = {"good": context_of(options.cert, options.key)}
    if options.bad_cert:
        contexts["bad"] = context_of(options.bad_cert, options.bad_key)
    if options.self_test:
        self_test(contexts)
        return
    with open(options.data, encoding="utf-8") as handle:
        data = json.load(handle)
    _, ports = start(data, contexts)
    with open(options.port_file + ".new", "w") as handle:
        handle.write(" ".join(str(port) for port in ports) + "\n")
    os.replace(options.port_file + ".new", options.port_file)
    while True:
        time.sleep(3600)


if __name__ == "__main__":
    main()
