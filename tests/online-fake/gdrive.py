#!/usr/bin/python3
# Fake Google Drive v3 service module for tests/online-fake/server.py.
# Supports files/root, about, changes/startPageToken, paginated files.list
# (including q queries and incompleteSearch), changes.list, files.get
# (metadata and alt=media Range), and /change control mutations.
# The writes: files/generateIds, metadata create and update, trash through
# update, resumable uploads with 308 answers, and the previous contents of an
# updated file kept as revisions.  A DELETE is counted; no client sends one.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import base64
import hashlib
import json
import re
import threading
import urllib.parse


def google_error(status, reason, message=""):
    err_entry = {"reason": reason}
    if message:
        err_entry["message"] = message
    payload = {
        "error": {
            "code": status,
            "status": reason,
            "message": message or reason,
            "errors": [err_entry],
        }
    }
    return (
        status,
        {"Content-Type": "application/json; charset=utf-8"},
        json.dumps(payload, separators=(",", ":")).encode("utf-8"),
    )


def unescape_query_lit(text):
    out = []
    i = 0
    while i < len(text):
        if text[i] == "\\" and i + 1 < len(text):
            out.append(text[i + 1])
            i += 2
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


def parse_drive_query(q):
    clauses = []
    i = 0
    n = len(q)
    while i < n:
        while i < n and q[i].isspace():
            i += 1
        if i >= n:
            break
        if q[i : i + 4].lower() == "and " or (i + 3 == n and q[i : i + 3].lower() == "and"):
            i += 3
            continue
        if q[i] == "'":
            i += 1
            lit = []
            while i < n:
                if q[i] == "\\" and i + 1 < n:
                    lit.append(q[i + 1])
                    i += 2
                elif q[i] == "'":
                    i += 1
                    break
                else:
                    lit.append(q[i])
                    i += 1
            val = "".join(lit)
            rest = q[i:].lstrip()
            m = re.match(r"^in\s+parents\b", rest, re.IGNORECASE)
            if m:
                clauses.append(("parent", val))
                i = len(q) - len(rest) + m.end()
                continue
            return None
        m = re.match(r"^name\s*=\s*'", q[i:], re.IGNORECASE)
        if m:
            i += m.end()
            lit = []
            while i < n:
                if q[i] == "\\" and i + 1 < n:
                    lit.append(q[i + 1])
                    i += 2
                elif q[i] == "'":
                    i += 1
                    break
                else:
                    lit.append(q[i])
                    i += 1
            clauses.append(("name", "".join(lit)))
            continue
        m = re.match(r"^trashed\s*=\s*(true|false)\b", q[i:], re.IGNORECASE)
        if m:
            clauses.append(("trashed", m.group(1).lower() == "true"))
            i += m.end()
            continue
        return None
    return clauses


class GDriveStore:
    def __init__(self):
        self.lock = threading.Lock()
        self.root_id = "0AR"
        self.items = {}
        self.item_order = []
        self.changes = []
        self.base_token = 1
        self.min_valid_token = 1
        self.page_size = 100
        self.quota_limit = 16106127360
        self.quota_usage = 0
        self.next_id = 1
        self.next_rev = 1
        self.files_list_page_calls = 0
        self.list_snapshots = {}
        self.next_snap_id = 1
        self.saw_acknowledge_abuse = 0
        self.created = 0
        self.duplicate_creates = 0
        self._reset_writes_locked()

    def _reset_writes_locked(self):
        self.sessions = {}
        self.next_session = 1
        self.next_generated = 1
        self.deletes = 0
        self.upload_bytes = 0
        self.sessions_opened = 0
        self.auth_on_upload = 0

    def _is_trashed_locked(self, rec):
        # An item is trashed itself or lies under a trashed folder.
        seen = set()
        while rec is not None and rec["id"] not in seen:
            if rec["trashed"]:
                return True
            seen.add(rec["id"])
            if not rec["parents"]:
                return False
            rec = self.items.get(rec["parents"][0])
        return False

    def _make_item_from_spec(self, raw):
        item_id = str(raw["id"])
        mime = str(raw.get("mimeType", "application/octet-stream"))
        content_b64 = raw.get("content_b64", "")
        if content_b64:
            content = base64.b64decode(content_b64)
        elif "content" in raw:
            content = str(raw["content"]).encode("utf-8")
        else:
            content = b""

        parents = raw.get("parents")
        if parents is not None:
            parents = [str(p) for p in parents]

        is_blob = (
            mime != "application/vnd.google-apps.folder"
            and mime != "application/vnd.google-apps.shortcut"
            and not mime.startswith("application/vnd.google-apps.")
            and not raw.get("no_blob", False)
        )
        omit_hash = bool(raw.get("omit_hash", False))
        omit_size = bool(raw.get("omit_size", False))

        sha_hex = raw.get("sha256Checksum")
        if sha_hex is None and is_blob and not omit_hash:
            sha_hex = hashlib.sha256(content).hexdigest()

        head_rev = raw.get("headRevisionId")
        if head_rev is None and is_blob and not omit_size:
            head_rev = f"0Bx{self.next_rev}"
            self.next_rev += 1

        caps = dict(
            raw.get(
                "capabilities",
                {
                    "canEdit": True,
                    "canTrash": True,
                    "canRename": True,
                    "canDownload": mime != "application/vnd.google-apps.folder",
                },
            )
        )

        rec = {
            "id": item_id,
            "name": raw.get("name", ""),
            "mimeType": mime,
            "parents": parents,
            "trashed": bool(raw.get("trashed", False)),
            "removed": bool(raw.get("removed", False)),
            "content": content,
            "sha256Checksum": sha_hex,
            "headRevisionId": head_rev,
            "createdTime": raw.get("createdTime", "2026-12-27T08:00:00.000Z"),
            "modifiedTime": raw.get("modifiedTime", "2026-12-27T08:00:00.000Z"),
            "webViewLink": raw.get("webViewLink"),
            "ownedByMe": raw.get("ownedByMe", True),
            "capabilities": caps,
            "shortcutDetails": raw.get("shortcutDetails"),
            "unsafe": bool(raw.get("unsafe", False)),
            "file_not_downloadable": bool(raw.get("file_not_downloadable", False)),
            "abusive_reason": raw.get("abusive_reason"),
            "omit_hash": omit_hash,
            "omit_size": omit_size,
            "custom_size": raw.get("size"),
            "bad_shape": bool(raw.get("bad_shape", False)),
        }
        return rec

    def _format_file(self, rec):
        if rec.get("bad_shape"):
            return {"id": rec["id"], "parents": rec["parents"]}
        out = {
            "id": rec["id"],
            "name": rec["name"],
            "mimeType": rec["mimeType"],
            "trashed": self._is_trashed_locked(rec),
            "createdTime": rec["createdTime"],
            "modifiedTime": rec["modifiedTime"],
            "ownedByMe": rec["ownedByMe"],
            "capabilities": dict(rec["capabilities"]),
        }
        if rec["parents"] is not None:
            out["parents"] = list(rec["parents"])
        if rec["webViewLink"] is not None:
            out["webViewLink"] = rec["webViewLink"]
        if rec["shortcutDetails"] is not None:
            out["shortcutDetails"] = dict(rec["shortcutDetails"])
        if rec["sha256Checksum"] is not None:
            out["sha256Checksum"] = rec["sha256Checksum"]
        if rec["headRevisionId"] is not None:
            out["headRevisionId"] = rec["headRevisionId"]
        if not rec["omit_size"]:
            if rec["custom_size"] is not None:
                out["size"] = str(rec["custom_size"])
            elif (
                rec["mimeType"] != "application/vnd.google-apps.folder"
                and rec["mimeType"] != "application/vnd.google-apps.shortcut"
                and not rec["mimeType"].startswith("application/vnd.google-apps.")
            ):
                out["size"] = str(len(rec["content"]))
        return out

    def load(self, data):
        with self.lock:
            self.root_id = str(data.get("root_id", "0AR"))
            self.items = {}
            self.item_order = []
            self.changes = []
            self.base_token = int(data.get("base_token", 1))
            self.min_valid_token = self.base_token
            self.page_size = int(data.get("page_size", 100))
            if "quota_limit" in data:
                self.quota_limit = data["quota_limit"]
            else:
                self.quota_limit = 16106127360
            self.quota_usage = int(data.get("quota_usage", 0))
            self.next_id = 1
            self.next_rev = 1
            self.files_list_page_calls = 0
            self.list_snapshots = {}
            self.next_snap_id = 1
            self.saw_acknowledge_abuse = 0
            self.created = 0
            self.duplicate_creates = 0
            self._reset_writes_locked()

            for raw in data.get("items", []):
                rec = self._make_item_from_spec(raw)
                self.items[rec["id"]] = rec
                self.item_order.append(rec["id"])
                if not rec["removed"]:
                    self.quota_usage += len(rec["content"])

    def _apply_change_locked(self, payload):
        op = payload.get("op")
        if op == "reset":
            self.root_id = str(payload.get("root_id", "0AR"))
            self.items = {}
            self.item_order = []
            self.changes = []
            self.base_token = int(payload.get("base_token", 1))
            self.min_valid_token = self.base_token
            self.page_size = int(payload.get("page_size", 100))
            self.quota_limit = payload.get("quota_limit", 16106127360)
            self.quota_usage = int(payload.get("quota_usage", 0))
            self.next_id = 1
            self.next_rev = 1
            self.files_list_page_calls = 0
            self.list_snapshots = {}
            self.next_snap_id = 1
            self.saw_acknowledge_abuse = 0
            self.created = 0
            self.duplicate_creates = 0
            self._reset_writes_locked()
            return
        if op == "expire_marks":
            self.min_valid_token = self.base_token + len(self.changes)
            return
        if op == "set_page_size":
            self.page_size = max(1, int(payload.get("page_size", 100)))
            return
        if op == "set_quota":
            self.quota_limit = payload.get("limit")
            self.quota_usage = int(payload.get("usage", self.quota_usage))
            return
        if op == "drive_change":
            self.changes.append({
                "changeType": str(payload.get("changeType", "drive")),
                "driveId": str(payload.get("driveId", "SD1")),
                "removed": bool(payload.get("removed", False)),
                "fileId": str(payload.get("fileId", "")),
            })
            return
        if op == "put_file" or op == "mkdir" or op == "doc" or op == "shortcut" or op == "put_raw":
            item_id = str(payload.get("id") or f"G{self.next_id}")
            if payload.get("id") is None:
                self.next_id += 1
            spec = dict(payload)
            spec["id"] = item_id
            if op == "mkdir":
                spec["mimeType"] = "application/vnd.google-apps.folder"
                spec["omit_hash"] = True
                spec["omit_size"] = True
            elif op == "doc":
                spec.setdefault("mimeType", "application/vnd.google-apps.document")
                spec["omit_hash"] = True
                spec["omit_size"] = True
            elif op == "shortcut":
                spec["mimeType"] = "application/vnd.google-apps.shortcut"
                spec["omit_hash"] = True
                spec["omit_size"] = True
            if "parent" in spec and "parents" not in spec:
                spec["parents"] = [spec["parent"]] if spec["parent"] else []
            prev = self.items.get(item_id)
            if prev is not None and not prev["removed"]:
                self.quota_usage = max(0, self.quota_usage - len(prev["content"]))
            rec = self._make_item_from_spec(spec)
            if item_id not in self.items:
                self.item_order.append(item_id)
            self.items[item_id] = rec
            self.quota_usage += len(rec["content"])
            self.changes.append({"changeType": "file", "removed": False, "fileId": item_id})
            return
        if op == "update_file":
            item_id = str(payload["id"])
            rec = self.items.get(item_id)
            if rec is None:
                return
            self.quota_usage = max(0, self.quota_usage - len(rec["content"]))
            if "content_b64" in payload or "content" in payload:
                rec.setdefault("revisions", []).append(rec["content"])
            if "content_b64" in payload:
                rec["content"] = base64.b64decode(payload["content_b64"])
            elif "content" in payload:
                rec["content"] = str(payload["content"]).encode("utf-8")
            self.quota_usage += len(rec["content"])
            if not rec["omit_hash"]:
                rec["sha256Checksum"] = hashlib.sha256(rec["content"]).hexdigest()
            if not rec["omit_size"]:
                rec["headRevisionId"] = f"0Bx{self.next_rev}"
                self.next_rev += 1
            if "modifiedTime" in payload:
                rec["modifiedTime"] = str(payload["modifiedTime"])
            if "name" in payload:
                rec["name"] = str(payload["name"])
            self.changes.append({"changeType": "file", "removed": False, "fileId": item_id})
            return
        if op == "move":
            item_id = str(payload["id"])
            rec = self.items.get(item_id)
            if rec is None:
                return
            if "parent" in payload:
                rec["parents"] = [str(payload["parent"])] if payload["parent"] else []
            if "parents" in payload:
                rec["parents"] = [str(p) for p in payload["parents"]] if payload["parents"] is not None else None
            if "name" in payload:
                rec["name"] = str(payload["name"])
            if "modifiedTime" in payload:
                rec["modifiedTime"] = str(payload["modifiedTime"])
            self.changes.append({"changeType": "file", "removed": False, "fileId": item_id})
            return
        if op == "trash":
            item_id = str(payload["id"])
            rec = self.items.get(item_id)
            if rec is None:
                return
            rec["trashed"] = True
            self.changes.append({"changeType": "file", "removed": False, "fileId": item_id})
            return
        if op == "untrash":
            item_id = str(payload["id"])
            rec = self.items.get(item_id)
            if rec is None:
                return
            rec["trashed"] = False
            self.changes.append({"changeType": "file", "removed": False, "fileId": item_id})
            return
        if op == "remove":
            item_id = str(payload["id"])
            rec = self.items.get(item_id)
            if rec is not None and not rec["removed"]:
                self.quota_usage = max(0, self.quota_usage - len(rec["content"]))
                rec["removed"] = True
            self.changes.append({"changeType": "file", "removed": True, "fileId": item_id})
            return

    def change(self, payload):
        with self.lock:
            self._apply_change_locked(payload)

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
                    "name": v["name"],
                    "mimeType": v["mimeType"],
                    "parents": v["parents"],
                    "trashed": v["trashed"],
                    "removed": v["removed"],
                    "sha256Checksum": v["sha256Checksum"],
                    "headRevisionId": v["headRevisionId"],
                    "content_length": len(v["content"]),
                    "content_sha256": hashlib.sha256(v["content"]).hexdigest(),
                    "effective_trashed": self._is_trashed_locked(v),
                    "modifiedTime": v["modifiedTime"],
                    "revisions": [hashlib.sha256(c).hexdigest() for c in v.get("revisions", [])],
                }
            return {
                "root_id": self.root_id,
                "items": out_items,
                "change_count": len(self.changes),
                "min_valid_token": self.min_valid_token,
                "saw_acknowledge_abuse": self.saw_acknowledge_abuse,
                "deletes": self.deletes,
                "upload_bytes": self.upload_bytes,
                "sessions_opened": self.sessions_opened,
                "auth_on_upload": self.auth_on_upload,
            }

    def handle(self, req):
        method = req["method"]
        path = req["path"]
        headers = req["headers"]
        query = req["query"]
        do_obj = req.get("do", {})

        if method == "GET" and path == "/drive/v3/files/root":
            return self._handle_root()
        if method == "GET" and path == "/drive/v3/about":
            return self._handle_about()
        if method == "GET" and path == "/drive/v3/changes/startPageToken":
            return self._handle_start_page_token()
        if method == "GET" and path == "/drive/v3/files":
            return self._handle_files_list(query, do_obj)
        if method == "GET" and path == "/drive/v3/changes":
            return self._handle_changes_list(query, do_obj)

        if method == "GET" and path == "/drive/v3/files/generateIds":
            return self._handle_generate_ids(query)
        if method == "POST" and path == "/drive/v3/files":
            return self._handle_create(req, do_obj)
        if path == "/upload/drive/v3/files" and method == "POST":
            return self._handle_session_open(req, None, do_obj)
        if path == "/upload/drive/v3/files" and method == "PUT":
            return self._handle_session_put(req, do_obj)

        m = re.match(r"^/upload/drive/v3/files/([^/]+)$", path)
        if m and method == "PATCH":
            return self._handle_session_open(req, urllib.parse.unquote(m.group(1)), do_obj)

        m = re.match(r"^/drive/v3/files/([^/]+)$", path)
        if m and method == "PATCH":
            return self._handle_update(req, urllib.parse.unquote(m.group(1)), do_obj)
        if m and method == "DELETE":
            return self._handle_delete(urllib.parse.unquote(m.group(1)))
        if m and method == "GET":
            file_id = urllib.parse.unquote(m.group(1))
            return self._handle_files_get(file_id, query, headers, do_obj)

        return None

    def _json_reply(self, status, obj, extra=None):
        headers = {"Content-Type": "application/json; charset=utf-8"}
        if extra:
            headers.update(extra)
        return (status, headers, json.dumps(obj, separators=(",", ":")).encode("utf-8"))

    def _mid_change_locked(self, do_obj):
        mc = do_obj.get("mid_change")
        if isinstance(mc, dict):
            mc = [mc]
        for entry in mc or []:
            self._apply_change_locked(entry)

    def _folder_locked(self, folder_id):
        if folder_id == self.root_id:
            return True
        rec = self.items.get(folder_id)
        return (
            rec is not None
            and not rec["removed"]
            and rec["mimeType"] == "application/vnd.google-apps.folder"
        )

    def _add_item_locked(self, meta, content):
        mime = str(meta.get("mimeType", "application/octet-stream"))
        folder = mime == "application/vnd.google-apps.folder"
        item_id = str(meta.get("id") or f"N{self.next_id}")
        if meta.get("id") is None:
            self.next_id += 1
        spec = {
            "id": item_id,
            "name": str(meta.get("name", "")),
            "mimeType": mime,
            "parents": meta.get("parents") or [self.root_id],
            "content_b64": base64.b64encode(content).decode("ascii"),
            "omit_hash": folder,
            "omit_size": folder,
        }
        if "modifiedTime" in meta:
            spec["modifiedTime"] = str(meta["modifiedTime"])
        rec = self._make_item_from_spec(spec)
        self.items[item_id] = rec
        self.item_order.append(item_id)
        self.quota_usage += len(content)
        self.created += 1
        self.changes.append({"changeType": "file", "removed": False, "fileId": item_id})
        return rec

    def _handle_generate_ids(self, query):
        try:
            count = int(query.get("count", ["10"])[0])
        except ValueError:
            return google_error(400, "badRequest", "bad count")
        count = max(1, min(1000, count))
        with self.lock:
            first = self.next_generated
            self.next_generated += count
        ids = [f"gen-{n}" for n in range(first, first + count)]
        return self._json_reply(200, {"kind": "drive#generatedIds", "space": "drive", "ids": ids})

    def _handle_create(self, req, do_obj):
        try:
            meta = json.loads(req["body"].decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            return google_error(400, "badRequest", "bad body")
        with self.lock:
            self._mid_change_locked(do_obj)
            if meta.get("id") is not None and str(meta["id"]) in self.items:
                self.duplicate_creates += 1
                return google_error(409, "fileIdInUse", "A file already exists with the provided ID")
            parents = meta.get("parents") or [self.root_id]
            if not self._folder_locked(str(parents[0])):
                return google_error(404, "notFound", "Parent not found")
            rec = self._add_item_locked(meta, b"")
            return self._json_reply(200, self._format_file(rec))

    def _handle_update(self, req, file_id, do_obj):
        try:
            meta = json.loads(req["body"].decode("utf-8")) if req["body"] else {}
        except (ValueError, UnicodeDecodeError):
            return google_error(400, "badRequest", "bad body")
        query = req["query"]
        add = query.get("addParents", [""])[0]
        remove = query.get("removeParents", [""])[0]
        with self.lock:
            self._mid_change_locked(do_obj)
            rec = self.items.get(file_id)
            if rec is None or rec["removed"]:
                return google_error(404, "notFound", "File not found")
            caps = rec["capabilities"]
            if meta.get("trashed") and not caps.get("canTrash", True):
                return google_error(403, "insufficientFilePermissions", "The user does not have sufficient permissions")
            if (add or "name" in meta) and not caps.get("canRename", True):
                return google_error(403, "insufficientFilePermissions", "The user does not have sufficient permissions")
            if add:
                if not self._folder_locked(add):
                    return google_error(404, "notFound", "Parent not found")
                parents = [p for p in rec["parents"] or [] if p != remove]
                parents.insert(0, add)
                rec["parents"] = parents
            if "name" in meta:
                rec["name"] = str(meta["name"])
            if "modifiedTime" in meta:
                rec["modifiedTime"] = str(meta["modifiedTime"])
            if "trashed" in meta:
                rec["trashed"] = bool(meta["trashed"])
            self.changes.append({"changeType": "file", "removed": False, "fileId": file_id})
            return self._json_reply(200, self._format_file(rec))

    def _handle_delete(self, file_id):
        with self.lock:
            self.deletes += 1
            self._apply_change_locked({"op": "remove", "id": file_id})
        return (204, {}, b"")

    def _handle_session_open(self, req, file_id, do_obj):
        if "authorization" not in req["headers"]:
            return google_error(401, "authError", "missing authorization")
        try:
            meta = json.loads(req["body"].decode("utf-8")) if req["body"] else {}
            total = int(req["headers"].get("x-upload-content-length", ""))
        except (ValueError, UnicodeDecodeError):
            return google_error(400, "badRequest", "bad session request")
        with self.lock:
            self._mid_change_locked(do_obj)
            if file_id is None:
                if meta.get("id") is not None and str(meta["id"]) in self.items:
                    self.duplicate_creates += 1
                    return google_error(409, "fileIdInUse", "A file already exists with the provided ID")
                parents = meta.get("parents") or [self.root_id]
                if not self._folder_locked(str(parents[0])):
                    return google_error(404, "notFound", "Parent not found")
            else:
                rec = self.items.get(file_id)
                if rec is None or rec["removed"]:
                    return google_error(404, "notFound", "File not found")
                if not rec["capabilities"].get("canEdit", True):
                    return google_error(403, "insufficientFilePermissions", "The user does not have sufficient permissions")
            if self.quota_limit is not None and self.quota_usage + total > int(self.quota_limit):
                return google_error(403, "storageQuotaExceeded", "The user's Drive storage quota has been exceeded")
            sid = f"U{self.next_session}"
            self.next_session += 1
            self.sessions_opened += 1
            self.sessions[sid] = {"file_id": file_id, "meta": meta, "total": total, "data": bytearray(), "done": None}
        base = do_obj.get("session_base") or f"https://127.0.0.1:{req['port']}"
        location = f"{base}/upload/drive/v3/files?uploadType=resumable&upload_id={sid}"
        return (200, {"Location": location}, b"")

    def _session_status_locked(self, session, with_range=True):
        headers = {}
        if with_range and len(session["data"]) > 0:
            headers["Range"] = f"bytes=0-{len(session['data']) - 1}"
        return (308, headers, b"")

    def _finish_session_locked(self, session):
        content = bytes(session["data"])
        file_id = session["file_id"]
        meta = session["meta"]
        if file_id is None:
            if meta.get("id") is not None and str(meta["id"]) in self.items:
                self.duplicate_creates += 1
                return google_error(409, "fileIdInUse", "A file already exists with the provided ID")
            parents = meta.get("parents") or [self.root_id]
            if not self._folder_locked(str(parents[0])):
                return google_error(404, "notFound", "Parent not found")
            rec = self._add_item_locked(meta, content)
        else:
            rec = self.items.get(file_id)
            if rec is None or rec["removed"]:
                return google_error(404, "notFound", "File not found")
            self.quota_usage = max(0, self.quota_usage - len(rec["content"])) + len(content)
            rec.setdefault("revisions", []).append(rec["content"])
            rec["content"] = content
            rec["sha256Checksum"] = hashlib.sha256(content).hexdigest()
            rec["headRevisionId"] = f"0Bx{self.next_rev}"
            rec["omit_hash"] = False
            rec["omit_size"] = False
            self.next_rev += 1
            rec["modifiedTime"] = str(meta.get("modifiedTime", "2026-12-27T09:00:00.000Z"))
            self.changes.append({"changeType": "file", "removed": False, "fileId": file_id})
        session["done"] = rec["id"]
        return self._json_reply(200, self._format_file(rec))

    def _handle_session_put(self, req, do_obj):
        sid = req["query"].get("upload_id", [""])[0]
        body = req["body"]
        content_range = req["headers"].get("content-range", "")
        with self.lock:
            if "authorization" in req["headers"]:
                self.auth_on_upload += 1
                return google_error(401, "authError", "a session URL takes no credential")
            self._mid_change_locked(do_obj)
            if do_obj.get("expire_session"):
                self.sessions.pop(sid, None)
            session = self.sessions.get(sid)
            if session is None:
                return google_error(404, "notFound", "No such upload session")
            total = session["total"]
            self.upload_bytes += len(body)

            if content_range == f"bytes */{total}" and not body:
                if session["done"] is not None:
                    return self._json_reply(200, self._format_file(self.items[session["done"]]))
                return self._session_status_locked(session, not do_obj.get("drop_range"))
            if session["done"] is not None:
                return self._json_reply(200, self._format_file(self.items[session["done"]]))

            if content_range:
                m = re.match(r"^bytes (\d+)-(\d+)/(\d+)$", content_range)
                if not m:
                    return google_error(400, "badRequest", "bad Content-Range")
                first, last, stated = int(m.group(1)), int(m.group(2)), int(m.group(3))
                if stated != total or len(body) != last - first + 1 or first > len(session["data"]):
                    return google_error(400, "badRequest", "Content-Range does not fit")
                if last + 1 < total and len(body) % 262144 != 0:
                    return google_error(400, "badRequest", "piece is not a multiple of 256 KiB")
            else:
                first = 0
                if len(body) != total:
                    return google_error(400, "badRequest", "short upload")

            kept = body
            if "ack_bytes" in do_obj:
                kept = body[: int(do_obj["ack_bytes"])]
            del session["data"][first:]
            session["data"].extend(kept)
            if len(session["data"]) == total and (total > 0 or not content_range):
                return self._finish_session_locked(session)
            return self._session_status_locked(session, not do_obj.get("drop_range"))

    def _handle_root(self):
        with self.lock:
            out = {"id": self.root_id}
        return (200, {"Content-Type": "application/json; charset=utf-8"}, json.dumps(out, separators=(",", ":")).encode("utf-8"))

    def _handle_about(self):
        with self.lock:
            sq = {"usage": str(self.quota_usage), "usageInDrive": str(self.quota_usage), "usageInDriveTrash": "0"}
            if self.quota_limit is not None:
                sq["limit"] = str(self.quota_limit)
            out = {"kind": "drive#about", "storageQuota": sq}
        return (200, {"Content-Type": "application/json; charset=utf-8"}, json.dumps(out, separators=(",", ":")).encode("utf-8"))

    def _handle_start_page_token(self):
        with self.lock:
            tok = str(self.base_token + len(self.changes))
        out = {"kind": "drive#startPageToken", "startPageToken": tok}
        return (200, {"Content-Type": "application/json; charset=utf-8"}, json.dumps(out, separators=(",", ":")).encode("utf-8"))

    def _handle_files_list(self, query, do_obj):
        q_str = query.get("q", [""])[0]
        clauses = parse_drive_query(q_str) if q_str else []
        if clauses is None:
            return google_error(400, "invalidQuery", "invalid q")

        page_tok = query.get("pageToken", [""])[0]
        try:
            req_size = int(query.get("pageSize", ["1000"])[0])
        except ValueError:
            return google_error(400, "badRequest", "bad pageSize")
        req_size = max(1, min(1000, req_size))

        with self.lock:
            self.files_list_page_calls += 1
            page_num = self.files_list_page_calls

            if do_obj.get("bad_page_token") and page_tok:
                st = int(do_obj.get("expired_status", 400))
                reason = "notFound" if st == 404 else "badRequest"
                return google_error(st, reason, "invalid pageToken")

            offset = 0
            matched = None
            snap_id = None
            if page_tok:
                if page_tok.startswith("s:"):
                    parts = page_tok.split(":")
                    if len(parts) != 3:
                        return google_error(400, "badRequest", "bad pageToken")
                    snap_id = parts[1]
                    try:
                        offset = int(parts[2])
                    except ValueError:
                        return google_error(400, "badRequest", "bad pageToken")
                    matched = self.list_snapshots.get(snap_id)
                    if matched is None:
                        return google_error(400, "badRequest", "expired pageToken")
                elif page_tok.startswith("p:"):
                    try:
                        offset = int(page_tok[2:])
                    except ValueError:
                        return google_error(400, "badRequest", "bad pageToken")
                else:
                    return google_error(400, "badRequest", "bad pageToken")

            if matched is None:
                matched = []
                for fid in self.item_order:
                    rec = self.items[fid]
                    if rec["removed"]:
                        continue
                    ok = True
                    for kind, val in clauses:
                        if kind == "trashed":
                            if self._is_trashed_locked(rec) != val:
                                ok = False
                                break
                        elif kind == "parent":
                            if not rec["parents"] or val not in rec["parents"]:
                                ok = False
                                break
                        elif kind == "name":
                            if rec["name"] != val:
                                ok = False
                                break
                    if ok:
                        matched.append(self._format_file(rec))
                if do_obj.get("reverse_order"):
                    matched.reverse()

            limit = min(req_size, self.page_size)
            page_items = matched[offset : offset + limit]
            next_off = offset + len(page_items)
            has_more = next_off < len(matched)
            if has_more and snap_id is None:
                snap_id = str(self.next_snap_id)
                self.next_snap_id += 1
                self.list_snapshots[snap_id] = matched
            elif not has_more and snap_id is not None:
                self.list_snapshots.pop(snap_id, None)

            on_page = do_obj.get("on_page")
            should_trigger = (on_page is None) or (int(on_page) == page_num)
            incomplete = bool(do_obj.get("incomplete_search", False)) and should_trigger

            if should_trigger and "mid_change" in do_obj:
                mc = do_obj["mid_change"]
                if isinstance(mc, list):
                    for ch_item in mc:
                        self._apply_change_locked(ch_item)
                elif isinstance(mc, dict):
                    self._apply_change_locked(mc)

        resp = {
            "kind": "drive#fileList",
            "incompleteSearch": incomplete,
            "files": page_items,
        }
        if has_more:
            resp["nextPageToken"] = f"s:{snap_id}:{next_off}"
        return (200, {"Content-Type": "application/json; charset=utf-8"}, json.dumps(resp, separators=(",", ":")).encode("utf-8"))

    def _handle_changes_list(self, query, do_obj):
        tok_raw = query.get("pageToken", [""])[0]
        if not tok_raw:
            return google_error(400, "badRequest", "missing pageToken")
        try:
            tok = int(tok_raw)
        except ValueError:
            return google_error(400, "badRequest", "bad pageToken")

        try:
            req_size = int(query.get("pageSize", ["1000"])[0])
        except ValueError:
            return google_error(400, "badRequest", "bad pageSize")
        req_size = max(1, min(1000, req_size))

        include_removed = query.get("includeRemoved", ["true"])[0].lower() != "false"
        restrict_my_drive = query.get("restrictToMyDrive", ["false"])[0].lower() == "true"

        with self.lock:
            max_tok = self.base_token + len(self.changes)
            if tok < self.min_valid_token or tok > max_tok:
                st = int(do_obj.get("expired_status", 400))
                reason = "notFound" if st == 404 else "badRequest"
                return google_error(st, reason, "expired pageToken")

            start_idx = tok - self.base_token
            limit = min(req_size, self.page_size)
            slice_changes = self.changes[start_idx : start_idx + limit]
            next_idx = start_idx + len(slice_changes)
            has_more = next_idx < len(self.changes)

            out_changes = []
            for ch in slice_changes:
                ctype = ch.get("changeType", "file")
                if ctype != "file":
                    out_changes.append({
                        "changeType": ctype,
                        "driveId": ch.get("driveId", "SD1"),
                        "removed": bool(ch.get("removed", False)),
                    })
                    continue

                fid = ch["fileId"]
                is_rem = bool(ch.get("removed", False))
                rec = self.items.get(fid)
                if is_rem or rec is None or rec["removed"]:
                    if not include_removed:
                        continue
                    out_changes.append({
                        "changeType": "file",
                        "removed": True,
                        "fileId": fid,
                    })
                    continue

                if restrict_my_drive and not rec["parents"]:
                    continue

                out_changes.append({
                    "changeType": "file",
                    "removed": False,
                    "fileId": fid,
                    "file": self._format_file(rec),
                })

            next_tok = str(self.base_token + next_idx)

        resp = {
            "kind": "drive#changeList",
            "changes": out_changes,
        }
        if has_more:
            resp["nextPageToken"] = next_tok
        else:
            resp["newStartPageToken"] = next_tok
        return (200, {"Content-Type": "application/json; charset=utf-8"}, json.dumps(resp, separators=(",", ":")).encode("utf-8"))

    def _handle_files_get(self, file_id, query, headers, do_obj):
        alt = query.get("alt", [""])[0]
        if alt == "media":
            with self.lock:
                if "acknowledgeAbuse" in query:
                    self.saw_acknowledge_abuse += 1
                rec = self.items.get(file_id)
                if rec is None or rec["removed"] or self._is_trashed_locked(rec):
                    return google_error(404, "notFound", "File not found")
                if (
                    rec["mimeType"] == "application/vnd.google-apps.folder"
                    or rec["mimeType"] == "application/vnd.google-apps.shortcut"
                    or rec["mimeType"].startswith("application/vnd.google-apps.")
                    or rec["file_not_downloadable"]
                ):
                    return google_error(403, "fileNotDownloadable", "Only files with binary content can be downloaded")
                if rec["unsafe"]:
                    reason = rec.get("abusive_reason") or "cannotDownloadAbusiveFile"
                    return google_error(403, reason, "This file has been identified as malware or spam")
                data = rec["content"]

            if do_obj.get("force_200"):
                return (200, {"Content-Type": "application/octet-stream"}, data)

            total = len(data)
            range_hdr = headers.get("range", "")
            if range_hdr.startswith("bytes="):
                spec = range_hdr[6:].strip()
                parts = spec.split("-", 1)
                if len(parts) != 2 or not parts[0]:
                    return (416, {"Content-Range": f"bytes */{total}"}, b"")
                try:
                    start = int(parts[0])
                    end = int(parts[1]) if parts[1] else (total - 1)
                except ValueError:
                    return (416, {"Content-Range": f"bytes */{total}"}, b"")
                if start >= total or start > end or total == 0:
                    return (416, {"Content-Range": f"bytes */{total}"}, b"")
                if end >= total:
                    end = total - 1
                slice_data = data[start : end + 1]
                cr = do_obj.get("wrong_content_range") or f"bytes {start}-{end}/{total}"
                return (
                    206,
                    {
                        "Content-Type": "application/octet-stream",
                        "Content-Range": cr,
                    },
                    slice_data,
                )
            return (200, {"Content-Type": "application/octet-stream"}, data)

        with self.lock:
            rec = self.items.get(file_id)
            if rec is None and file_id == self.root_id:
                # The top folder has metadata but no parents.
                return self._json_reply(200, {
                    "id": self.root_id,
                    "name": "My Drive",
                    "mimeType": "application/vnd.google-apps.folder",
                    "trashed": False,
                })
            if rec is None or rec["removed"]:
                return google_error(404, "notFound", "File not found")
            out = self._format_file(rec)
        return (200, {"Content-Type": "application/json; charset=utf-8"}, json.dumps(out, separators=(",", ":")).encode("utf-8"))


STORE = GDriveStore()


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
