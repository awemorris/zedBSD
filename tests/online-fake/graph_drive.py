#!/usr/bin/python3
# Fake Microsoft Graph OneDrive service module for tests/online-fake/server.py.
# Supports drive/quota, root, delta pagination with personal/business modes,
# mark expiry (410 + Location), item/child/children queries, downloadUrl
# transfers (Range 206/200, expiry, Authorization rejection), upload sessions,
# 0-byte PUT, folder creation, PATCH, DELETE, rewrite mode, and /change hooks.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import base64
import datetime
import functools
import json
import os
import re
import threading
import time
import urllib.parse


RESERVED_NAMES = {
    "con", "prn", "aux", "nul",
    "com0", "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
    "lpt0", "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
    "desktop.ini", ".lock",
}
BAD_CHARS = set('"*:<>?/\\|')


@functools.lru_cache(maxsize=64)
def quickxor_b64(data: bytes) -> str:
    width_bits = 160
    width_bytes = 20
    shift_step = 11
    cells = [0, 0, 0]
    shift = 0
    length = len(data)

    if length < width_bits:
        chunks = [data]
    else:
        acc = 0
        full_blocks = length // width_bits
        off = 0
        for _ in range(full_blocks):
            acc ^= int.from_bytes(data[off : off + width_bits], "little")
            off += width_bits
        folded = bytearray(acc.to_bytes(width_bits, "little"))
        rem = length - off
        for idx in range(rem):
            folded[idx] ^= data[off + idx]
        chunks = [bytes(folded)]

    for chunk in chunks:
        cell = shift // 64
        offset = shift % 64
        for byte in chunk:
            cell_bits = 32 if cell == 2 else 64
            if offset <= cell_bits - 8:
                cells[cell] ^= (byte << offset)
            else:
                next_cell = 0 if cell == 2 else (cell + 1)
                low = cell_bits - offset
                cells[cell] ^= (byte << offset)
                cells[next_cell] ^= (byte >> low)
            if cell == 2:
                cells[2] &= 0xFFFFFFFF
            offset += shift_step
            while offset >= cell_bits:
                offset -= cell_bits
                cell = 0 if cell == 2 else (cell + 1)
                cell_bits = 32 if cell == 2 else 64
        shift = (shift + shift_step * (len(chunk) % width_bits)) % width_bits

    digest = bytearray(width_bytes)
    digest[0:8] = (cells[0] & 0xFFFFFFFFFFFFFFFF).to_bytes(8, "little")
    digest[8:16] = (cells[1] & 0xFFFFFFFFFFFFFFFF).to_bytes(8, "little")
    digest[16:20] = (cells[2] & 0xFFFFFFFF).to_bytes(4, "little")
    len_bytes = length.to_bytes(8, "little")
    for idx in range(8):
        digest[12 + idx] ^= len_bytes[idx]
    return base64.b64encode(bytes(digest)).decode("ascii")


def fold_ascii(name: str) -> str:
    out = []
    for ch in name:
        code = ord(ch)
        if 65 <= code <= 90:
            out.append(chr(code + 32))
        else:
            out.append(ch)
    return "".join(out)


def is_valid_onedrive_name(name: str) -> bool:
    if not name or name in (".", ".."):
        return False
    if len(name.encode("utf-8")) > 255:
        return False
    if name[0] == " " or name[-1] == " ":
        return False
    for ch in name:
        code = ord(ch)
        if code < 0x20 or code == 0x7F or ch in BAD_CHARS:
            return False
    low = fold_ascii(name)
    if "_vti_" in low or low.startswith("~$"):
        return False
    if low in RESERVED_NAMES:
        return False
    stem = low.split(".", 1)[0]
    if stem in RESERVED_NAMES:
        return False
    return True


def fmt_rfc3339(sec: int) -> str:
    dt = datetime.datetime.fromtimestamp(int(sec), tz=datetime.timezone.utc)
    return dt.strftime("%Y-%m-%dT%H:%M:%SZ")


def parse_rfc3339_to_epoch(text: str, fallback: int) -> int:
    try:
        norm = text
        if norm.endswith("Z"):
            norm = norm[:-1] + "+00:00"
        dt = datetime.datetime.fromisoformat(norm)
        return int(dt.timestamp())
    except Exception:
        return fallback


class GraphDriveStore:
    def __init__(self):
        self.lock = threading.Lock()
        self.reset_state({})

    def reset_state(self, data):
        self.drive_id = str(data.get("drive_id", "b!dr1"))
        self.root_id = str(data.get("root_id", "R1"))
        env_biz = os.environ.get("GRAPH_DRIVE_BUSINESS") == "1"
        self.business = bool(data.get("business", env_biz))
        self.rewrite = bool(data.get("rewrite", False))
        self.page_size = int(data.get("page_size", 500))
        self.quota_total = int(data.get("quota_total", 5368709120))
        self.quota_used = int(data.get("quota_used", 0))
        self.dl_base = data.get("dl_base")
        self.resync_code = str(data.get("resync_code", "resyncChangesApplyDifferences"))
        self.omit_dl = bool(data.get("omit_dl", False))
        self.dl_expired_status = int(data.get("dl_expired_status", 403))

        self.items = {}
        self.changes = []
        self.delta_sessions = {}
        self.upload_sessions = {}
        self.upload_bytes = 0
        self.sessions_opened = 0
        self.session_ttl = int(data.get("session_ttl", 3600))
        self.reject_file_time = bool(data.get("reject_file_time", False))
        self.echo_upload_url = bool(data.get("echo_upload_url", False))
        self.next_item_seq = 1
        self.next_sess_seq = 1
        self.next_dl_seq = 1
        self.mark_epoch = 1
        self.now_sec = int(data.get("now_sec", 1735430400))

        self.auth_on_plain = 0
        self.created = 0
        self.duplicate_creates = 0

        root_rec = {
            "id": self.root_id,
            "name": "root",
            "parent": "",
            "kind": "root",
            "content": b"",
            "version": 1,
            "etag": f'"{self.root_id},1"',
            "ctag": f'"c:{self.root_id},1"',
            "created": self.now_sec,
            "modified": self.now_sec,
            "fs_modified": self.now_sec,
            "deleted": False,
            "web_url": f"https://example.invalid/{self.root_id}",
            "omit_hash": False,
            "malware": False,
            "package": None,
            "remote_item": None,
            "extra_facets": {},
            "omit_parent_id": False,
            "omit_name": False,
            "raw_override": None,
            "dl_token": f"dl_{self.next_dl_seq}",
        }
        self.next_dl_seq += 1
        self.items[self.root_id] = root_rec
        self._append_change_locked(self.root_id, False)

        for raw in data.get("items", []):
            self._put_from_dict_locked(raw)

    def _new_dl_token_locked(self) -> str:
        tok = f"dl_{self.next_dl_seq}"
        self.next_dl_seq += 1
        return tok

    def _append_change_locked(self, item_id: str, deleted: bool):
        self.changes.append({
            "seq": len(self.changes) + 1,
            "id": item_id,
            "deleted": deleted,
        })

    def _find_child_locked(self, parent_id: str, name: str, skip_id=None):
        target = fold_ascii(name)
        for rec in self.items.values():
            if rec["deleted"] or rec["kind"] == "root":
                continue
            if skip_id is not None and rec["id"] == skip_id:
                continue
            if rec["parent"] == parent_id and fold_ascii(rec["name"]) == target:
                return rec
        return None

    def _put_from_dict_locked(self, raw):
        item_id = raw.get("id")
        if item_id is None:
            item_id = f"I{self.next_item_seq}"
            self.next_item_seq += 1
        item_id = str(item_id)

        prev = self.items.get(item_id)
        ver = (prev["version"] + 1) if prev else int(raw.get("version", 1))

        if "content_b64" in raw:
            content = base64.b64decode(raw["content_b64"])
        elif "content" in raw:
            content = str(raw["content"]).encode("utf-8")
        elif prev is not None:
            content = prev["content"]
        else:
            content = b""

        created = int(raw.get("created", prev["created"] if prev else self.now_sec))
        fs_mod = int(raw.get("modified", prev["fs_modified"] if prev else self.now_sec))
        mod = int(raw.get("service_modified", fs_mod))
        kind = str(raw.get("kind", prev["kind"] if prev else "file"))

        if prev is not None and prev["kind"] == "file" and not prev["deleted"]:
            self.quota_used = max(0, self.quota_used - len(prev["content"]))
        if kind == "file" and not bool(raw.get("deleted", False)):
            self.quota_used += len(content)

        rec = {
            "id": item_id,
            "name": str(raw.get("name", prev["name"] if prev else "")),
            "parent": str(raw.get("parent", prev["parent"] if prev else self.root_id)),
            "kind": kind,
            "content": content,
            "version": ver,
            "etag": str(raw.get("etag", f'"{item_id},{ver}"')),
            "ctag": f'"c:{item_id},{ver}"',
            "created": created,
            "modified": mod,
            "fs_modified": fs_mod,
            "deleted": bool(raw.get("deleted", False)),
            "web_url": raw.get("webUrl", prev["web_url"] if prev else f"https://example.invalid/{item_id}"),
            "omit_hash": bool(raw.get("omit_hash", prev["omit_hash"] if prev else False)),
            "malware": bool(raw.get("malware", prev["malware"] if prev else False)),
            "package": raw.get("package", prev["package"] if prev else None),
            "remote_item": raw.get("remoteItem", prev["remote_item"] if prev else None),
            "extra_facets": dict(raw.get("extra_facets", prev["extra_facets"] if prev else {})),
            "omit_parent_id": bool(raw.get("omit_parent_id", prev["omit_parent_id"] if prev else False)),
            "parent_path": raw.get("parent_path", prev.get("parent_path") if prev else None),
            "also_folder": bool(raw.get("also_folder", prev.get("also_folder", False) if prev else False)),
            "omit_name": bool(raw.get("omit_name", prev["omit_name"] if prev else False)),
            "raw_override": raw.get("raw_override", prev["raw_override"] if prev else None),
            "dl_token": self._new_dl_token_locked(),
        }
        self.items[item_id] = rec
        self._append_change_locked(item_id, rec["deleted"])
        return rec

    def _serialize_item_locked(self, rec, port: int, include_dl: bool):
        if rec.get("raw_override") is not None:
            return dict(rec["raw_override"])

        if rec["deleted"]:
            out = {
                "id": rec["id"],
                "deleted": {"state": "deleted"},
                "parentReference": {"driveId": self.drive_id, "id": rec["parent"]},
            }
            if not self.business and rec["name"]:
                out["name"] = rec["name"]
            return out

        out = {"id": rec["id"]}
        if not rec.get("omit_name"):
            out["name"] = rec["name"]

        if rec["kind"] == "root":
            out["root"] = {}
            out["folder"] = {"childCount": self._count_children_locked(rec["id"])}
            out["parentReference"] = {"driveId": self.drive_id}
            return out

        pref = {"driveId": self.drive_id}
        if not rec.get("omit_parent_id"):
            pref["id"] = rec["parent"]
        if rec.get("parent_path") is not None:
            pref["path"] = rec["parent_path"]
        out["parentReference"] = pref

        out["eTag"] = rec["etag"]
        if not self.business:
            out["cTag"] = rec["ctag"]
        out["createdDateTime"] = fmt_rfc3339(rec["created"])
        out["lastModifiedDateTime"] = fmt_rfc3339(rec["modified"])
        out["fileSystemInfo"] = {
            "createdDateTime": fmt_rfc3339(rec["created"]),
            "lastModifiedDateTime": fmt_rfc3339(rec["fs_modified"]),
        }
        if rec.get("web_url") is not None:
            out["webUrl"] = rec["web_url"]

        kind = rec["kind"]
        if kind == "folder":
            out["folder"] = {"childCount": self._count_children_locked(rec["id"])}
        elif kind == "file":
            out["size"] = len(rec["content"])
            file_facet = {"mimeType": "application/octet-stream"}
            if not rec.get("omit_hash"):
                file_facet["hashes"] = {"quickXorHash": quickxor_b64(rec["content"])}
            out["file"] = file_facet
            if rec.get("malware"):
                out["malware"] = {}
            if include_dl and not self.omit_dl:
                out["@microsoft.graph.downloadUrl"] = self._download_url(rec, port)
        elif kind == "package":
            out["package"] = rec["package"] if rec["package"] is not None else {"type": "oneNote"}
            if rec.get("also_folder"):
                out["folder"] = {"childCount": 0}
        elif kind == "remoteItem":
            ri = rec["remote_item"] if rec["remote_item"] is not None else {
                "id": f"X-{rec['id']}",
                "folder": {"childCount": 0},
                "parentReference": {"driveId": "b!other"},
            }
            out["remoteItem"] = ri
            if rec.get("also_folder"):
                out["folder"] = {"childCount": 0}
        else:
            for fk, fv in rec.get("extra_facets", {}).items():
                out[fk] = fv

        if rec.get("malware") and kind != "file":
            out["malware"] = {}

        return out

    def _download_url(self, rec, port: int):
        dl_base = self.dl_base if self.dl_base else f"https://localhost:{port}"
        return f"{dl_base}/dl/{urllib.parse.quote(rec['id'], safe='!')}?token={rec['dl_token']}"

    def _count_children_locked(self, folder_id: str) -> int:
        count = 0
        for rec in self.items.values():
            if not rec["deleted"] and rec["kind"] != "root" and rec["parent"] == folder_id:
                count += 1
        return count

    def _collect_subtree_locked(self, folder_id: str):
        children = [
            rec for rec in self.items.values()
            if not rec["deleted"] and rec["kind"] != "root" and rec["parent"] == folder_id
        ]
        result = []
        for ch in children:
            if ch["kind"] == "folder":
                result.extend(self._collect_subtree_locked(ch["id"]))
            result.append(ch)
        return result

    def load(self, data):
        with self.lock:
            self.reset_state(data)

    def change(self, payload):
        op = payload.get("op")
        with self.lock:
            if op == "reset":
                self.reset_state(payload)
                return
            if op == "expire_marks":
                self.mark_epoch += 1
                return
            if op == "expire_upload_sessions":
                self.upload_sessions = {}
                return
            if op == "expire_download_urls":
                if "status" in payload:
                    self.dl_expired_status = int(payload["status"])
                for rec in self.items.values():
                    rec["dl_token"] = self._new_dl_token_locked()
                return
            if op == "config":
                if "business" in payload:
                    self.business = bool(payload["business"])
                if "rewrite" in payload:
                    self.rewrite = bool(payload["rewrite"])
                if "page_size" in payload:
                    self.page_size = max(1, int(payload["page_size"]))
                if "quota_total" in payload:
                    self.quota_total = int(payload["quota_total"])
                if "quota_used" in payload:
                    self.quota_used = int(payload["quota_used"])
                if "dl_base" in payload:
                    self.dl_base = payload["dl_base"]
                if "omit_dl" in payload:
                    self.omit_dl = bool(payload["omit_dl"])
                if "resync_code" in payload:
                    self.resync_code = str(payload["resync_code"])
                if "session_ttl" in payload:
                    self.session_ttl = int(payload["session_ttl"])
                if "echo_upload_url" in payload:
                    self.echo_upload_url = bool(payload["echo_upload_url"])
                if "reject_file_time" in payload:
                    self.reject_file_time = bool(payload["reject_file_time"])
                if "dl_expired_status" in payload:
                    self.dl_expired_status = int(payload["dl_expired_status"])
                return
            if op in ("put", "create", "update", "modify"):
                item_id = payload.get("id")
                if item_id is not None and str(item_id) in self.items and op in ("update", "modify"):
                    rec = self.items[str(item_id)]
                    if "content_b64" in payload:
                        new_bytes = base64.b64decode(payload["content_b64"])
                    elif "content" in payload:
                        new_bytes = str(payload["content"]).encode("utf-8")
                    else:
                        new_bytes = rec["content"]
                    if rec["kind"] == "file" and not rec["deleted"]:
                        self.quota_used = max(0, self.quota_used - len(rec["content"]))
                        self.quota_used += len(new_bytes)
                    rec["content"] = new_bytes
                    rec["version"] += 1
                    rec["etag"] = f'"{rec["id"]},{rec["version"]}"'
                    rec["ctag"] = f'"c:{rec["id"]},{rec["version"]}"'
                    if "modified" in payload:
                        rec["fs_modified"] = int(payload["modified"])
                        rec["modified"] = int(payload["modified"])
                    if "name" in payload:
                        rec["name"] = str(payload["name"])
                        rec["modified"] += 1
                    if "parent" in payload:
                        rec["parent"] = str(payload["parent"])
                    rec["deleted"] = False
                    rec["dl_token"] = self._new_dl_token_locked()
                    self._append_change_locked(rec["id"], False)
                else:
                    rec = self._put_from_dict_locked(payload)
                return
            if op == "move":
                rec = self.items.get(str(payload["id"]))
                if rec is not None and not rec["deleted"]:
                    if "parent" in payload:
                        rec["parent"] = str(payload["parent"])
                    if "name" in payload:
                        rec["name"] = str(payload["name"])
                    rec["version"] += 1
                    rec["etag"] = f'"{rec["id"]},{rec["version"]}"'
                    rec["ctag"] = f'"c:{rec["id"]},{rec["version"]}"'
                    rec["modified"] += 1
                    self._append_change_locked(rec["id"], False)
                return
            if op in ("delete", "trash"):
                target_id = str(payload["id"])
                rec = self.items.get(target_id)
                if rec is None:
                    return
                if payload.get("recursive") and rec["kind"] == "folder":
                    desc = self._collect_subtree_locked(target_id)
                    if not self.business:
                        desc.reverse()
                    for ch in desc:
                        if ch["kind"] == "file" and not ch["deleted"]:
                            self.quota_used = max(0, self.quota_used - len(ch["content"]))
                        ch["deleted"] = True
                        ch["version"] += 1
                        ch["etag"] = f'"{ch["id"]},{ch["version"]}"'
                        self._append_change_locked(ch["id"], True)
                if rec["kind"] == "file" and not rec["deleted"]:
                    self.quota_used = max(0, self.quota_used - len(rec["content"]))
                rec["deleted"] = True
                rec["version"] += 1
                rec["etag"] = f'"{rec["id"]},{rec["version"]}"'
                self._append_change_locked(rec["id"], True)
                return
            if op == "restore":
                rec = self.items.get(str(payload["id"]))
                if rec is not None and rec["deleted"]:
                    rec["deleted"] = False
                    if "parent" in payload:
                        rec["parent"] = str(payload["parent"])
                    if "name" in payload:
                        rec["name"] = str(payload["name"])
                    if rec["kind"] == "file":
                        self.quota_used += len(rec["content"])
                    rec["version"] += 1
                    rec["etag"] = f'"{rec["id"]},{rec["version"]}"'
                    rec["ctag"] = f'"c:{rec["id"]},{rec["version"]}"'
                    rec["dl_token"] = self._new_dl_token_locked()
                    self._append_change_locked(rec["id"], False)
                return
            if op in ("add_shared", "remote_item"):
                raw = dict(payload)
                raw["kind"] = "remoteItem"
                self._put_from_dict_locked(raw)
                return
            if op in ("add_unknown", "unknown_facet"):
                raw = dict(payload)
                raw["kind"] = "unknown"
                if "extra_facets" not in raw:
                    raw["extra_facets"] = {"customFacet": {"tag": "v1"}}
                self._put_from_dict_locked(raw)
                return

    def get_stats(self):
        with self.lock:
            return {
                "created": self.created,
                "duplicate_creates": self.duplicate_creates,
                "auth_on_plain": self.auth_on_plain,
            }

    def get_data(self):
        with self.lock:
            out_items = {}
            for iid, rec in self.items.items():
                out_items[iid] = {
                    "id": rec["id"],
                    "name": rec["name"],
                    "parent": rec["parent"],
                    "kind": rec["kind"],
                    "version": rec["version"],
                    "deleted": rec["deleted"],
                    "size": len(rec["content"]),
                    "quickxor": quickxor_b64(rec["content"]) if rec["kind"] == "file" else "",
                }
            return {
                "items": out_items,
                "change_count": len(self.changes),
                "mark_epoch": self.mark_epoch,
                "auth_on_plain": self.auth_on_plain,
                "upload_bytes": self.upload_bytes,
                "sessions_opened": self.sessions_opened,
                "quota_total": self.quota_total,
                "quota_used": self.quota_used,
            }

    def _err(self, status: int, code: str, message: str, extra_headers=None, inner_code=None):
        hdrs = {"Content-Type": "application/json; charset=utf-8"}
        if extra_headers:
            hdrs.update(extra_headers)
        err_obj = {"code": code, "message": message}
        if inner_code:
            err_obj["innerError"] = {"code": inner_code}
        return (status, hdrs, json.dumps({"error": err_obj}, separators=(",", ":")).encode("utf-8"))

    def _json_ok(self, status: int, obj, extra_headers=None):
        hdrs = {"Content-Type": "application/json; charset=utf-8"}
        if extra_headers:
            hdrs.update(extra_headers)
        return (status, hdrs, json.dumps(obj, separators=(",", ":")).encode("utf-8"))

    def handle(self, req):
        method = req["method"]
        path = req["path"]
        headers = req["headers"]
        query = req["query"]
        body = req["body"]
        port = req["port"]
        do_obj = req.get("do", {})

        # Plain pre-authenticated download URL endpoint.
        m = re.match(r"^/dl/([^/]+)$", path)
        if m:
            if "authorization" in headers:
                with self.lock:
                    self.auth_on_plain += 1
                return self._err(401, "unauthenticated", "unexpected authorization")
            item_id = urllib.parse.unquote(m.group(1))
            if method == "GET":
                return self._handle_download(item_id, query, headers, do_obj)
            return self._err(405, "notAllowed", "method not allowed")

        # Plain pre-authenticated upload session endpoint.
        m = re.match(r"^/up/([^/]+)$", path)
        if m:
            if "authorization" in headers:
                with self.lock:
                    self.auth_on_plain += 1
                return self._err(401, "unauthenticated", "unexpected authorization")
            sid = m.group(1)
            if method == "PUT":
                return self._handle_upload_chunk(sid, headers, body, port)
            if method == "GET":
                return self._handle_upload_status(sid)
            if method == "DELETE":
                return self._handle_upload_delete(sid)
            return self._err(405, "notAllowed", "method not allowed")

        # Example 1: drive & quota, and root item.
        if method == "GET" and path == "/v1.0/me/drive":
            return self._handle_drive()
        if method == "GET" and path == "/v1.0/me/drive/root":
            return self._handle_root(port)

        # Example 2: delta enumeration.
        if method == "GET" and path == "/v1.0/me/drive/root/delta":
            return self._handle_delta(query, port, do_obj)

        # Example 5: create upload session by parent:/name:/createUploadSession.
        m = re.match(r"^/v1.0/me/drive/items/([^/:]+):/([^:]+):/createUploadSession$", path)
        if m and method == "POST":
            parent_id = urllib.parse.unquote(m.group(1))
            child_name = urllib.parse.unquote(m.group(2))
            return self._handle_create_upload_session_child(parent_id, child_name, body, port)

        # Example 5: create upload session by items/{id}/createUploadSession.
        m = re.match(r"^/v1.0/me/drive/items/([^/:]+)/createUploadSession$", path)
        if m and method == "POST":
            item_id = urllib.parse.unquote(m.group(1))
            return self._handle_create_upload_session_item(item_id, headers, body, port)

        # Example 5: 0-byte PUT content by parent:/name:/content.
        m = re.match(r"^/v1.0/me/drive/items/([^/:]+):/([^:]+):/content$", path)
        if m and method == "PUT":
            parent_id = urllib.parse.unquote(m.group(1))
            child_name = urllib.parse.unquote(m.group(2))
            return self._handle_put_content_child(parent_id, child_name, query, body, port)

        # Example 5: 0-byte PUT content by items/{id}/content.
        m = re.match(r"^/v1.0/me/drive/items/([^/:]+)/content$", path)
        if m and method == "PUT":
            item_id = urllib.parse.unquote(m.group(1))
            return self._handle_put_content_item(item_id, headers, body, port)
        if m and method == "GET":
            # Answers a redirect to the same pre-authenticated URL as downloadUrl.
            with self.lock:
                rec = self.items.get(urllib.parse.unquote(m.group(1)))
                if rec is None or rec["deleted"] or rec["kind"] != "file":
                    return self._err(404, "itemNotFound", "Item does not exist")
                return (302, {"Location": do_obj.get("location", self._download_url(rec, port))}, b"")

        # Example 3 & 6: children list or mkdir.
        m = re.match(r"^/v1.0/me/drive/items/([^/:]+)/children$", path)
        if m:
            parent_id = urllib.parse.unquote(m.group(1))
            if method == "GET":
                return self._handle_children(parent_id, query, port)
            if method == "POST":
                return self._handle_mkdir(parent_id, body, port)

        # Example 3.2: lookup child by parent:/name or parent:/name:.
        m = re.match(r"^/v1.0/me/drive/items/([^/:]+):/(.+?):?$", path)
        if m and method == "GET":
            parent_id = urllib.parse.unquote(m.group(1))
            child_name = urllib.parse.unquote(m.group(2))
            return self._handle_get_child(parent_id, child_name, port)

        # Example 3.1, 7, 8: item GET, PATCH, DELETE.
        m = re.match(r"^/v1.0/me/drive/items/([^/]+)$", path)
        if m:
            item_id = urllib.parse.unquote(m.group(1))
            if method == "GET":
                return self._handle_get_item(item_id, query, port)
            if method == "PATCH":
                return self._handle_patch(item_id, headers, body, port)
            if method == "DELETE":
                return self._handle_delete(item_id, headers)

        return None

    def _handle_drive(self):
        with self.lock:
            rem = max(0, self.quota_total - self.quota_used)
            state = "exceeded" if self.quota_used >= self.quota_total else "normal"
            out = {
                "id": self.drive_id,
                "driveType": "business" if self.business else "personal",
                "quota": {
                    "total": self.quota_total,
                    "used": self.quota_used,
                    "remaining": rem,
                    "deleted": 0,
                    "state": state,
                },
            }
        return self._json_ok(200, out)

    def _handle_root(self, port: int):
        with self.lock:
            rec = self.items[self.root_id]
            out = self._serialize_item_locked(rec, port, False)
        return self._json_ok(200, out)

    def _handle_delta(self, query, port: int, do_obj):
        token = query.get("token", [""])[0]
        top_raw = query.get("$top", [str(self.page_size)])[0]
        try:
            req_top = max(1, int(top_raw))
        except ValueError:
            return self._err(400, "invalidRequest", "bad top")

        base_delta = f"https://127.0.0.1:{port}/v1.0/me/drive/root/delta"

        with self.lock:
            eff_top = min(req_top, self.page_size)
            if token == "":
                sid = str(self.next_sess_seq)
                self.next_sess_seq += 1
                queue_ids = [self.root_id]
                for iid, rec in self.items.items():
                    if iid == self.root_id or rec["deleted"]:
                        continue
                    queue_ids.append(iid)
                self.delta_sessions[sid] = {
                    "epoch": self.mark_epoch,
                    "queue": queue_ids,
                    "synced_seq": len(self.changes),
                    "top": eff_top,
                }
                offset = 0
                sess = self.delta_sessions[sid]
            elif token.startswith("p_"):
                parts = token.split("_")
                if len(parts) != 4:
                    return self._err(400, "invalidRequest", "bad token")
                epoch = int(parts[1])
                sid = parts[2]
                offset = int(parts[3])
                if epoch != self.mark_epoch or sid not in self.delta_sessions:
                    code = str(do_obj.get("resync_code", self.resync_code))
                    return self._err(410, code, "resync required", {"Location": base_delta})
                sess = self.delta_sessions[sid]
                eff_top = sess["top"]
            elif token.startswith("d_"):
                parts = token.split("_")
                if len(parts) != 3:
                    return self._err(400, "invalidRequest", "bad delta token")
                epoch = int(parts[1])
                since_seq = int(parts[2])
                if epoch != self.mark_epoch:
                    code = str(do_obj.get("resync_code", self.resync_code))
                    return self._err(410, code, "resync required", {"Location": base_delta})
                new_changes = self.changes[since_seq:]
                if not new_changes:
                    delta_link = f"{base_delta}?token=d_{self.mark_epoch}_{len(self.changes)}"
                    return self._json_ok(200, {"value": [], "@odata.deltaLink": delta_link})
                sid = str(self.next_sess_seq)
                self.next_sess_seq += 1
                queue_ids = [c["id"] for c in new_changes]
                self.delta_sessions[sid] = {
                    "epoch": self.mark_epoch,
                    "queue": queue_ids,
                    "synced_seq": len(self.changes),
                    "top": eff_top,
                }
                offset = 0
                sess = self.delta_sessions[sid]
            else:
                return self._err(400, "invalidRequest", "unknown token")

            # Incorporates any mutations made between pages into this delta session.
            if len(self.changes) > sess["synced_seq"]:
                for ch in self.changes[sess["synced_seq"]:]:
                    sess["queue"].append(ch["id"])
                sess["synced_seq"] = len(self.changes)

            batch_ids = sess["queue"][offset : offset + eff_top]
            next_offset = offset + len(batch_ids)
            has_more = next_offset < len(sess["queue"])

            if do_obj.get("child_before_parent"):
                batch_ids = list(reversed(batch_ids))

            page_objs = []
            for iid in batch_ids:
                rec = self.items.get(iid)
                if rec is not None:
                    page_objs.append(self._serialize_item_locked(rec, port, False))

            if do_obj.get("duplicate_id") and page_objs:
                page_objs.append(dict(page_objs[0]))

            resp = {"value": page_objs}
            if has_more:
                resp["@odata.nextLink"] = f"{base_delta}?token=p_{self.mark_epoch}_{sid}_{next_offset}"
            else:
                resp["@odata.deltaLink"] = f"{base_delta}?token=d_{self.mark_epoch}_{sess['synced_seq']}"
            return self._json_ok(200, resp)

    def _handle_get_item(self, item_id: str, query, port: int):
        sel_str = ",".join(query.get("$select", []))
        include_dl = "@microsoft.graph.downloadUrl" in sel_str or not sel_str
        with self.lock:
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return self._err(404, "itemNotFound", "Item does not exist")
            out = self._serialize_item_locked(rec, port, include_dl)
        return self._json_ok(200, out)

    def _handle_get_child(self, parent_id: str, child_name: str, port: int):
        with self.lock:
            parent = self.items.get(parent_id)
            if parent is None or parent["deleted"]:
                return self._err(404, "itemNotFound", "Parent does not exist")
            rec = self._find_child_locked(parent_id, child_name)
            if rec is None:
                return self._err(404, "itemNotFound", "Item does not exist")
            out = self._serialize_item_locked(rec, port, False)
        return self._json_ok(200, out)

    def _handle_children(self, parent_id: str, query, port: int):
        top = int(query.get("$top", ["500"])[0])
        with self.lock:
            parent = self.items.get(parent_id)
            if parent is None or parent["deleted"]:
                return self._err(404, "itemNotFound", "Parent does not exist")
            children = []
            for rec in self.items.values():
                if not rec["deleted"] and rec["kind"] != "root" and rec["parent"] == parent_id:
                    children.append(self._serialize_item_locked(rec, port, False))
                    if len(children) >= top:
                        break
        return self._json_ok(200, {"value": children})

    def _handle_download(self, item_id: str, query, headers, do_obj):
        tok = query.get("token", [""])[0]
        with self.lock:
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return self._err(404, "itemNotFound", "Item does not exist")
            if tok != rec["dl_token"]:
                return self._err(self.dl_expired_status, "unauthenticated", "downloadUrl expired")
            data = rec["content"]
            etag = rec["etag"]

        if do_obj.get("force_200"):
            return (200, {"Content-Type": "application/octet-stream", "ETag": etag}, data)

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
            bad_cr = do_obj.get("bad_content_range")
            if bad_cr == "start":
                cr = f"bytes {start + 1}-{end}/{total}"
            elif bad_cr == "total":
                cr = f"bytes {start}-{end}/{total + 100}"
            elif bad_cr:
                cr = f"bytes {start}-{end}/*"
            else:
                cr = f"bytes {start}-{end}/{total}"
            return (
                206,
                {
                    "Content-Type": "application/octet-stream",
                    "Content-Range": cr,
                    "ETag": etag,
                },
                slice_data,
            )

        return (200, {"Content-Type": "application/octet-stream", "ETag": etag}, data)

    def _handle_mkdir(self, parent_id: str, body: bytes, port: int):
        try:
            data = json.loads(body.decode("utf-8")) if body else {}
        except Exception:
            return self._err(400, "invalidRequest", "bad json")
        name = str(data.get("name", ""))
        if not is_valid_onedrive_name(name):
            return self._err(400, "invalidRequest", "bad name")
        with self.lock:
            parent = self.items.get(parent_id)
            if parent is None or parent["deleted"]:
                return self._err(404, "itemNotFound", "parent missing")
            existing = self._find_child_locked(parent_id, name)
            if existing is not None:
                self.duplicate_creates += 1
                return self._err(409, "nameAlreadyExists", "name already exists")
            rec = self._put_from_dict_locked({
                "parent": parent_id,
                "name": name,
                "kind": "folder",
            })
            self.created += 1
            out = self._serialize_item_locked(rec, port, False)
        return self._json_ok(201, out)

    def _handle_create_upload_session_child(self, parent_id: str, child_name: str, body: bytes, port: int):
        try:
            data = json.loads(body.decode("utf-8")) if body else {}
        except Exception:
            return self._err(400, "invalidRequest", "bad json")
        item_cfg = data.get("item", {})
        name = str(item_cfg.get("name", child_name))
        if not is_valid_onedrive_name(name):
            return self._err(400, "invalidRequest", "bad name")
        fs_info = item_cfg.get("fileSystemInfo", {})
        fs_mod = self.now_sec
        if "lastModifiedDateTime" in fs_info:
            fs_mod = parse_rfc3339_to_epoch(str(fs_info["lastModifiedDateTime"]), self.now_sec)
        file_size = item_cfg.get("fileSize")

        with self.lock:
            if self.reject_file_time and "fileSystemInfo" in item_cfg:
                return self._err(400, "invalidRequest", "property not writable")
            parent = self.items.get(parent_id)
            if parent is None or parent["deleted"]:
                return self._err(404, "itemNotFound", "parent missing")
            if file_size is not None and self.quota_used + int(file_size) > self.quota_total:
                return self._err(507, "quotaLimitReached", "insufficient storage")
            existing = self._find_child_locked(parent_id, name)
            if existing is not None:
                return self._err(409, "nameAlreadyExists", "exists")
            sid = f"u{self.next_sess_seq}"
            self.next_sess_seq += 1
            self.sessions_opened += 1
            self.upload_sessions[sid] = {
                "mode": "create",
                "parent": parent_id,
                "name": name,
                "target_id": None,
                "if_match": None,
                "fs_modified": fs_mod,
                "buf": bytearray(),
                "total": None,
                "done": False,
            }
            dl_base = self.dl_base if self.dl_base else f"https://localhost:{port}"
            resp = {
                "uploadUrl": f"{dl_base}/up/{sid}",
                "expirationDateTime": fmt_rfc3339(time.time() + self.session_ttl),
                "nextExpectedRanges": ["0-"],
            }
        return self._json_ok(200, resp)

    def _handle_create_upload_session_item(self, item_id: str, headers, body: bytes, port: int):
        try:
            data = json.loads(body.decode("utf-8")) if body else {}
        except Exception:
            return self._err(400, "invalidRequest", "bad json")
        if_match = headers.get("if-match")
        item_cfg = data.get("item", {})
        fs_info = item_cfg.get("fileSystemInfo", {})
        fs_mod = None
        if "lastModifiedDateTime" in fs_info:
            fs_mod = parse_rfc3339_to_epoch(str(fs_info["lastModifiedDateTime"]), self.now_sec)

        with self.lock:
            if self.reject_file_time and "fileSystemInfo" in item_cfg:
                return self._err(400, "invalidRequest", "property not writable")
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return self._err(404, "itemNotFound", "missing")
            if if_match is not None and if_match != "*" and if_match != rec["etag"]:
                return self._err(412, "preconditionFailed", "etag mismatch")
            sid = f"u{self.next_sess_seq}"
            self.next_sess_seq += 1
            self.sessions_opened += 1
            self.upload_sessions[sid] = {
                "mode": "replace",
                "parent": rec["parent"],
                "name": rec["name"],
                "target_id": item_id,
                "if_match": if_match,
                "fs_modified": fs_mod if fs_mod is not None else rec["fs_modified"],
                "buf": bytearray(),
                "total": None,
                "done": False,
            }
            dl_base = self.dl_base if self.dl_base else f"https://localhost:{port}"
            resp = {
                "uploadUrl": f"{dl_base}/up/{sid}",
                "expirationDateTime": fmt_rfc3339(time.time() + self.session_ttl),
                "nextExpectedRanges": ["0-"],
            }
        return self._json_ok(200, resp)

    def _handle_upload_chunk(self, sid: str, headers, body: bytes, port: int):
        cr = headers.get("content-range", "")
        m = re.match(r"^bytes\s+(\d+)-(\d+)/(\d+)$", cr)
        if not m:
            return self._err(400, "invalidRequest", "bad Content-Range")
        start = int(m.group(1))
        end = int(m.group(2))
        total = int(m.group(3))
        if end < start or (end - start + 1) != len(body) or end >= total:
            return self._err(400, "invalidRequest", "range length mismatch")

        with self.lock:
            sess = self.upload_sessions.get(sid)
            if sess is None or sess["done"]:
                return self._err(404, "itemNotFound", "upload session not found")
            if self.echo_upload_url:
                return self._err(400, "invalidRequest", f"bad https://localhost:{port}/up/{sid} path /up/{sid}")
            if sess["total"] is not None and sess["total"] != total:
                return self._err(400, "invalidRequest", "total mismatch")
            sess["total"] = total
            cur_len = len(sess["buf"])
            if start < cur_len:
                return self._err(416, "invalidRange", "fragment already received")
            if start > cur_len:
                return self._err(416, "invalidRange", "non-sequential fragment")
            sess["buf"].extend(body)
            self.upload_bytes += len(body)
            if len(sess["buf"]) < total:
                return self._json_ok(202, {
                    "expirationDateTime": fmt_rfc3339(time.time() + self.session_ttl),
                    "nextExpectedRanges": [f"{len(sess['buf'])}-"],
                })

            final_bytes = bytes(sess["buf"])
            if self.rewrite:
                final_bytes = final_bytes + b"REWRITTEN_16BYTE"

            if sess["mode"] == "create":
                if self.quota_used + len(final_bytes) > self.quota_total:
                    return self._err(507, "quotaLimitReached", "full")
                if self._find_child_locked(sess["parent"], sess["name"]) is not None:
                    return self._err(409, "nameAlreadyExists", "exists")
                rec = self._put_from_dict_locked({
                    "parent": sess["parent"],
                    "name": sess["name"],
                    "kind": "file",
                    "content_b64": base64.b64encode(final_bytes).decode("ascii"),
                    "modified": sess["fs_modified"],
                })
                self.created += 1
                status = 201
            else:
                rec = self.items.get(sess["target_id"])
                if rec is None or rec["deleted"]:
                    return self._err(404, "itemNotFound", "missing")
                if sess["if_match"] is not None and sess["if_match"] != "*" and sess["if_match"] != rec["etag"]:
                    return self._err(412, "preconditionFailed", "etag mismatch")
                old_len = len(rec["content"])
                if self.quota_used - old_len + len(final_bytes) > self.quota_total:
                    return self._err(507, "quotaLimitReached", "full")
                self.quota_used = self.quota_used - old_len + len(final_bytes)
                rec["content"] = final_bytes
                rec["version"] += 1
                rec["etag"] = f'"{rec["id"]},{rec["version"]}"'
                rec["ctag"] = f'"c:{rec["id"]},{rec["version"]}"'
                rec["fs_modified"] = sess["fs_modified"]
                rec["modified"] = sess["fs_modified"]
                rec["dl_token"] = self._new_dl_token_locked()
                self._append_change_locked(rec["id"], False)
                status = 200

            sess["done"] = True
            out = self._serialize_item_locked(rec, port, False)
        return self._json_ok(status, out)

    def _handle_upload_status(self, sid: str):
        with self.lock:
            sess = self.upload_sessions.get(sid)
            if sess is None or sess["done"]:
                return self._err(404, "itemNotFound", "session not found")
            cur_len = len(sess["buf"])
        return self._json_ok(200, {
            "expirationDateTime": fmt_rfc3339(time.time() + self.session_ttl),
            "nextExpectedRanges": [f"{cur_len}-"],
        })

    def _handle_upload_delete(self, sid: str):
        with self.lock:
            self.upload_sessions.pop(sid, None)
        return (204, {}, b"")

    def _handle_put_content_child(self, parent_id: str, child_name: str, query, body: bytes, port: int):
        if not is_valid_onedrive_name(child_name):
            return self._err(400, "invalidRequest", "bad name")
        conflict = query.get("@microsoft.graph.conflictBehavior", ["replace"])[0]
        final_bytes = body + b"REWRITTEN_16BYTE" if self.rewrite else body
        with self.lock:
            parent = self.items.get(parent_id)
            if parent is None or parent["deleted"]:
                return self._err(404, "itemNotFound", "parent missing")
            existing = self._find_child_locked(parent_id, child_name)
            if existing is not None:
                if conflict == "fail":
                    return self._err(409, "nameAlreadyExists", "exists")
                existing["content"] = final_bytes
                existing["version"] += 1
                existing["etag"] = f'"{existing["id"]},{existing["version"]}"'
                existing["ctag"] = f'"c:{existing["id"]},{existing["version"]}"'
                self._append_change_locked(existing["id"], False)
                return self._json_ok(200, self._serialize_item_locked(existing, port, False))
            rec = self._put_from_dict_locked({
                "parent": parent_id,
                "name": child_name,
                "kind": "file",
                "content_b64": base64.b64encode(final_bytes).decode("ascii"),
            })
            self.created += 1
            return self._json_ok(201, self._serialize_item_locked(rec, port, False))

    def _handle_put_content_item(self, item_id: str, headers, body: bytes, port: int):
        if_match = headers.get("if-match")
        final_bytes = body + b"REWRITTEN_16BYTE" if self.rewrite else body
        with self.lock:
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return self._err(404, "itemNotFound", "missing")
            if if_match is not None and if_match != "*" and if_match != rec["etag"]:
                return self._err(412, "preconditionFailed", "etag mismatch")
            rec["content"] = final_bytes
            rec["version"] += 1
            rec["etag"] = f'"{rec["id"]},{rec["version"]}"'
            rec["ctag"] = f'"c:{rec["id"]},{rec["version"]}"'
            rec["dl_token"] = self._new_dl_token_locked()
            self._append_change_locked(rec["id"], False)
            return self._json_ok(200, self._serialize_item_locked(rec, port, False))

    def _handle_patch(self, item_id: str, headers, body: bytes, port: int):
        try:
            data = json.loads(body.decode("utf-8")) if body else {}
        except Exception:
            return self._err(400, "invalidRequest", "bad json")
        if_match = headers.get("if-match")
        with self.lock:
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return self._err(404, "itemNotFound", "missing")
            if if_match is not None and if_match != "*" and if_match != rec["etag"]:
                return self._err(412, "preconditionFailed", "etag mismatch")
            new_parent = rec["parent"]
            new_name = rec["name"]
            if "parentReference" in data and isinstance(data["parentReference"], dict) and "id" in data["parentReference"]:
                new_parent = str(data["parentReference"]["id"])
                p_rec = self.items.get(new_parent)
                if p_rec is None or p_rec["deleted"]:
                    return self._err(404, "itemNotFound", "parent missing")
            if "name" in data:
                new_name = str(data["name"])
                if not is_valid_onedrive_name(new_name):
                    return self._err(400, "invalidRequest", "bad name")
            if self._find_child_locked(new_parent, new_name, skip_id=item_id) is not None:
                return self._err(409, "nameAlreadyExists", "exists")
            rec["parent"] = new_parent
            rec["name"] = new_name
            if "fileSystemInfo" in data and isinstance(data["fileSystemInfo"], dict):
                lmd = data["fileSystemInfo"].get("lastModifiedDateTime")
                if lmd is not None:
                    ts = parse_rfc3339_to_epoch(str(lmd), rec["fs_modified"])
                    rec["fs_modified"] = ts
                    rec["modified"] = ts
            rec["version"] += 1
            rec["etag"] = f'"{rec["id"]},{rec["version"]}"'
            rec["ctag"] = f'"c:{rec["id"]},{rec["version"]}"'
            self._append_change_locked(rec["id"], False)
            return self._json_ok(200, self._serialize_item_locked(rec, port, False))

    def _handle_delete(self, item_id: str, headers):
        if_match = headers.get("if-match")
        with self.lock:
            rec = self.items.get(item_id)
            if rec is None or rec["deleted"]:
                return self._err(404, "itemNotFound", "missing")
            if if_match is not None and if_match != "*" and if_match != rec["etag"]:
                return self._err(412, "preconditionFailed", "etag mismatch")
            if rec["kind"] == "folder":
                for ch in self._collect_subtree_locked(item_id):
                    if ch["kind"] == "file":
                        self.quota_used = max(0, self.quota_used - len(ch["content"]))
                    ch["deleted"] = True
                    ch["version"] += 1
                    ch["etag"] = f'"{ch["id"]},{ch["version"]}"'
                    self._append_change_locked(ch["id"], True)
            if rec["kind"] == "file":
                self.quota_used = max(0, self.quota_used - len(rec["content"]))
            rec["deleted"] = True
            rec["version"] += 1
            rec["etag"] = f'"{rec["id"]},{rec["version"]}"'
            self._append_change_locked(rec["id"], True)
        return (204, {}, b"")


STORE = GraphDriveStore()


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
