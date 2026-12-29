#!/usr/bin/python3
# Microsoft Graph mail service module for tests/online-fake/server.py: the
# folders of one mailbox, with paging and the request headers a real client
# must send.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import json
import re
import threading
import urllib.parse

ROOT_FOLDER = "F-ROOT"
JSON_HEADERS = {"Content-Type": "application/json"}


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

    def load(self, data):
        with self.lock:
            self.folders = {}
            self.order = []
            self.page_size = int(data.get("page_size", 100))
            self.bad_next = data.get("bad_next")
            for raw in data.get("folders", []):
                self._put_folder(raw)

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

    def get_stats(self):
        return {}

    def get_data(self):
        with self.lock:
            return {"folders": [dict(self.folders[f]) for f in self.order]}

    def handle(self, req):
        method = req["method"]
        path = req["path"]

        if not path.startswith("/v1.0/me/"):
            return None

        # Without the immutable ids, moving a message would change its id.
        if 'IdType="ImmutableId"' not in req["headers"].get("prefer", ""):
            return error(400, "ErrorIdFormat")

        if method != "GET":
            return None

        if path == "/v1.0/me/mailFolders":
            return self._list_folders(req, None)

        match = re.match(r"^/v1\.0/me/mailFolders/([^/]+)/childFolders$", path)
        if match:
            return self._list_folders(req, urllib.parse.unquote(match.group(1)))

        match = re.match(r"^/v1\.0/me/mailFolders/([^/]+)$", path)
        if match:
            return self._get_folder(req, urllib.parse.unquote(match.group(1)))

        return None

    def _find_folder(self, name):
        for folder_id in self.order:
            if self.folders[folder_id]["well_known"] == name:
                return self.folders[folder_id]
        return self.folders.get(name)

    def _folder_object(self, folder, select):
        parent = folder["parent"] if folder["parent"] is not None else ROOT_FOLDER
        whole = {
            "id": folder["id"],
            "displayName": folder["name"],
            "parentFolderId": parent,
            "childFolderCount": len(self._children(folder["id"])),
            "unreadItemCount": folder["unread"],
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
