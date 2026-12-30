#!/usr/bin/python3
# Gmail service module for tests/online-fake/server.py: the labels and the
# messages of one mailbox, the errors in Google's form, and the weight every
# request counts against the service's per-minute limit.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import json
import threading
import urllib.parse

SYSTEM = ("INBOX", "SENT", "DRAFT", "TRASH", "SPAM", "UNREAD", "STARRED", "IMPORTANT", "CHAT", "CATEGORY_SOCIAL")
USER = "/gmail/v1/users/me"
JSON_HEADERS = {"Content-Type": "application/json"}

# What the service counts for each request.
COST_SMALL = 1
COST_HISTORY = 2
COST_LIST = 5
COST_GET = 20
COST_BODY = 60
COST_SEND = 100


def reply(status, payload):
    return (status, JSON_HEADERS, json.dumps(payload, separators=(",", ":")).encode("utf-8"))


def error(status, reason):
    return reply(status, {"error": {"code": status, "message": reason,
                                    "errors": [{"reason": reason, "domain": "global"}], "status": reason}})


class GmailStore:
    def __init__(self):
        self.lock = threading.Lock()
        self.system = list(SYSTEM)
        self.labels = {}
        self.order = []
        self.messages = {}
        self.units = 0
        self.gets = 0
        self.empty_list = False

    def load(self, data):
        with self.lock:
            self.system = list(data.get("system", SYSTEM))
            if data.get("no_inbox"):
                self.system.remove("INBOX")
            self.empty_list = bool(data.get("empty_list"))
            self.labels = {}
            self.order = []
            self.messages = {}
            self.units = 0
            self.gets = 0
            for raw in data.get("labels", []):
                self._put_label(raw)
            for raw in data.get("messages", []):
                self._put_message(raw)

    def _put_label(self, raw):
        label_id = str(raw["id"])
        record = self.labels.get(label_id)
        if record is None:
            record = {"id": label_id, "name": label_id, "type": "user", "visibility": None}
            self.labels[label_id] = record
            self.order.append(label_id)
        for key, field in (("name", "name"), ("type", "type"), ("labelListVisibility", "visibility")):
            if key in raw:
                record[field] = raw[key]

    def _remove_label(self, label_id):
        if label_id in self.labels:
            del self.labels[label_id]
            self.order.remove(label_id)
        for message in self.messages.values():
            if label_id in message["labels"]:
                message["labels"].remove(label_id)

    def _put_message(self, raw):
        message = {"id": str(raw["id"]), "thread": str(raw["id"]), "labels": [], "headers": [], "snippet": "",
                   "date": 0, "size": 100, "raw_b64": None}
        message.update({key: raw[key] for key in message if key in raw})
        message["labels"] = list(message["labels"])
        self.messages[message["id"]] = message

    def change(self, payload):
        op = payload.get("op")
        if op == "load":
            self.load(payload.get("data", {}))
            return
        with self.lock:
            if op == "label_put":
                self._put_label(payload)
            elif op == "label_remove":
                self._remove_label(str(payload["id"]))
            elif op == "msg_put":
                self._put_message(payload)

    def get_stats(self):
        with self.lock:
            return {"units": self.units, "gets": self.gets}

    def get_data(self):
        with self.lock:
            return {"units": self.units, "gets": self.gets}

    def _system_object(self, name):
        return {"id": name, "name": name, "type": "system"}

    def _user_object(self, label):
        whole = {"id": label["id"], "name": label["name"], "type": label["type"]}
        if label["visibility"] is not None:
            whole["labelListVisibility"] = label["visibility"]
        return whole

    def _list_labels(self):
        with self.lock:
            self.units += COST_SMALL
            if self.empty_list:
                return reply(200, {})
            listed = [self._system_object(name) for name in self.system]
            listed += [self._user_object(self.labels[i]) for i in self.order]
            return reply(200, {"labels": listed})

    def _get_label(self, label_id):
        with self.lock:
            self.units += COST_SMALL
            if label_id in self.system:
                whole = self._system_object(label_id)
            elif label_id in self.labels:
                whole = self._user_object(self.labels[label_id])
            else:
                return error(404, "notFound")
            unread = [m for m in self.messages.values() if label_id in m["labels"] and "UNREAD" in m["labels"]]
            whole["messagesUnread"] = len(unread)
            return reply(200, whole)

    def handle(self, req):
        method = req["method"]
        path = req["path"]

        if not path.startswith(USER + "/"):
            return None
        rest = path[len(USER):]

        if method == "GET" and rest == "/labels":
            return self._list_labels()
        if method == "GET" and rest.startswith("/labels/"):
            return self._get_label(urllib.parse.unquote(rest[len("/labels/"):]))
        return None


STORE = GmailStore()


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
