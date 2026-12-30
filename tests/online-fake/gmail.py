#!/usr/bin/python3
# Gmail service module for tests/online-fake/server.py: the labels, the
# messages and the history of one mailbox, its drafts and what is sent from
# them, the errors in Google's form, and the weight every request counts
# against the service's per-minute limit.  "send_mode" in the data says how a
# sent message shows: "rewrite" gives it another Message-ID and keeps the old
# one in X-Google-Original-Message-ID, "hidden" keeps it out of sight until
# the change {"op":"settle_sent"}, "web" has the user send each draft
# elsewhere as soon as it is made.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import base64
import json
import threading
import time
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

# The history number the mailbox starts at.
HISTORY_START = 1000

# The places a search can leave out, by the name it gives them.
SEARCH_PLACES = {"inbox": "INBOX", "sent": "SENT", "drafts": "DRAFT", "trash": "TRASH", "spam": "SPAM", "chats": "CHAT"}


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
        self.seq = HISTORY_START
        self.oldest = 0
        self.records = []
        self.charges = []
        self.last_q = ""
        self.writes = []
        self._clear_sending(None)

    def _clear_sending(self, mode):
        # The drafts by their id, and what reached the receivers.
        self.send_mode = mode
        self.drafts = {}
        self.drafts_made = 0
        self.made = 0
        self.sent = {}
        self.sent_raw = {}
        self.sent_threads = {}
        self.hidden = []

    def _charge(self, cost):
        self.units += cost
        self.charges.append((time.monotonic(), cost))

    def _window(self):
        # The most units charged within any 60 seconds.
        most = 0
        total = 0
        start = 0
        for index, (when, cost) in enumerate(self.charges):
            total += cost
            while when - self.charges[start][0] > 60.0:
                total -= self.charges[start][1]
                start += 1
            most = max(most, total)
        return most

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
            self.seq = HISTORY_START
            self.oldest = 0
            self.records = []
            self.charges = []
            self.last_q = ""
            self.writes = []
            self._clear_sending(data.get("send_mode"))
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
                   "date": 0, "size": 100, "raw_b64": None, "history": self.seq, "no_id": False, "bad_date": False,
                   "raw_size": None, "raw_style": "plain"}
        message.update({key: raw[key] for key in message if key in raw})
        message["labels"] = list(message["labels"])
        self.messages[message["id"]] = message

    def _record(self, message, fields):
        self.seq += 1
        if message["id"] in self.messages:
            message["history"] = self.seq
        short = {"id": message["id"], "threadId": message["thread"]}
        record = {"id": str(self.seq), "messages": [short]}
        for name, labels in fields:
            entry = {"message": dict(short)}
            if labels is not None:
                entry["labelIds"] = labels
            record[name] = [entry]
        self.records.append(record)

    def _msg_put(self, raw):
        new = str(raw["id"]) not in self.messages
        self._put_message(raw)
        message = self.messages[str(raw["id"])]
        self._record(message, [("messagesAdded" if new else "labelsAdded", None)])

    def _msg_labels(self, payload):
        message = self.messages[str(payload["id"])]
        fields = []
        added = [name for name in payload.get("add", []) if name not in message["labels"]]
        removed = [name for name in payload.get("remove", []) if name in message["labels"]]
        message["labels"] = [name for name in message["labels"] if name not in removed] + added
        if added:
            fields.append(("labelsAdded", added))
        if removed:
            fields.append(("labelsRemoved", removed))
        self._record(message, fields)

    def _msg_remove(self, message_id):
        message = self.messages.pop(message_id)
        self._record(message, [("messagesDeleted", None)])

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
                self._msg_put(payload)
            elif op == "msg_labels":
                self._msg_labels(payload)
            elif op == "msg_remove":
                self._msg_remove(str(payload["id"]))
            elif op == "expire_marks":
                self.oldest = self.seq
            elif op == "settle_sent":
                self.hidden = []
            elif op == "drafts_drop":
                for draft_id in list(self.drafts):
                    self._msg_remove(self.drafts.pop(draft_id))

    def get_stats(self):
        with self.lock:
            return {"units": self.units, "gets": self.gets}

    def get_data(self):
        with self.lock:
            labels = {i: list(m["labels"]) for i, m in self.messages.items()}
            return {"units": self.units, "gets": self.gets, "units_window": self._window(), "last_q": self.last_q,
                    "writes": list(self.writes), "labels": labels, "drafts_left": len(self.drafts),
                    "drafts_made": self.drafts_made, "sent": dict(self.sent), "sent_raw": dict(self.sent_raw),
                    "sent_threads": dict(self.sent_threads)}

    def _system_object(self, name):
        return {"id": name, "name": name, "type": "system"}

    def _user_object(self, label):
        whole = {"id": label["id"], "name": label["name"], "type": label["type"]}
        if label["visibility"] is not None:
            whole["labelListVisibility"] = label["visibility"]
        return whole

    def _list_labels(self):
        with self.lock:
            self._charge(COST_SMALL)
            if self.empty_list:
                return reply(200, {})
            listed = [self._system_object(name) for name in self.system]
            listed += [self._user_object(self.labels[i]) for i in self.order]
            return reply(200, {"labels": listed})

    def _get_label(self, label_id):
        with self.lock:
            self._charge(COST_SMALL)
            if label_id in self.system:
                whole = self._system_object(label_id)
            elif label_id in self.labels:
                whole = self._user_object(self.labels[label_id])
            else:
                return error(404, "notFound")
            unread = [m for m in self.messages.values() if label_id in m["labels"] and "UNREAD" in m["labels"]]
            whole["messagesUnread"] = len(unread)
            return reply(200, whole)

    def _profile(self):
        with self.lock:
            self._charge(COST_SMALL)
            return reply(200, {"emailAddress": "user@example.com", "historyId": str(self.seq)})

    def _search_parts(self, text):
        after = None
        without = []
        words = []
        message_id = None
        for word in text.split():
            if word.startswith("rfc822msgid:"):
                message_id = word[len("rfc822msgid:"):]
            elif word.startswith("after:") and word[len("after:"):].isdigit():
                after = int(word[len("after:"):])
            elif word.startswith("-in:") and word[len("-in:"):] in SEARCH_PLACES:
                without.append(SEARCH_PLACES[word[len("-in:"):]])
            elif word.startswith("-"):
                return None
            else:
                words.append(word.lower())
        return (after, without, words, message_id)

    def _matches(self, message, words):
        heads = {h["name"].lower(): h["value"].lower() for h in message["headers"]}
        for word in words:
            if word.startswith("from:"):
                if word[len("from:"):] not in heads.get("from", ""):
                    return False
            elif word not in heads.get("subject", "") and word not in heads.get("from", ""):
                return False
        return True

    def _list_messages(self, query):
        with self.lock:
            self._charge(COST_LIST)
            wanted = query.get("labelIds", [])
            for name in wanted:
                if name not in self.system and name not in self.labels:
                    return error(400, "invalidArgument")
            self.last_q = query.get("q", [""])[0]
            parts = self._search_parts(self.last_q)
            if parts is None:
                return error(400, "invalidArgument")
            after, without, words, message_id = parts
            if query.get("includeSpamTrash", ["false"])[0] != "true":
                without = without + ["TRASH", "SPAM"]
            found = []
            for message in self.messages.values():
                labels = message["labels"]
                if message["id"] in self.hidden:
                    continue
                if message_id is not None and self._message_id(message).strip("<>") != message_id:
                    continue
                if any(name not in labels for name in wanted) or any(name in labels for name in without):
                    continue
                if after is not None and message["date"] <= after:
                    continue
                if words and not self._matches(message, words):
                    continue
                found.append(message)
            found.sort(key=lambda m: (m["date"], m["id"]), reverse=True)

            # The token is the place of the last message given, so that a
            # change between two pages neither repeats nor passes over one.
            token = query.get("pageToken", [None])[0]
            if token is not None:
                _, date, last = token.split(";", 2)
                found = [m for m in found if (m["date"], m["id"]) < (int(date), last)]
            size = int(query.get("maxResults", ["100"])[0])
            page = found[:size]
            result = {"resultSizeEstimate": len(found)}
            if page:
                result["messages"] = [{"id": m["id"], "threadId": m["thread"]} for m in page]
            if len(found) > size:
                result["nextPageToken"] = "k;%d;%s" % (page[-1]["date"], page[-1]["id"])
            return reply(200, result)

    def _header(self, message, name):
        for header in message["headers"]:
            if header["name"].lower() == name.lower():
                return header["value"]
        return ""

    def _message_id(self, message):
        return self._header(message, "Message-ID").strip()

    def _record_write(self, req, body):
        self.writes.append({"method": req["method"], "path": req["path"], "type": req["headers"].get("content-type", ""),
                            "body": body})

    def _new_id(self):
        self.made += 1
        return "m%04d" % self.made

    def _upload_parts(self, req):
        # The JSON and the message of a multipart/related upload.
        kind = req["headers"].get("content-type", "")
        if not kind.startswith("multipart/related; boundary=") or req["query"].get("uploadType") != ["multipart"]:
            return None
        edge = b"--" + kind.split("boundary=", 1)[1].encode("ascii")
        body = req["body"] or b""
        head = edge + b"\r\n"
        tail = b"\r\n" + edge + b"--\r\n"
        if not body.startswith(head) or not body.endswith(tail):
            return None
        parts = body[len(head):-len(tail)].split(b"\r\n" + edge + b"\r\n", 1)
        if len(parts) != 2:
            return None
        first = parts[0].split(b"\r\n\r\n", 1)
        second = parts[1].split(b"\r\n\r\n", 1)
        if len(first) != 2 or len(second) != 2:
            return None
        if not first[0].lower().startswith(b"content-type: application/json") or second[0].lower() != b"content-type: message/rfc822":
            return None
        try:
            said = json.loads(first[1].decode("utf-8"))
        except ValueError:
            return None
        return (said, second[1])

    def _payload_headers(self, payload):
        headers = []
        for line in payload.split(b"\r\n\r\n", 1)[0].decode("utf-8", "replace").split("\r\n"):
            if line[:1] in (" ", "\t") and headers:
                headers[-1]["value"] += line
            elif ":" in line:
                name, value = line.split(":", 1)
                headers.append({"name": name, "value": value.strip()})
        return headers

    def _draft_reply(self, draft_id):
        message = self.messages[self.drafts[draft_id]]
        return {"id": draft_id, "message": {"id": message["id"], "threadId": message["thread"],
                                           "labelIds": message["labels"]}}

    def _draft_create(self, req):
        with self.lock:
            self._charge(COST_GET)
            self._record_write(req, "")
            parts = self._upload_parts(req)
            if parts is None:
                return error(400, "invalidArgument")
            said, payload = parts
            message_id = self._new_id()
            thread = str(said.get("message", {}).get("threadId", message_id))
            self._put_message({"id": message_id, "thread": thread, "labels": ["DRAFT"],
                               "headers": self._payload_headers(payload),
                               "raw_b64": base64.urlsafe_b64encode(payload).decode("ascii")})
            self._record(self.messages[message_id], [("messagesAdded", None)])
            self.drafts_made += 1
            draft_id = "r-%04d" % self.drafts_made
            self.drafts[draft_id] = message_id
            answer = reply(200, self._draft_reply(draft_id))
            if self.send_mode == "web":
                self._send_one(draft_id)
            return answer

    def _draft_list(self, query):
        with self.lock:
            self._charge(COST_LIST)
            parts = self._search_parts(query.get("q", [""])[0])
            if parts is None:
                return error(400, "invalidArgument")
            wanted = parts[3]
            found = [self._draft_reply(i) for i, m in self.drafts.items()
                     if wanted is None or self._message_id(self.messages[m]).strip("<>") == wanted]
            result = {"resultSizeEstimate": len(found)}
            if found:
                result["drafts"] = found[:int(query.get("maxResults", ["100"])[0])]
            return reply(200, result)

    def _draft_get(self, draft_id):
        with self.lock:
            self._charge(COST_GET)
            if draft_id not in self.drafts:
                return error(404, "notFound")
            return reply(200, self._draft_reply(draft_id))

    def _draft_delete(self, draft_id, req):
        with self.lock:
            self._charge(COST_GET)
            self._record_write(req, "")
            if draft_id not in self.drafts:
                return error(404, "notFound")
            self._msg_remove(self.drafts.pop(draft_id))
            return (204, {}, b"")

    def _draft_send(self, req):
        with self.lock:
            self._charge(COST_SEND)
            self._record_write(req, (req["body"] or b"").decode("utf-8"))
            try:
                draft_id = str(json.loads((req["body"] or b"").decode("utf-8"))["id"])
            except (ValueError, KeyError, TypeError):
                return error(400, "invalidArgument")
            if draft_id not in self.drafts:
                return error(404, "notFound")
            message_id, thread = self._send_one(draft_id)
            return reply(200, {"id": message_id, "threadId": thread, "labelIds": ["SENT"]})

    def _send_one(self, draft_id):
        # The draft goes, and a new message stands in the sent.
        draft = self.messages[self.drafts.pop(draft_id)]
        self._msg_remove(draft["id"])
        headers = [dict(h) for h in draft["headers"]]
        original = self._message_id(draft)
        if self.send_mode == "rewrite":
            for header in headers:
                if header["name"].lower() == "message-id":
                    header["value"] = "<rewritten-%d@mail.example>" % self.made
            headers.append({"name": "X-Google-Original-Message-ID", "value": original})
        message_id = self._new_id()
        self._put_message({"id": message_id, "thread": draft["thread"], "labels": ["SENT"], "headers": headers,
                           "raw_b64": draft["raw_b64"]})
        self._record(self.messages[message_id], [("messagesAdded", None)])
        if self.send_mode == "hidden":
            self.hidden.append(message_id)
        self.sent[original] = self.sent.get(original, 0) + 1
        self.sent_raw[original] = base64.b64encode(base64.urlsafe_b64decode(draft["raw_b64"])).decode("ascii")
        self.sent_threads[original] = draft["thread"]
        return message_id, draft["thread"]

    def _get_thread(self, thread_id, query):
        with self.lock:
            self._charge(COST_GET)
            asked = [name.lower() for name in query.get("metadataHeaders", [])]
            found = [m for m in self.messages.values() if m["thread"] == thread_id and m["id"] not in self.hidden]
            if not found:
                return error(404, "notFound")
            listed = [{"id": m["id"], "threadId": thread_id, "labelIds": m["labels"],
                       "payload": {"headers": [h for h in m["headers"] if h["name"].lower() in asked]}} for m in found]
            return reply(200, {"id": thread_id, "messages": listed})

    def _raw_bytes(self, message):
        if message["raw_size"] is not None:
            return bytes((i * 31 + 7) % 256 for i in range(message["raw_size"]))
        lines = ["%s: %s\r\n" % (h["name"], h["value"]) for h in message["headers"]]
        return ("".join(lines) + "\r\n" + message["snippet"] + "\r\n").encode("utf-8")

    def _raw_reply(self, message):
        style = message["raw_style"]
        text = message["raw_b64"]
        if text is None:
            text = base64.urlsafe_b64encode(self._raw_bytes(message)).decode("ascii")
            if style == "plain" or style in ("last", "nested"):
                text = text.rstrip("=")
            elif style == "escaped":
                text = text.replace("=", "\\u003d")
        head = '"id":%s,"threadId":%s,"labelIds":%s' % (json.dumps(message["id"]), json.dumps(message["thread"]),
                                                      json.dumps(message["labels"]))
        if style == "missing":
            body = "{%s}" % head
        elif style == "last":
            body = '{%s,"sizeEstimate":1,"raw":"%s"}' % (head, text)
        elif style == "nested":
            body = '{"x":{"raw":"AAAA"},"y":"\\"raw\\":\\"AAAA\\"",%s,"raw":"%s","z":["raw"]}' % (head, text)
        elif style == "cut":
            body = '{%s,"raw":"%s"' % (head, text[:len(text) // 2])
        else:
            body = '{"raw":"%s",%s}' % (text, head)
        return (200, JSON_HEADERS, body.encode("utf-8"))

    def _get_message(self, message_id, query):
        with self.lock:
            raw = query.get("format", ["full"])[0] == "raw"
            self._charge(COST_BODY if raw else COST_GET)
            if not raw:
                self.gets += 1
            message = self.messages.get(message_id)
            if message is None:
                return error(404, "notFound")
            if raw:
                return self._raw_reply(message)
            wanted = query.get("format", ["full"])[0]
            if wanted == "minimal":
                return reply(200, {"id": message["id"], "threadId": message["thread"], "labelIds": message["labels"],
                                   "snippet": message["snippet"], "historyId": str(message["history"]),
                                   "sizeEstimate": message["size"]})
            if wanted != "metadata":
                return error(400, "invalidArgument")
            asked = [name.lower() for name in query.get("metadataHeaders", [])]
            headers = [h for h in message["headers"] if h["name"].lower() in asked]
            whole = {"threadId": message["thread"], "labelIds": message["labels"], "snippet": message["snippet"],
                     "historyId": str(message["history"]), "sizeEstimate": message["size"],
                     "payload": {"headers": headers}}
            if not message["no_id"]:
                whole["id"] = message["id"]
            if message["bad_date"]:
                whole["internalDate"] = [str(message["date"] * 1000)]
            elif message["date"]:
                whole["internalDate"] = str(message["date"] * 1000)
            return reply(200, whole)

    def _history(self, query):
        with self.lock:
            self._charge(COST_HISTORY)
            start = int(query.get("startHistoryId", ["0"])[0])
            if start < self.oldest:
                return error(404, "notFound")
            records = [r for r in self.records if int(r["id"]) > start]
            token = query.get("pageToken", [None])[0]
            if token is not None:
                records = [r for r in records if int(r["id"]) > int(token.split(";", 1)[1])]
            size = int(query.get("maxResults", ["100"])[0])
            result = {"historyId": str(self.seq)}
            if records:
                result["history"] = records[:size]
            if len(records) > size:
                result["nextPageToken"] = "h;" + records[size - 1]["id"]
            return reply(200, result)

    def _modify(self, message_id, req):
        with self.lock:
            self._charge(COST_LIST)
            self._record_write(req, (req["body"] or b"").decode("utf-8"))
            message = self.messages.get(message_id)
            if message is None:
                return error(404, "notFound")
            try:
                said = json.loads((req["body"] or b"").decode("utf-8"))
                add = [str(name) for name in said.get("addLabelIds", [])]
                remove = [str(name) for name in said.get("removeLabelIds", [])]
            except (ValueError, AttributeError, TypeError):
                return error(400, "invalidArgument")
            # The sent and the drafts are the service's own to give and take.
            for name in add + remove:
                if name in ("SENT", "DRAFT") or (name not in self.system and name not in self.labels):
                    return error(400, "invalidArgument")
            self._msg_labels({"id": message_id, "add": add, "remove": remove})
            return reply(200, {"id": message["id"], "threadId": message["thread"], "labelIds": message["labels"]})

    def handle(self, req):
        method = req["method"]
        path = req["path"]

        query = req["query"]
        if method == "POST" and path == "/upload" + USER + "/drafts":
            return self._draft_create(req)
        if not path.startswith(USER + "/"):
            return None
        rest = path[len(USER):]

        if method == "GET" and rest == "/drafts":
            return self._draft_list(query)
        if method == "POST" and rest == "/drafts/send":
            return self._draft_send(req)
        if method == "GET" and rest.startswith("/drafts/"):
            return self._draft_get(urllib.parse.unquote(rest[len("/drafts/"):]))
        if method == "DELETE" and rest.startswith("/drafts/"):
            return self._draft_delete(urllib.parse.unquote(rest[len("/drafts/"):]), req)
        if method == "GET" and rest.startswith("/threads/"):
            return self._get_thread(urllib.parse.unquote(rest[len("/threads/"):]), query)

        if method == "GET" and rest == "/profile":
            return self._profile()
        if method == "GET" and rest == "/messages":
            return self._list_messages(query)
        if method == "GET" and rest.startswith("/messages/"):
            return self._get_message(urllib.parse.unquote(rest[len("/messages/"):]), query)
        if method == "POST" and rest.startswith("/messages/") and rest.endswith("/modify"):
            return self._modify(urllib.parse.unquote(rest[len("/messages/"):-len("/modify")]), req)
        if method == "GET" and rest == "/history":
            return self._history(query)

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
