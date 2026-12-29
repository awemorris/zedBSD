#!/usr/bin/python3
# Fake Google Drive v3 service module for tests/online-fake/server.py.
# Supports files/root, about, changes/startPageToken, paginated files.list
# (including q queries and incompleteSearch), changes.list, files.get
# (metadata and alt=media Range), and /change control mutations.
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
            "trashed": rec["trashed"],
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
                }
            return {
                "root_id": self.root_id,
                "items": out_items,
                "change_count": len(self.changes),
                "min_valid_token": self.min_valid_token,
                "saw_acknowledge_abuse": self.saw_acknowledge_abuse,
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

        m = re.match(r"^/drive/v3/files/([^/]+)$", path)
        if m and method == "GET":
            file_id = urllib.parse.unquote(m.group(1))
            return self._handle_files_get(file_id, query, headers, do_obj)

        return None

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
                            if rec["trashed"] != val:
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
                if rec is None or rec["removed"] or rec["trashed"]:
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
