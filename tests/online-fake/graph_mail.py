#!/usr/bin/python3
# Microsoft Graph mail service module for tests/online-fake/server.py: the
# folders and messages of one mailbox, with paging, incremental changes
# (delta), bodies, search and the request headers a real client must send.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import base64
import datetime
import email
import email.policy
import hashlib
import json
import re
import threading
import urllib.parse

ROOT_FOLDER = "F-ROOT"
FILTER = re.compile(r"^receivedDateTime (ge|gt) (\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ)$")
OBJECT_FIELDS = {
    "subject": "subject", "read": "isRead", "draft": "isDraft", "file": "hasAttachments",
    "preview": "bodyPreview", "mid": "internetMessageId", "from": "from", "to": "toRecipients",
    "cc": "ccRecipients", "date": "receivedDateTime",
}
JSON_HEADERS = {"Content-Type": "application/json"}
BY_MID = "internetMessageId eq '"


def reply(status, payload):
    return (status, JSON_HEADERS, json.dumps(payload, separators=(",", ":")).encode("utf-8"))


def error(status, code):
    return reply(status, {"error": {"code": code, "message": code}})


class GraphMailStore:
    def __init__(self):
        self.lock = threading.Lock()
        self.folders = {}
        self.order = []
        self.page_size = 100
        self.bad_next = None
        self.bad_attach_next = None
        self._forget_mail()

    def _forget_mail(self):
        self.messages = {}
        self.log = []
        self.sequence = 0
        self.generation = 1
        self.mail_page = 100
        self.partial = False
        self.bad_delta = None
        self.no_link = False
        self.extra_elements = []
        self.bodies = 0
        self.searches = 0
        self.count_unread = False
        self.no_permanent = False
        self.fat_body = 0
        self.new_ids = False
        self.deleted = []
        self.writes = []
        self.send_mode = None
        self.sent = {}
        self.sent_raw = {}
        self.sent_ids = set()
        self.slow = []
        self.drafts_made = 0
        self.dropped_sent = 0
        self.uploads = {}
        self.upload_auth = 0
        self.sent_files = {}
        self.bad_upload_host = False
        self.rename_once = False

    def load(self, data):
        with self.lock:
            self.folders = {}
            self.order = []
            self.page_size = int(data.get("page_size", 100))
            self.bad_next = data.get("bad_next")
            self.bad_attach_next = data.get("bad_attach_next")
            for raw in data.get("folders", []):
                self._put_folder(raw)
            self._forget_mail()
            self._set(data)
            for raw in data.get("messages", []):
                self._put_message(raw)

    def _set(self, data):
        for key in ("mail_page", "partial", "bad_delta", "no_link", "extra_elements",
                    "no_permanent", "fat_body", "new_ids", "count_unread", "send_mode",
                    "bad_upload_host", "rename_once"):
            if key in data:
                setattr(self, key, data[key])

    def _record(self, folder, kind, message, fields=()):
        self.sequence += 1
        self.log.append({"seq": self.sequence, "folder": folder, "kind": kind, "id": message["id"],
                         "date": message["date"], "fields": tuple(fields)})

    def _put_message(self, raw):
        message = {"id": str(raw["id"]), "folder": "", "subject": "", "from": None, "to": [], "cc": [],
                   "date": 0, "read": False, "draft": False, "file": False, "mid": "", "preview": "",
                   "raw_b64": None, "raw_size": None, "claim_size": None, "attachments": None}
        message.update({key: raw[key] for key in message if key in raw})
        self.messages[message["id"]] = message
        self._record(message["folder"], "full", message)

    def _patch_message(self, payload):
        message = self.messages.get(str(payload["id"]))
        if message is None:
            return
        changed = [key for key in payload if key in OBJECT_FIELDS]
        for key in changed:
            message[key] = payload[key]
        self._record(message["folder"], "patch", message, changed)

    def _move_message(self, message_id, folder):
        message = self.messages.get(message_id)
        if message is None:
            return
        self._record(message["folder"], "removed", message, ("changed",))
        message["folder"] = folder
        self._record(folder, "full", message)

    def _remove_message(self, message_id):
        message = self.messages.pop(message_id, None)
        if message is not None:
            self._record(message["folder"], "removed", message, ("deleted",))

    def _put_folder(self, raw):
        folder_id = str(raw["id"])
        record = self.folders.get(folder_id)
        if record is None:
            record = {"id": folder_id, "name": "", "well_known": None, "parent": None, "unread": 0}
            self.folders[folder_id] = record
            self.order.append(folder_id)
        for key in ("name", "well_known", "parent", "unread"):
            if key in raw:
                record[key] = raw[key]

    def _children(self, folder_id):
        return [f for f in self.order if self.folders[f]["parent"] == folder_id]

    def _remove_folder(self, folder_id):
        for child in self._children(folder_id):
            self._remove_folder(child)
        if folder_id in self.folders:
            del self.folders[folder_id]
            self.order.remove(folder_id)

    def change(self, payload):
        op = payload.get("op")
        if op == "load":
            self.load(payload.get("data", {}))
            return
        with self.lock:
            if op == "folder_put":
                self._put_folder(payload)
            elif op == "folder_remove":
                self._remove_folder(str(payload["id"]))
            elif op == "msg_put":
                self._put_message(payload)
            elif op == "msg_patch":
                self._patch_message(payload)
            elif op == "msg_move":
                self._move_message(str(payload["id"]), payload["folder"])
            elif op == "msg_remove":
                self._remove_message(str(payload["id"]))
            elif op == "expire_marks":
                self.generation += 1
            elif op == "set":
                self._set(payload)
            elif op == "settle_sent":
                for message_id in self.slow:
                    self._become_sent(self.messages[message_id])
                self.slow = []

    def get_stats(self):
        with self.lock:
            return {"bodies": self.bodies, "searches": self.searches}

    def get_data(self):
        with self.lock:
            messages = [{"id": m["id"], "folder": m["folder"], "read": m["read"]} for m in self.messages.values()]
            # A draft that was taken for sending is no leftover, whatever it looks like.
            left = sum(1 for m in self.messages.values() if m["draft"] and m["id"] not in self.slow)
            return {"folders": [dict(self.folders[f]) for f in self.order], "messages": messages,
                    "deleted": list(self.deleted), "writes": list(self.writes),
                    "sent": dict(self.sent), "sent_raw": dict(self.sent_raw), "drafts_left": left,
                    "drafts_made": self.drafts_made, "dropped_sent": self.dropped_sent,
                    "upload_auth": self.upload_auth, "sent_files": dict(self.sent_files)}

    def handle(self, req):
        method = req["method"]
        path = req["path"]

        # The upload's own address takes no credential.
        if method == "PUT" and path.startswith("/upload/"):
            return self._upload(req, path[len("/upload/"):])

        if not path.startswith("/v1.0/me/"):
            return None

        # Every request must ask for the immutable ids.  A move is the exception:
        # as at the real service, one without them is made and the message
        # gets another id.
        immutable = 'IdType="ImmutableId"' in req["headers"].get("prefer", "")
        moving = method == "POST" and path.endswith("/move")
        if not immutable and not moving:
            return error(400, "ErrorIdFormat")

        match = re.match(r"^/v1\.0/me/messages/([^/]+)/attachments(/createUploadSession)?$", path)
        if match:
            return self._attachments(req, urllib.parse.unquote(match.group(1)), match.group(2), immutable)

        if method != "GET":
            return self._write(req, immutable)

        if path == "/v1.0/me/mailFolders":
            return self._list_folders(req, None)

        match = re.match(r"^/v1\.0/me/mailFolders/([^/]+)/messages/delta$", path)
        if match:
            return self._delta(req, urllib.parse.unquote(match.group(1)))

        match = re.match(r"^/v1\.0/me/mailFolders/([^/]+)/messages$", path)
        if match and req["query"].get("$filter", [""])[0].startswith(BY_MID):
            return self._by_mid(req, urllib.parse.unquote(match.group(1)))
        if match:
            return self._newest(req, urllib.parse.unquote(match.group(1)))

        if path == "/v1.0/me/messages":
            return self._search(req)

        match = re.match(r"^/v1\.0/me/messages/([^/]+)/\$value$", path)
        if match:
            return self._body(urllib.parse.unquote(match.group(1)))

        match = re.match(r"^/v1\.0/me/messages/([^/]+)$", path)
        if match:
            return self._get_message(req, urllib.parse.unquote(match.group(1)))

        match = re.match(r"^/v1\.0/me/mailFolders/([^/]+)/childFolders$", path)
        if match:
            return self._list_folders(req, urllib.parse.unquote(match.group(1)))

        match = re.match(r"^/v1\.0/me/mailFolders/([^/]+)$", path)
        if match:
            return self._get_folder(req, urllib.parse.unquote(match.group(1)))

        return None

    def _write(self, req, immutable):
        method = req["method"]
        path = req["path"]
        kind = req["headers"].get("content-type", "")
        body = req["body"] or b""
        if method == "POST" and path == "/v1.0/me/messages":
            return self._create_draft(kind, body, immutable)
        match = re.match(r"^/v1\.0/me/messages/([^/]+)(/move|/permanentDelete|/send)?$", path)
        if not match:
            return None
        message_id = urllib.parse.unquote(match.group(1))
        action = match.group(2)
        with self.lock:
            self.writes.append({"method": method, "path": path, "type": kind,
                                "body": body.decode("utf-8", "replace"), "immutable": immutable})
            if method == "POST" and action == "/send":
                return self._send(message_id)
            if (method == "PATCH" and action is None) or (method == "POST" and action == "/move"):
                if kind != "application/json":
                    return error(415, "UnsupportedMediaType")
                try:
                    said = json.loads(body.decode("utf-8"))
                except ValueError:
                    return error(400, "ErrorInvalidRequest")
                message = self.messages.get(message_id)
                if message is None:
                    return error(404, "ErrorItemNotFound")
                if method == "PATCH":
                    if not isinstance(said.get("isRead"), bool):
                        return error(400, "ErrorInvalidRequest")
                    self._patch_message({"id": message_id, "read": said["isRead"]})
                    return reply(200, self._whole(message))
                folder = said.get("destinationId")
                if folder not in self.folders:
                    return error(404, "ErrorItemNotFound")
                if self.new_ids or not immutable:
                    message = self._renamed(message, message_id + "x", folder)
                else:
                    self._move_message(message_id, folder)
                return reply(201, self._whole(message))
            if (method == "POST" and action == "/permanentDelete") or (method == "DELETE" and action is None):
                if method == "POST" and self.no_permanent:
                    return error(400, "BadRequest")
                message = self.messages.get(message_id)
                if message_id in self.sent_ids:
                    self.dropped_sent += 1
                if message is None:
                    return error(404, "ErrorItemNotFound")
                self.deleted.append({"id": message_id, "folder": message["folder"]})
                self._remove_message(message_id)
                return (204, {}, b"")
            return None

    def _create_draft(self, kind, body, immutable):
        with self.lock:
            self.writes.append({"method": "POST", "path": "/v1.0/me/messages", "type": kind,
                                "body": "", "immutable": immutable})
            if not kind.startswith("text/plain"):
                return error(415, "UnsupportedMediaType")
            try:
                raw = base64.b64decode(body, validate=True)
            except ValueError:
                return error(400, "ErrorMimeContentInvalidBase64String")
            head = email.message_from_bytes(raw, policy=email.policy.default)
            self.drafts_made += 1
            message_id = f"D{self.drafts_made}"
            # Pictures inside the words are listed as inline attachments.
            inline = [{"name": "picture", "bytes": part.get_payload(decode=True) or b"", "inline": True}
                      for part in head.walk() if part.get("Content-ID") and part.get_content_maintype() == "image"]
            self._put_message({"id": message_id, "folder": self._find_folder("drafts")["id"], "draft": True,
                               "attachments": inline,
                               "mid": str(head.get("Message-ID", "")), "subject": str(head.get("Subject", "")),
                               "raw_b64": base64.b64encode(raw).decode("ascii")})
            return reply(201, self._whole(self.messages[message_id]))

    def _add_file(self, message, name, content):
        if self.rename_once:
            self.rename_once = False
            name += ".other"
        if message["attachments"] is None:
            message["attachments"] = []
        message["attachments"].append({"name": name, "bytes": content, "inline": False})

    def _attachments(self, req, message_id, session, immutable):
        method = req["method"]
        with self.lock:
            message = self.messages.get(message_id)
            if method == "GET" and session is None:
                if message is None:
                    return error(404, "ErrorItemNotFound")
                listed = message["attachments"] or []
                try:
                    start = int(req["query"].get("$skip", ["0"])[0])
                    top = int(req["query"].get("$top", ["10"])[0])
                except ValueError:
                    return error(400, "ErrorInvalidUrlQuery")
                # The service counts more than the bytes.
                value = [{"id": f"A{start + i}", "name": a["name"], "size": len(a["bytes"]) + 200,
                          "isInline": a["inline"]} for i, a in enumerate(listed[start : start + top])]
                payload = {"value": value}
                if start + top < len(listed):
                    payload["@odata.nextLink"] = self._link(req, f"$top={top}&$skip={start + top}")
                if self.bad_attach_next is not None:
                    payload["@odata.nextLink"] = self.bad_attach_next
                return reply(200, payload)
            if method != "POST":
                return None
            self.writes.append({"method": method, "path": req["path"], "type": req["headers"].get("content-type", ""),
                                "body": "", "immutable": immutable})
            if message is None:
                return error(404, "ErrorItemNotFound")
            try:
                said = json.loads((req["body"] or b"").decode("utf-8"))
                if session is None:
                    if said["@odata.type"] != "#microsoft.graph.fileAttachment" or not said["contentType"]:
                        return error(400, "ErrorInvalidRequest")
                    content = base64.b64decode(said["contentBytes"], validate=True)
                    if len(content) >= 3000000:
                        return error(413, "ErrorMessageSizeExceeded")
                    self._add_file(message, said["name"], content)
                    return reply(201, {"id": "A", "name": said["name"], "contentBytes": said["contentBytes"]})
                item = said["AttachmentItem"]
                if item["attachmentType"] != "file" or not item["contentType"]:
                    return error(400, "ErrorInvalidRequest")
                token = f"t{len(self.uploads) + 1}"
                self.uploads[token] = {"message": message_id, "name": item["name"], "size": int(item["size"]),
                                       "bytes": bytearray()}
            except (ValueError, KeyError, TypeError):
                return error(400, "ErrorInvalidRequest")
            host = "bad.example.invalid" if self.bad_upload_host else f"127.0.0.1:{req['port']}"
            return reply(201, {"uploadUrl": f"https://{host}/upload/{token}"})

    def _upload(self, req, token):
        with self.lock:
            if "authorization" in req["headers"]:
                self.upload_auth += 1
                return error(400, "ErrorInvalidRequest")
            upload = self.uploads.get(token)
            found = re.match(r"^bytes (\d+)-(\d+)/(\d+)$", req["headers"].get("content-range", ""))
            if upload is None or found is None or upload["message"] not in self.messages:
                return error(404, "ErrorItemNotFound")
            first, last, total = (int(number) for number in found.groups())
            if first != len(upload["bytes"]) or total != upload["size"] or last - first + 1 != len(req["body"]):
                return error(416, "ErrorInvalidRange")
            upload["bytes"] += req["body"]
            if len(upload["bytes"]) < upload["size"]:
                return reply(200, {"nextExpectedRanges": [str(len(upload["bytes"]))]})
            self._add_file(self.messages[upload["message"]], upload["name"], bytes(upload["bytes"]))
            del self.uploads[token]
            return (201, {}, b"")

    def _send(self, message_id):
        # A send of what is no draft any more is taken too: it would reach the
        # receivers a second time, and the count shows it.
        message = self.messages.get(message_id)
        if message is None:
            return error(404, "ErrorItemNotFound")
        mid = message["mid"]
        self.sent[mid] = self.sent.get(mid, 0) + 1
        self.sent_raw[mid] = message["raw_b64"]
        self.sent_files[mid] = [[a["name"], len(a["bytes"]), hashlib.sha256(a["bytes"]).hexdigest()]
                                for a in (message["attachments"] or []) if not a["inline"]]
        if not message["draft"]:
            return (202, {}, b"")
        if self.send_mode == "slow":
            if message_id not in self.slow:
                self.slow.append(message_id)
        elif self.send_mode == "lost":
            # The id is gone, and the sent copy carries another Message-ID.
            self.sent_ids.add(message_id)
            self._remove_message(message_id)
            copy = dict(message, id=message_id + "s", draft=False, mid="<rewritten@example.invalid>",
                        folder=self._find_folder("sentitems")["id"])
            self._put_message(copy)
        else:
            self._become_sent(message)
        return (202, {}, b"")

    def _become_sent(self, message):
        message["draft"] = False
        # A sent message is dated when it was sent, as the service dates it.
        message["date"] = int(datetime.datetime.now(tz=datetime.timezone.utc).timestamp())
        self.sent_ids.add(message["id"])
        self._move_message(message["id"], self._find_folder("sentitems")["id"])

    def _by_mid(self, req, name):
        text = req["query"]["$filter"][0]
        if not text.endswith("'"):
            return error(400, "ErrorInvalidUrlQuery")
        wanted = text[len(BY_MID):-1].replace("''", "'")
        with self.lock:
            folder = self._find_folder(name)
            if folder is None:
                return error(404, "ErrorItemNotFound")
            found = [m for m in self.messages.values() if m["folder"] == folder["id"] and m["mid"] == wanted]
            select = self._select(req)
            return reply(200, {"value": [self._message_object(m, select) for m in found[:2]]})

    def _renamed(self, message, new_id, folder):
        del self.messages[message["id"]]
        self._record(message["folder"], "removed", message, ("deleted",))
        message["id"] = new_id
        message["folder"] = folder
        self.messages[new_id] = message
        self._record(folder, "full", message)
        return message

    def _whole(self, message):
        whole = self._message_object(message, None)
        content = "x" * self.fat_body if self.fat_body else message["preview"]
        whole["body"] = {"contentType": "text", "content": content}
        return whole

    def _find_folder(self, name):
        for folder_id in self.order:
            if self.folders[folder_id]["well_known"] == name:
                return self.folders[folder_id]
        return self.folders.get(name)

    def _folder_object(self, folder, select):
        parent = folder["parent"] if folder["parent"] is not None else ROOT_FOLDER
        unread = folder["unread"]
        if self.count_unread:
            unread = sum(1 for m in self.messages.values() if m["folder"] == folder["id"] and not m["read"])
        whole = {
            "id": folder["id"],
            "displayName": folder["name"],
            "parentFolderId": parent,
            "childFolderCount": len(self._children(folder["id"])),
            "unreadItemCount": unread,
        }
        if select is None:
            return whole
        return {key: value for key, value in whole.items() if key in select}

    def _select(self, req):
        raw = req["query"].get("$select")
        if not raw:
            return None
        return set(raw[0].split(","))

    def _get_folder(self, req, name):
        with self.lock:
            folder = self._find_folder(name)
            if folder is None:
                return error(404, "ErrorItemNotFound")
            return reply(200, self._folder_object(folder, self._select(req)))

    def _next_link(self, req, start):
        if self.bad_next is not None:
            return self.bad_next
        kept = [part for part in req["raw_query"].split("&") if part and not part.startswith("$skiptoken=")]
        kept.append(f"$skiptoken={start}")
        return f"https://127.0.0.1:{req['port']}{req['path']}?{'&'.join(kept)}"

    def _list_folders(self, req, parent_id):
        with self.lock:
            if parent_id is not None:
                if parent_id not in self.folders:
                    return error(404, "ErrorItemNotFound")
                listed = self._children(parent_id)
            else:
                listed = self._children(None)
            try:
                start = int(req["query"].get("$skiptoken", ["0"])[0])
                top = int(req["query"].get("$top", [str(self.page_size)])[0])
            except ValueError:
                return error(400, "ErrorInvalidUrlQuery")
            size = max(1, min(top, self.page_size))
            select = self._select(req)
            page = [self._folder_object(self.folders[f], select) for f in listed[start : start + size]]
            payload = {"value": page}
            if start + size < len(listed):
                payload["@odata.nextLink"] = self._next_link(req, start + size)
            return reply(200, payload)

    def _person(self, pair):
        return {"emailAddress": {"name": pair[0], "address": pair[1]}}

    def _message_object(self, message, select, only=None):
        date = datetime.datetime.fromtimestamp(message["date"], tz=datetime.timezone.utc)
        whole = {
            "id": message["id"],
            "subject": message["subject"],
            "from": self._person(message["from"]) if message["from"] else None,
            "sender": self._person(message["from"]) if message["from"] else None,
            "toRecipients": [self._person(p) for p in message["to"]],
            "ccRecipients": [self._person(p) for p in message["cc"]],
            "receivedDateTime": date.strftime("%Y-%m-%dT%H:%M:%SZ"),
            "isRead": message["read"],
            "isDraft": message["draft"],
            "hasAttachments": message["file"],
            "internetMessageId": message["mid"],
            "bodyPreview": message["preview"],
            "parentFolderId": message["folder"],
        }
        if not message["folder"]:
            del whole["parentFolderId"]
        if only is not None:
            names = {OBJECT_FIELDS[key] for key in only} | {"id"}
            return {key: value for key, value in whole.items() if key in names}
        if select is None:
            return whole
        return {key: value for key, value in whole.items() if key in select}

    def _in_folder(self, folder_id, boundary):
        listed = [m for m in self.messages.values() if m["folder"] == folder_id and m["date"] >= boundary]
        return sorted(listed, key=lambda m: (-m["date"], m["id"]))

    def _link(self, req, token):
        return f"https://127.0.0.1:{req['port']}{req['path']}?{token}"

    def _page_reply(self, value, next_link, delta_link):
        payload = {"value": value + self.extra_elements}
        self.extra_elements = []
        if not self.no_link:
            if next_link is not None:
                payload["@odata.nextLink"] = next_link
            else:
                payload["@odata.deltaLink"] = delta_link if self.bad_delta is None else self.bad_delta
        return reply(200, payload)

    def _delta(self, req, folder_id):
        query = req["query"]
        with self.lock:
            if "$deltatoken" in query:
                return self._delta_changes(req, folder_id, query["$deltatoken"][0], 0, None)
            if "$skiptoken" in query:
                return self._delta_more(req, folder_id, query["$skiptoken"][0])

            # A first request asks for the fields, the date and the order in the one form Graph takes.
            found = FILTER.match(query.get("$filter", [""])[0])
            if found is None or query.get("$orderby", [""])[0] != "receivedDateTime desc" or "$select" not in query:
                return error(400, "ErrorInvalidUrlQuery")
            moment = datetime.datetime.strptime(found.group(2), "%Y-%m-%dT%H:%M:%SZ")
            boundary = int(moment.replace(tzinfo=datetime.timezone.utc).timestamp())
            if found.group(1) == "gt":
                boundary += 1
            return self._delta_first(req, folder_id, self.sequence, boundary, 0, self._select(req))

    def _delta_first(self, req, folder_id, start, boundary, position, select):
        listed = self._in_folder(folder_id, boundary)
        value = [self._message_object(m, select) for m in listed[position : position + self.mail_page]]
        end = position + self.mail_page
        next_link = None
        if end < len(listed):
            next_link = self._link(req, f"$skiptoken={self.generation}.{start}.{boundary}.{end}")
        delta_link = self._link(req, f"$deltatoken={self.generation}.{start}.{boundary}")
        return self._page_reply(value, next_link, delta_link)

    def _delta_more(self, req, folder_id, token):
        # Four numbers go on with the first listing; five with the changes.
        parts = [int(part) for part in token.split(".")]
        if parts[0] != self.generation:
            return error(410, "syncStateNotFound")
        if len(parts) == 4:
            return self._delta_first(req, folder_id, parts[1], parts[2], parts[3], None)
        since = f"{parts[0]}.{parts[1]}.{parts[2]}"
        return self._delta_changes(req, folder_id, since, parts[3], parts[4])

    def _delta_changes(self, req, folder_id, token, position, upto):
        generation, since, boundary = (int(part) for part in token.split("."))
        if generation != self.generation:
            return error(410, "syncStateNotFound")
        if upto is None:
            upto = self.sequence
        entries = [e for e in self.log
                   if since < e["seq"] <= upto and e["folder"] == folder_id and e["date"] >= boundary]
        value = []
        for entry in entries[position : position + self.mail_page]:
            if entry["kind"] == "removed":
                value.append({"id": entry["id"], "@removed": {"reason": entry["fields"][0]}})
                continue
            message = self.messages.get(entry["id"])
            if message is None or message["folder"] != folder_id:
                continue
            only = entry["fields"] if entry["kind"] == "patch" and self.partial else None
            value.append(self._message_object(message, None, only))
        end = position + self.mail_page
        next_link = None
        if end < len(entries):
            next_link = self._link(req, f"$skiptoken={generation}.{since}.{boundary}.{end}.{upto}")
        delta_link = self._link(req, f"$deltatoken={generation}.{upto}.{boundary}")
        return self._page_reply(value, next_link, delta_link)

    def _newest(self, req, folder_id):
        query = req["query"]
        with self.lock:
            if query.get("$orderby", [""])[0] != "receivedDateTime desc" or "$select" not in query:
                return error(400, "ErrorInvalidUrlQuery")
            try:
                top = int(query.get("$top", ["10"])[0])
            except ValueError:
                return error(400, "ErrorInvalidUrlQuery")
            select = self._select(req)
            value = [self._message_object(m, select) for m in self._in_folder(folder_id, 0)[:top]]
            return reply(200, {"value": value})

    def _get_message(self, req, message_id):
        with self.lock:
            if "$select" not in req["query"]:
                return error(400, "ErrorInvalidUrlQuery")
            message = self.messages.get(message_id)
            if message is None:
                return error(404, "ErrorItemNotFound")
            return reply(200, self._message_object(message, self._select(req)))

    def _raw(self, message):
        if message["raw_b64"] is not None:
            return base64.b64decode(message["raw_b64"])
        if message["raw_size"] is not None:
            return bytes((i * 7) & 0xff for i in range(message["raw_size"]))
        sender = message["from"][1] if message["from"] else ""
        return f"From: {sender}\r\nSubject: {message['subject']}\r\n\r\n{message['preview']}\r\n".encode("utf-8")

    def _body(self, message_id):
        with self.lock:
            message = self.messages.get(message_id)
            if message is None:
                return error(404, "ErrorItemNotFound")
            self.bodies += 1
            if message["claim_size"] is not None:
                # Says it is longer than it sends.
                return (200, {"Content-Type": "text/plain", "Content-Length": str(message["claim_size"])}, b"")
            return (200, {"Content-Type": "text/plain"}, self._raw(message))

    def _search(self, req):
        query = req["query"]
        with self.lock:
            text = query.get("$search", [""])[0]
            if len(text) < 2 or not text.startswith('"') or not text.endswith('"') or "$select" not in query:
                return error(400, "ErrorInvalidUrlQuery")
            self.searches += 1
            words = re.sub(r"\\(.)", r"\1", text[1:-1]).lower().split()
            found = []
            for message in self.messages.values():
                sender = " ".join(message["from"]) if message["from"] else ""
                holds = " ".join((message["subject"], message["preview"], sender)).lower()
                if all(word in holds for word in words):
                    found.append(message)
            found.sort(key=lambda m: (-m["date"], m["id"]))
            select = self._select(req)
            payload = {"value": [self._message_object(m, select) for m in found[:50]]}
            if len(found) > 50:
                payload["@odata.nextLink"] = self._link(req, "$skiptoken=more")
            return reply(200, payload)


STORE = GraphMailStore()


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
