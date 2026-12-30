#!/usr/bin/python3
# A fake of Microsoft Graph's calendars for tests/online-fake/server.py: the
# list of calendars, paged with a link, with the header a real request needs.
# A rule of the server's plan may give "next_link" to send another next link.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import json
import threading
import urllib.parse

JSON_HEADERS = {"Content-Type": "application/json"}


def reply(status, value):
    return (status, dict(JSON_HEADERS), json.dumps(value, separators=(",", ":")).encode("utf-8"))


def error_reply(status, code):
    return reply(status, {"error": {"code": code, "message": code}})


class CalendarStore:
    def __init__(self):
        self.lock = threading.Lock()
        self.calendars = []
        self.page_size = 100

    def load(self, data):
        with self.lock:
            self.calendars = [dict(c) for c in data.get("calendars", [])]
            self.page_size = int(data.get("page_size", 100))

    def change(self, payload):
        op = payload.get("op")
        if op == "load":
            self.load(payload.get("data", {}))
            return
        with self.lock:
            if op == "calendar_put":
                entry = dict(payload["calendar"])
                for index, old in enumerate(self.calendars):
                    if old["id"] == entry["id"]:
                        self.calendars[index] = entry
                        return
                self.calendars.append(entry)
            elif op == "calendar_remove":
                self.calendars = [c for c in self.calendars if c["id"] != payload["id"]]

    def list_calendars(self, req):
        port = req["port"]
        query = req["query"]
        with self.lock:
            start = int(query.get("$skiptoken", ["0"])[0])
            entries = self.calendars[start:start + self.page_size]
            end = start + len(entries)
            out = {"value": entries}
            if end < len(self.calendars):
                token = urllib.parse.quote(str(end))
                out["@odata.nextLink"] = f"https://127.0.0.1:{port}/v1.0/me/calendars?$top=100&$skiptoken={token}"
        forced = req.get("do", {}).get("next_link")
        if forced:
            out["@odata.nextLink"] = forced
        return reply(200, out)

    def handle(self, req):
        path = req["path"]
        if not path.startswith("/v1.0/me/"):
            return None
        if 'IdType="ImmutableId"' not in req["headers"].get("prefer", ""):
            return error_reply(400, "badPrefer")
        if req["method"] != "GET":
            return error_reply(501, "notSupported")
        if path == "/v1.0/me/calendars":
            return self.list_calendars(req)
        return None


STORE = CalendarStore()


def init(data):
    STORE.load(data)


def change(payload):
    STORE.change(payload)


def handle(req):
    return STORE.handle(req)
