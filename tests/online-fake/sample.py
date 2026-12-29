#!/usr/bin/python3
# Sample incremental sync service module for tests/online-fake/server.py.
# Supports delta changes with mark expiry, idempotent item creation via
# client_id, ETag-checked PATCH/DELETE, and Range GET/PUT content transfers.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import base64
import json
import re
import threading


class SampleStore:
    def __init__(self):
        self.lock = threading.Lock()
        self.items = {}
        self.changes = []
        self.client_ids = {}
        self.next_id = 1
        self.min_valid_mark = 0
        self.created = 0
        self.duplicate_creates = 0

    def load(self, data):
        with self.lock:
            self.items = {}
            self.changes = []
            self.client_ids = {}
            self.next_id = 1
            self.min_valid_mark = 0
            self.created = 0
            self.duplicate_creates = 0
            for raw in data.get("items", []):
                item_id = str(raw["id"])
                version = int(raw.get("version", 1))
                title = str(raw.get("title", ""))
                deleted = bool(raw.get("deleted", False))
                content_b64 = raw.get("content_b64", "")
                content = base64.b64decode(content_b64) if content_b64 else str(raw.get("content", "")).encode("utf-8")
                client_id = raw.get("client_id")
                rec = {
                    "id": item_id,
                    "version": version,
                    "title": title,
                    "deleted": deleted,
                    "content": content,
                }
                self.items[item_id] = rec
                if client_id:
                    self.client_ids[str(client_id)] = item_id
                self.changes.append({
                    "id": item_id,
                    "version": str(version),
                    "title": title,
                    "deleted": deleted,
                })

    def change(self, payload):
        op = payload.get("op")
        with self.lock:
            if op == "expire_marks":
                self.min_valid_mark = len(self.changes)
                return
            if op == "put":
                item_id = str(payload.get("id") or f"srv-{self.next_id}")
                if payload.get("id") is None:
                    self.next_id += 1
                prev = self.items.get(item_id)
                version = (prev["version"] + 1) if prev else int(payload.get("version", 1))
                title = str(payload.get("title", prev["title"] if prev else ""))
                content = str(payload.get("content", "")).encode("utf-8") if "content" in payload else (prev["content"] if prev else b"")
                rec = {
                    "id": item_id,
                    "version": version,
                    "title": title,
                    "deleted": False,
                    "content": content,
                }
                self.items[item_id] = rec
                self.changes.append({
                    "id": item_id,
                    "version": str(version),
                    "title": title,
                    "deleted": False,
                })
                return
            if op == "delete":
                item_id = str(payload["id"])
                prev = self.items.get(item_id)
                version = (prev["version"] + 1) if prev else 1
                rec = {
                    "id": item_id,
                    "version": version,
                    "title": prev["title"] if prev else "",
                    "deleted": True,
                    "content": b"",
                }
                self.items[item_id] = rec
                self.changes.append({
                    "id": item_id,
                    "version": str(version),
                    "title": rec["title"],
                    "deleted": True,
                })

    def get_stats(self):
        with self.lock:
            return {
                "created": self.created,
                "duplicate_creates": self.duplicate_creates,
            }

    def get_data(self):
        with self.lock:
            out_items = {}
            for k, v in self.items.items():
                out_items[k] = {
                    "id": v["id"],
                    "version": str(v["version"]),
                    "title": v["title"],
                    "deleted": v["deleted"],
                    "content_length": len(v["content"]),
                }
            return {
                "items": out_items,
                "change_count": len(self.changes),
                "min_valid_mark": self.min_valid_mark,
            }

    def handle(self, req):
        method = req["method"]
        path = req["path"]
        headers = req["headers"]
        query = req["query"]
        body = req["body"]
        port = req["port"]
        do_obj = req.get("do", {})

        if method == "GET" and path == "/v1/items/changes":
            return self._handle_changes(query, port, do_obj)

        if method == "POST" and path == "/v1/items":
            return self._handle_create(body)

        if method == "POST" and path == "/plain/upload":
            return (200, {"Content-Type": "application/json"}, json.dumps({"bytes": len(body)}).encode("utf-8"))

        m = re.match(r"^/v1/items/([^/]+)$", path)
        if m:
            item_id = m.group(1)
            if method == "GET":
                return self._handle_get_item(item_id)
            if method == "PATCH":
                return self._handle_patch(item_id, headers, body)
            if method == "DELETE":
                return self._handle_delete(item_id, headers)

        m = re.match(r"^/v1/items/([^/]+)/content$", path)
        if m:
            item_id = m.group(1)
            if method == "GET":
                return self._handle_get_content(item_id, headers)
            if method == "PUT":
                return self._handle_put_content(item_id, headers, body)

        return None

    def _handle_changes(self, query, port, do_obj):
        mark_raw = query.get("mark", ["0"])[0]
        top_raw = query.get("top", ["10"])[0]
        try:
            mark = int(mark_raw) if mark_raw != "" else 0
            top = max(1, int(top_raw))
        except ValueError:
            return (400, {"Content-Type": "application/json"}, b'{"error":{"code":"invalidRequest","message":"bad query"}}')

        with self.lock:
            if mark < self.min_valid_mark or mark < 0:
                return (410, {"Content-Type": "application/json"}, b'{"error":{"code":"syncStateNotFound","message":"mark expired"}}')
            page = [dict(c) for c in self.changes[mark : mark + top]]
            next_mark = mark + len(page)
            has_more = next_mark < len(self.changes)

        if do_obj.get("duplicate_item") and page:
            page.append(dict(page[0]))
        if do_obj.get("out_of_order") and len(page) >= 2:
            page.reverse()

        base = f"https://127.0.0.1:{port}/v1/items/changes"
        if has_more:
            resp = {"items": page, "next": f"{base}?mark={next_mark}&top={top}"}
        else:
            resp = {"items": page, "mark": f"{base}?mark={next_mark}&top={top}"}
        return (200, {"Content-Type": "application/json"}, json.dumps(resp, separators=(",", ":")).encode("utf-8"))

    def _handle_create(self, body):
        try:
            data = json.loads(body.decode("utf-8")) if body else {}
        except (UnicodeDecodeError, json.JSONDecodeError):
            return (400, {"Content-Type": "application/json"}, b'{"error":{"code":"invalidRequest","message":"bad json"}}')

        title = str(data.get("title", ""))
        client_id = data.get("client_id")
        with self.lock:
            if client_id is not None and str(client_id) in self.client_ids:
                existing_id = self.client_ids[str(client_id)]
                self.duplicate_creates += 1
                err_obj = {"id": existing_id, "error": {"code": "conflict", "message": "already created"}}
                return (409, {"Content-Type": "application/json"}, json.dumps(err_obj, separators=(",", ":")).encode("utf-8"))

            item_id = f"item-{self.next_id}"
            self.next_id += 1
            rec = {
                "id": item_id,
                "version": 1,
                "title": title,
                "deleted": False,
                "content": b"",
            }
            self.items[item_id] = rec
            if client_id is not None:
                self.client_ids[str(client_id)] = item_id
            self.created += 1
            self.changes.append({
                "id": item_id,
                "version": "1",
                "title": title,
                "deleted": False,
            })
        out = {"id": item_id, "version": "1", "title": title, "deleted": False}
        return (201, {"Content-Type": "application/json", "ETag": '"1"'}, json.dumps(out, separators=(",", ":")).encode("utf-8"))

    def _handle_get_item(self, item_id):
        with self.lock:
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return (404, {"Content-Type": "application/json"}, b'{"error":{"code":"itemNotFound","message":"missing"}}')
            out = {"id": rec["id"], "version": str(rec["version"]), "title": rec["title"], "deleted": False}
            etag = f'"{rec["version"]}"'
        return (200, {"Content-Type": "application/json", "ETag": etag}, json.dumps(out, separators=(",", ":")).encode("utf-8"))

    def _handle_patch(self, item_id, headers, body):
        try:
            data = json.loads(body.decode("utf-8")) if body else {}
        except (UnicodeDecodeError, json.JSONDecodeError):
            return (400, {"Content-Type": "application/json"}, b'{"error":{"code":"invalidRequest","message":"bad json"}}')

        if_match = headers.get("if-match")
        with self.lock:
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return (404, {"Content-Type": "application/json"}, b'{"error":{"code":"itemNotFound","message":"missing"}}')
            cur_etag = f'"{rec["version"]}"'
            if if_match is not None and if_match != "*" and if_match != cur_etag and if_match != str(rec["version"]):
                return (412, {"Content-Type": "application/json"}, b'{"error":{"code":"preconditionFailed","message":"etag mismatch"}}')
            if "title" in data:
                rec["title"] = str(data["title"])
            rec["version"] += 1
            self.changes.append({
                "id": item_id,
                "version": str(rec["version"]),
                "title": rec["title"],
                "deleted": False,
            })
            out = {"id": rec["id"], "version": str(rec["version"]), "title": rec["title"], "deleted": False}
            etag = f'"{rec["version"]}"'
        return (200, {"Content-Type": "application/json", "ETag": etag}, json.dumps(out, separators=(",", ":")).encode("utf-8"))

    def _handle_delete(self, item_id, headers):
        if_match = headers.get("if-match")
        with self.lock:
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return (404, {"Content-Type": "application/json"}, b'{"error":{"code":"itemNotFound","message":"missing"}}')
            cur_etag = f'"{rec["version"]}"'
            if if_match is not None and if_match != "*" and if_match != cur_etag and if_match != str(rec["version"]):
                return (412, {"Content-Type": "application/json"}, b'{"error":{"code":"preconditionFailed","message":"etag mismatch"}}')
            rec["version"] += 1
            rec["deleted"] = True
            self.changes.append({
                "id": item_id,
                "version": str(rec["version"]),
                "title": rec["title"],
                "deleted": True,
            })
        return (204, {}, b"")

    def _handle_get_content(self, item_id, headers):
        with self.lock:
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return (404, {"Content-Type": "application/json"}, b'{"error":{"code":"itemNotFound","message":"missing"}}')
            data = rec["content"]
            etag = f'"{rec["version"]}"'

        total = len(data)
        range_hdr = headers.get("range", "")
        if range_hdr.startswith("bytes="):
            spec = range_hdr[6:].strip()
            parts = spec.split("-", 1)
            if len(parts) != 2 or not parts[0]:
                return (416, {"Content-Range": f"bytes */{total}"}, b"")
            start = int(parts[0])
            end = int(parts[1]) if parts[1] else (total - 1)
            if start >= total or start > end or total == 0:
                return (416, {"Content-Range": f"bytes */{total}"}, b"")
            if end >= total:
                end = total - 1
            slice_data = data[start : end + 1]
            return (
                206,
                {
                    "Content-Type": "application/octet-stream",
                    "Content-Range": f"bytes {start}-{end}/{total}",
                    "ETag": etag,
                },
                slice_data,
            )
        return (200, {"Content-Type": "application/octet-stream", "ETag": etag}, data)

    def _handle_put_content(self, item_id, headers, body):
        if_match = headers.get("if-match")
        with self.lock:
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return (404, {"Content-Type": "application/json"}, b'{"error":{"code":"itemNotFound","message":"missing"}}')
            cur_etag = f'"{rec["version"]}"'
            if if_match is not None and if_match != "*" and if_match != cur_etag and if_match != str(rec["version"]):
                return (412, {"Content-Type": "application/json"}, b'{"error":{"code":"preconditionFailed","message":"etag mismatch"}}')
            rec["content"] = body
            rec["version"] += 1
            self.changes.append({
                "id": item_id,
                "version": str(rec["version"]),
                "title": rec["title"],
                "deleted": False,
            })
            etag = f'"{rec["version"]}"'
        return (200, {"Content-Type": "application/json", "ETag": etag}, json.dumps({"version": str(rec["version"])}).encode("utf-8"))


STORE = SampleStore()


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
