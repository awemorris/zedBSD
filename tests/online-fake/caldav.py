#!/usr/bin/python3
# A fake of a CalDAV service like iCloud's for tests/online-fake/server.py: the
# way from the start address to the principal, the calendar home and the list
# of the calendars, each answered with PROPFIND.  A request at the start address
# goes on to the account's own host with a redirect.  The events of a calendar
# are read with REPORT (sync-collection, calendar-multiget) and, where there is
# no sync-collection, listed with PROPFIND.  PUT and DELETE answer 501.
#
# Data: {"user": "address", "password": "secret", "shard": "host:port" or
# absent, "hops": N, "location": "relative" or absent, "prefix": "D" or "x",
# "href": "path" or "absolute", "scheduling": bool, "sync": bool,
# "principal": bool, "home_missing": bool, "home": "/123/calendars/",
# "addresses": ["mailto:...", ...], "calendars": [{"path", "name", "color",
# "order", "components": [...], "privileges": [...], "subscribed": bool,
# "kind": "calendar" or "inbox", "sync": bool, "ctag"}]}.  A member left out of
# a calendar is answered as a property the service does not have.
#
# "shard" redirects every request whose Host is another one.  "hops" makes N
# redirects before the principal ("location": "relative" gives relative ones).
# A rule of the plan may give "broken_xml" to answer a text that does not end.
#
# The objects of the calendars: "objects": {"<calendar path>": {"x.ics": text}}.
# Every change has a number; a sync token is a URL ending in one.  "truncate": N
# gives N changes an answer and a 507 for the rest; "cdata" writes the objects
# in CDATA sections; "omit": [names] leaves objects out of a multiget's answer,
# "gone_in_multiget": [names] answers them 404 there; "reply_tilde": true
# writes "~" of an address as "%7E" in a multiget's answer; "expire_status":
# the status for an expired token (403).
#
# Changes: "load" with "data", "calendar_put" with "calendar", "calendar_remove"
# with "path", "home_move" with "home", "object_put" with "calendar", "name" and
# "text", "object_remove" with "calendar" and "name", "object_fill" with
# "calendar", "count", "size" and "prefix" (objects with a long description),
# "set" with "data" (members of the data), "expire".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import base64
import json
import threading
import urllib.parse
import xml.etree.ElementTree

DAV = "DAV:"
CALDAV = "urn:ietf:params:xml:ns:caldav"
APPLE = "http://apple.com/ns/ical/"
SERVER = "http://calendarserver.org/ns/"

XML_HEADERS = {"Content-Type": "application/xml; charset=utf-8"}

TOKEN = "http://example.invalid/ns/sync/"

# The redirect statuses, taken in turn by the hops.
MOVES = [301, 302, 307, 308]


def escape(text):
    return str(text).replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace('"', "&quot;")


class Names:
    """The prefixes a reply writes the name spaces with."""

    def __init__(self, style):
        if style == "x":
            self.prefix = {DAV: "x", CALDAV: "y", APPLE: "z", SERVER: "w"}
        else:
            self.prefix = {DAV: "D", CALDAV: "C", APPLE: "A", SERVER: "S"}

    def open(self, space, name, attributes=""):
        return "<%s:%s%s>" % (self.prefix[space], name, attributes)

    def close(self, space, name):
        return "</%s:%s>" % (self.prefix[space], name)

    def empty(self, space, name, attributes=""):
        return "<%s:%s%s/>" % (self.prefix[space], name, attributes)

    def element(self, space, name, inside):
        return self.open(space, name) + inside + self.close(space, name)

    def root(self, inside):
        head = "".join(' xmlns:%s="%s"' % (prefix, space) for space, prefix in self.prefix.items())
        return ('<?xml version="1.0" encoding="utf-8"?>\n' + self.open(DAV, "multistatus", head) + inside +
                self.close(DAV, "multistatus"))


def propstat(names, found, missing):
    parts = ""
    if found:
        parts += names.element(DAV, "propstat", names.element(DAV, "prop", "".join(found)) +
                               names.element(DAV, "status", "HTTP/1.1 200 OK"))
    if missing:
        parts += names.element(DAV, "propstat",
                               names.element(DAV, "prop", "".join(names.empty(space, name) for space, name in missing)) +
                               names.element(DAV, "status", "HTTP/1.1 404 Not Found"))
    return parts


def response(names, href, found, missing):
    return names.element(DAV, "response", names.element(DAV, "href", escape(href)) + propstat(names, found, missing))


class CalDavStore:
    def __init__(self):
        self.lock = threading.Lock()
        self.data = {}
        self.sequence = 1
        self.floor = 0
        self.objects = {}
        self.removed = {}
        self.ctags = {}

    def load(self, data):
        with self.lock:
            self.data = json.loads(json.dumps(data))
            self.data.setdefault("home", "/123/calendars/")
            self.data.setdefault("calendars", [])
            self.sequence = 1
            self.floor = 0
            self.objects = {}
            self.removed = {}
            self.ctags = {}
            for calendar, objects in self.data.pop("objects", {}).items():
                for name, text in objects.items():
                    self.put(calendar, name, text)

    def put(self, calendar, name, text):
        self.sequence += 1
        self.objects.setdefault(calendar, {})[name] = (self.sequence, text)
        self.removed.get(calendar, {}).pop(name, None)
        self.ctags[calendar] = self.sequence

    def remove(self, calendar, name):
        if self.objects.get(calendar, {}).pop(name, None) is None:
            return
        self.sequence += 1
        self.removed.setdefault(calendar, {})[name] = self.sequence
        self.ctags[calendar] = self.sequence

    def change(self, payload):
        op = payload.get("op")
        if op == "load":
            self.load(payload.get("data", {}))
            return
        with self.lock:
            calendars = self.data.setdefault("calendars", [])
            if op == "calendar_put":
                entry = dict(payload["calendar"])
                for index, old in enumerate(calendars):
                    if old["path"] == entry["path"]:
                        calendars[index] = entry
                        return
                calendars.append(entry)
            elif op == "calendar_remove":
                self.data["calendars"] = [c for c in calendars if c["path"] != payload["path"]]
            elif op == "home_move":
                self.data["home"] = payload["home"]
            elif op == "object_put":
                self.put(payload["calendar"], payload["name"], payload["text"])
            elif op == "object_fill":
                for index in range(int(payload["count"])):
                    name = "%s%02d.ics" % (payload["prefix"], index)
                    text = ("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:%s@fake\r\n"
                            "DTSTART:20260105T090000Z\r\nDTEND:20260105T100000Z\r\nSUMMARY:Large\r\n"
                            "X-PAD:%s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n") % (name, "a" * int(payload["size"]))
                    self.put(payload["calendar"], name, text)
            elif op == "object_remove":
                self.remove(payload["calendar"], payload["name"])
            elif op == "expire":
                self.sequence += 1000
                self.floor = self.sequence
            elif op == "set":
                self.data.update(payload["data"])

    def get_stats(self):
        return {"created": 0, "duplicate_creates": 0}

    def get_data(self):
        with self.lock:
            return {"calendars": [c["path"] for c in self.data.get("calendars", [])]}

    def authorized(self, headers):
        value = headers.get("authorization", "")
        if not value.lower().startswith("basic "):
            return False
        try:
            user, secret = base64.b64decode(value[6:].strip(), validate=True).decode("utf-8").split(":", 1)
        except ValueError:
            return False
        return user == self.data.get("user") and secret == self.data.get("password")

    def href(self, req, path):
        if self.data.get("href") != "absolute":
            return path
        return "https://%s%s" % (req["headers"].get("host", ""), path)

    def moved(self, req):
        """The redirect this request gets, or None."""
        host = req["headers"].get("host", "").lower()
        shard = str(self.data.get("shard", "")).lower()
        if shard and host != shard:
            return (301, {"Location": "https://%s%s" % (shard, req["path"])}, b"")
        hops = int(self.data.get("hops", 0))
        path = req["path"]
        step = 0
        if path.startswith("/hop/"):
            step = int(path[5:])
        elif path != "/":
            return None
        if step >= hops:
            return None
        target = "/hop/%d" % (step + 1)
        if self.data.get("location") == "relative":
            target = "hop/%d" % (step + 1) if step == 0 else str(step + 1)
        return (MOVES[step % len(MOVES)], {"Location": target}, b"")

    def handle(self, req):
        with self.lock:
            if req["method"] not in ("PROPFIND", "REPORT"):
                return (501, {"Content-Type": "text/plain"}, b"not implemented")
            if not self.authorized(req["headers"]):
                return (401, {"Content-Type": "text/plain"}, b"unauthorized")
            moved = self.moved(req)
            if moved is not None:
                return moved
            return self.answer(req)

    def answer(self, req):
        names = Names(self.data.get("prefix", "D"))
        body = req["body"].decode("utf-8", errors="replace")
        depth = req["headers"].get("depth", "")
        path = req["path"]
        home = self.data["home"]
        if req["do"].get("broken_xml"):
            text = names.open(DAV, "multistatus", ' xmlns:%s="DAV:"' % names.prefix[DAV])
            return (207, dict(XML_HEADERS), text.encode("utf-8"))
        headers = dict(XML_HEADERS)
        if path.startswith(home) and path != home:
            return self.collection(req, names, path[len(home):].rstrip("/"), body)
        if req["method"] != "PROPFIND":
            return (501, {"Content-Type": "text/plain"}, b"not implemented")
        if path == "/" or path.startswith("/hop/"):
            text = self.principal(req, names)
        elif path == "/123/principal/":
            text = self.home(req, names)
        elif path == home and depth == "1" and "resourcetype" in body and not self.data.get("home_missing"):
            text = self.list(req, names)
            headers["DAV"] = "1, 2, 3, access-control, calendar-access"
            if self.data.get("scheduling"):
                headers["DAV"] += ", calendar-auto-schedule"
        else:
            return (404, {"Content-Type": "text/plain"}, b"not found")
        return (207, headers, names.root(text).encode("utf-8"))

    def entry(self, calendar):
        for entry in self.data["calendars"]:
            if entry["path"] == calendar:
                return entry
        return None

    def collection(self, req, names, calendar, body):
        """The requests at a calendar's own collection."""
        entry = self.entry(calendar)
        if entry is None:
            return (404, {"Content-Type": "text/plain"}, b"not found")
        root = xml.etree.ElementTree.fromstring(body)
        if req["method"] == "PROPFIND" and req["headers"].get("depth") == "1":
            return self.listing(req, names, calendar)
        if req["method"] == "REPORT" and root.tag == "{%s}sync-collection" % DAV:
            if not entry.get("sync", self.data.get("sync", True)):
                return (501, {"Content-Type": "text/plain"}, b"not implemented")
            return self.sync(req, names, calendar, root)
        if req["method"] == "REPORT" and root.tag == "{%s}calendar-multiget" % CALDAV:
            return self.multiget(req, names, calendar, root)
        return (501, {"Content-Type": "text/plain"}, b"not implemented")

    def address(self, req, calendar, name):
        return self.href(req, self.data["home"] + calendar + "/" + name)

    def etag_of(self, sequence):
        return '"%d"' % sequence

    def version(self, names, sequence):
        return names.element(DAV, "getetag", escape(self.etag_of(sequence)))

    def status(self, names, href, status, inside=""):
        return names.element(DAV, "response", names.element(DAV, "href", escape(href)) +
                             names.element(DAV, "status", status) + inside)

    def listing(self, req, names, calendar):
        collection = names.element(DAV, "resourcetype", names.empty(DAV, "collection"))
        text = response(names, self.address(req, calendar, ""), [collection], [(DAV, "getetag")])
        for name, (sequence, _) in sorted(self.objects.get(calendar, {}).items()):
            text += response(names, self.address(req, calendar, name), [self.version(names, sequence)], [])
        return (207, dict(XML_HEADERS), names.root(text).encode("utf-8"))

    def sync(self, req, names, calendar, root):
        token = (root.findtext("{%s}sync-token" % DAV) or "").strip()
        since = 0
        if token:
            since = int(token[len(TOKEN):]) if token.startswith(TOKEN) else -1
            if since < self.floor or since > self.sequence:
                error = ('<?xml version="1.0" encoding="utf-8"?>\n'
                         '<D:error xmlns:D="DAV:"><D:valid-sync-token/></D:error>')
                return (int(self.data.get("expire_status", 403)), dict(XML_HEADERS), error.encode("utf-8"))
        changes = [(sequence, name, True) for name, (sequence, _) in self.objects.get(calendar, {}).items()
                   if sequence > since]
        if since:
            changes += [(sequence, name, False) for name, sequence in self.removed.get(calendar, {}).items()
                        if sequence > since]
        changes.sort()
        last = self.sequence
        limit = int(self.data.get("truncate", 0))
        cut = bool(limit) and len(changes) > limit
        if cut:
            changes = changes[:limit]
            last = changes[-1][0]
        text = ""
        for sequence, name, present in changes:
            href = self.address(req, calendar, name)
            if present:
                text += response(names, href, [self.version(names, sequence)], [])
            else:
                text += self.status(names, href, "HTTP/1.1 404 Not Found")
        if cut:
            error = names.element(DAV, "error", names.empty(DAV, "number-of-matches-within-limits"))
            text += self.status(names, self.address(req, calendar, ""), "HTTP/1.1 507 Insufficient Storage", error)
        text += names.element(DAV, "sync-token", TOKEN + str(last))
        return (207, dict(XML_HEADERS), names.root(text).encode("utf-8"))

    def multiget(self, req, names, calendar, root):
        objects = self.objects.get(calendar, {})
        by_name = {urllib.parse.unquote(name): name for name in objects}
        prefix = self.data["home"] + calendar + "/"
        text = ""
        for element in root.findall("{%s}href" % DAV):
            asked = (element.text or "").strip()
            path = urllib.parse.urlsplit(asked).path
            wanted = urllib.parse.unquote(path[len(prefix):]) if path.startswith(prefix) else None
            name = by_name.get(wanted)
            if name is not None and name in self.data.get("omit", []):
                continue
            reply = self.href(req, path)
            if self.data.get("reply_tilde"):
                reply = reply.replace("~", "%7E")
            if name is None or name in self.data.get("gone_in_multiget", []):
                text += self.status(names, reply, "HTTP/1.1 404 Not Found")
                continue
            sequence, content = objects[name]
            if self.data.get("cdata"):
                data = "<![CDATA[%s]]>" % content
            else:
                data = escape(content)
            text += response(names, reply, [self.version(names, sequence),
                                            names.element(CALDAV, "calendar-data", data)], [])
        return (207, dict(XML_HEADERS), names.root(text).encode("utf-8"))

    def principal(self, req, names):
        if not self.data.get("principal", True):
            return response(names, self.href(req, req["path"]), [], [(DAV, "current-user-principal")])
        inside = names.element(DAV, "current-user-principal",
                               names.element(DAV, "href", escape(self.href(req, "/123/principal/"))))
        return response(names, self.href(req, req["path"]), [inside], [])

    def home(self, req, names):
        home = names.element(CALDAV, "calendar-home-set",
                             names.element(DAV, "href", escape(self.href(req, self.data["home"]))))
        found = [home]
        missing = []
        if "addresses" in self.data:
            hrefs = "".join(names.element(DAV, "href", escape(a)) for a in self.data["addresses"])
            found.append(names.element(CALDAV, "calendar-user-address-set", hrefs))
        else:
            missing.append((CALDAV, "calendar-user-address-set"))
        return response(names, self.href(req, req["path"]), found, missing)

    def list(self, req, names):
        home = self.data["home"]
        collection = names.element(DAV, "resourcetype", names.empty(DAV, "collection"))
        text = response(names, self.href(req, home), [collection], [(CALDAV, "supported-calendar-component-set")])
        for calendar in self.data["calendars"]:
            text += self.calendar(req, names, calendar)
        return text

    def calendar(self, req, names, calendar):
        path = self.data["home"] + calendar["path"] + "/"
        found = []
        missing = []
        kind = calendar.get("kind", "calendar")
        types = names.empty(DAV, "collection")
        if kind == "calendar":
            types += names.empty(CALDAV, "calendar")
        else:
            types += names.empty(CALDAV, "schedule-inbox")
        if calendar.get("subscribed"):
            types += names.empty(SERVER, "subscribed")
        found.append(names.element(DAV, "resourcetype", types))

        def plain(key, space, name, value):
            if key in calendar:
                found.append(names.element(space, name, value))
            else:
                missing.append((space, name))

        plain("name", DAV, "displayname", escape(calendar.get("name", "")))
        plain("color", APPLE, "calendar-color", escape(calendar.get("color", "")))
        plain("order", APPLE, "calendar-order", escape(calendar.get("order", "")))
        components = "".join(names.empty(CALDAV, "comp", ' name="%s"' % escape(c)) for c in calendar.get("components", []))
        plain("components", CALDAV, "supported-calendar-component-set", components)
        privileges = "".join(names.element(DAV, "privilege", names.empty(DAV, p)) for p in calendar.get("privileges", []))
        plain("privileges", DAV, "current-user-privilege-set", privileges)
        if calendar["path"] in self.ctags:
            found.append(names.element(SERVER, "getctag", "ctag-%d" % self.ctags[calendar["path"]]))
        else:
            plain("ctag", SERVER, "getctag", escape(calendar.get("ctag", "")))
        if calendar.get("sync", self.data.get("sync", True)):
            found.append(names.element(DAV, "sync-token", "https://example.invalid/sync/1"))
            report = names.element(DAV, "supported-report",
                                   names.element(DAV, "report", names.empty(DAV, "sync-collection")))
            found.append(names.element(DAV, "supported-report-set", report))
        else:
            missing.append((DAV, "sync-token"))
            missing.append((DAV, "supported-report-set"))
        return response(names, self.href(req, path), found, missing)


STORE = CalDavStore()


def init(data):
    STORE.load(data)


def change(payload):
    STORE.change(payload)


def get_stats():
    return STORE.get_stats()


def get_data():
    return STORE.get_data()


def handle(req):
    return STORE.handle(req)
