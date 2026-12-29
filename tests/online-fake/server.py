#!/usr/bin/python3
# Local TLS/HTTP fake service framework for libonline host tests.
# Binds strictly on 127.0.0.1 ephemeral ports (TLS 1.2+ for service traffic,
# plain HTTP for local test control).  Tokens, request bodies, query strings
# and user addresses are never recorded in stats or logs.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import argparse
import base64
import importlib.util
import json
import os
import re
import signal
import socket
import ssl
import threading
import time
import urllib.parse


def atomic_write_text(path, text):
    tmp = f"{path}.tmp.{os.getpid()}"
    with open(tmp, "w", encoding="utf-8") as handle:
        handle.write(text)
        handle.flush()
    os.replace(tmp, path)


def load_module(script_dir, name):
    mod_path = os.path.join(script_dir, f"{name}.py")
    spec = importlib.util.spec_from_file_location(f"online_fake_{name}", mod_path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load module {name} from {mod_path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def recv_exact(sock, count):
    chunks = []
    remaining = count
    while remaining > 0:
        data = sock.recv(min(remaining, 65536))
        if not data:
            return None
        chunks.append(data)
        remaining -= len(data)
    return b"".join(chunks)


def read_chunked_body(sock, rest):
    buf = rest
    parts = []
    while True:
        while b"\r\n" not in buf:
            if len(buf) > 1024 * 1024:
                return None, b""
            chunk = sock.recv(16384)
            if not chunk:
                return None, b""
            buf += chunk
        line_end = buf.index(b"\r\n")
        size_line = buf[:line_end].decode("ascii", errors="replace").split(";", 1)[0].strip()
        buf = buf[line_end + 2 :]
        try:
            size = int(size_line, 16)
        except ValueError:
            return None, b""
        if size == 0:
            while b"\r\n\r\n" not in buf and not buf.startswith(b"\r\n"):
                chunk = sock.recv(4096)
                if not chunk:
                    return None, b""
                buf += chunk
            if buf.startswith(b"\r\n"):
                buf = buf[2:]
            else:
                end_idx = buf.index(b"\r\n\r\n")
                buf = buf[end_idx + 4 :]
            return b"".join(parts), buf
        while len(buf) < size + 2:
            chunk = sock.recv(max(16384, size + 2 - len(buf)))
            if not chunk:
                return None, b""
            buf += chunk
        parts.append(buf[:size])
        buf = buf[size + 2 :]


def read_http_request(sock, buf):
    while b"\r\n\r\n" not in buf:
        if len(buf) > 131072:
            return None, b""
        chunk = sock.recv(16384)
        if not chunk:
            return None, b""
        buf += chunk
    head_end = buf.index(b"\r\n\r\n")
    head_raw = buf[:head_end]
    rest = buf[head_end + 4 :]

    lines = head_raw.split(b"\r\n")
    if not lines:
        return None, b""
    req_parts = lines[0].decode("ascii", errors="replace").split(" ")
    if len(req_parts) < 2:
        return None, b""
    method = req_parts[0]
    target = req_parts[1]

    headers = {}
    for line in lines[1:]:
        if b":" not in line:
            continue
        name, val = line.split(b":", 1)
        headers[name.decode("ascii", errors="replace").strip().lower()] = val.decode("latin-1").strip()

    body = b""
    te = headers.get("transfer-encoding", "").lower()
    if "chunked" in te:
        body, rest = read_chunked_body(sock, rest)
        if body is None:
            return None, b""
    elif "content-length" in headers:
        try:
            content_len = int(headers["content-length"])
        except ValueError:
            return None, b""
        if content_len < 0 or content_len > 32 * 1024 * 1024:
            return None, b""
        if content_len > 0:
            if len(rest) >= content_len:
                body = rest[:content_len]
                rest = rest[content_len:]
            else:
                more = recv_exact(sock, content_len - len(rest))
                if more is None:
                    return None, b""
                body = rest + more
                rest = b""

    return (method, target, headers, body), rest


def status_phrase(code):
    phrases = {
        200: "OK",
        201: "Created",
        204: "No Content",
        206: "Partial Content",
        207: "Multi-Status",
        304: "Not Modified",
        400: "Bad Request",
        401: "Unauthorized",
        403: "Forbidden",
        404: "Not Found",
        408: "Request Timeout",
        409: "Conflict",
        410: "Gone",
        412: "Precondition Failed",
        416: "Range Not Satisfiable",
        422: "Unprocessable Entity",
        423: "Locked",
        425: "Too Early",
        429: "Too Many Requests",
        500: "Internal Server Error",
        502: "Bad Gateway",
        503: "Service Unavailable",
        507: "Insufficient Storage",
        509: "Bandwidth Limit Exceeded",
    }
    return phrases.get(code, "Status")


def send_http_response(sock, status, headers_dict, body_bytes, keep_alive=True):
    lines = [f"HTTP/1.1 {status} {status_phrase(status)}"]
    hdrs = dict(headers_dict) if headers_dict else {}
    has_cl = any(k.lower() == "content-length" for k in hdrs)
    if not has_cl and status != 204 and status != 304:
        hdrs["Content-Length"] = str(len(body_bytes))
    if not keep_alive:
        hdrs["Connection"] = "close"
    for k, v in hdrs.items():
        lines.append(f"{k}: {v}")
    head = ("\r\n".join(lines) + "\r\n\r\n").encode("ascii")
    if status == 204 or status == 304:
        sock.sendall(head)
    else:
        sock.sendall(head + body_bytes)


class ServerState:
    def __init__(self, modules, log_file, stop_event):
        self.modules = modules
        self.log_file = log_file
        self.stop_event = stop_event
        self.lock = threading.Lock()
        self.service_port = 0
        self.rules = []
        self.valid_tokens = None
        self.reject_tokens = set()
        self.basic_users = {}
        self.plain_patterns = []
        self.require_auth = True

        self.active_concurrent = 0
        self.max_concurrent = 0
        self.total_requests = 0
        self.counts = {}
        self.timestamps_ms = []
        self.basic_kinds = []
        self.auth_failures = 0

    def log_line(self, text):
        if not self.log_file:
            return
        with self.lock:
            with open(self.log_file, "a", encoding="utf-8") as handle:
                handle.write(text + "\n")
                handle.flush()

    def reset_stats(self):
        with self.lock:
            self.active_concurrent = 0
            self.max_concurrent = 0
            self.total_requests = 0
            self.counts = {}
            self.timestamps_ms = []
            self.basic_kinds = []
            self.auth_failures = 0
            for r in self.rules:
                r["matched"] = 0

    def set_plan(self, rules_raw):
        compiled = []
        for entry in rules_raw:
            when = entry.get("when", entry)
            method = when.get("method", ".*")
            path_re = when.get("path", ".*")
            from_idx = int(when.get("from", 1))
            count = when.get("count", 1)
            count_val = -1 if count is None else int(count)
            do_obj = dict(entry.get("do", {}))
            compiled.append({
                "method_re": re.compile(f"^{method}$") if method else re.compile(".*"),
                "path_re": re.compile(path_re),
                "from": from_idx,
                "count": count_val,
                "matched": 0,
                "do": do_obj,
            })
        with self.lock:
            self.rules = compiled

    def match_rule(self, method, path_only):
        chosen = None
        with self.lock:
            for rule in self.rules:
                if not rule["method_re"].search(method):
                    continue
                if not rule["path_re"].search(path_only):
                    continue
                rule["matched"] += 1
                if chosen is not None:
                    continue
                idx = rule["matched"]
                if idx < rule["from"]:
                    continue
                if rule["count"] >= 0 and idx >= rule["from"] + rule["count"]:
                    continue
                chosen = dict(rule["do"])
        return chosen

    def set_tokens(self, cfg):
        with self.lock:
            if "valid" in cfg:
                self.valid_tokens = set(cfg["valid"]) if cfg["valid"] is not None else None
            if "reject" in cfg:
                self.reject_tokens = set(cfg["reject"])
            if "basic_users" in cfg:
                self.basic_users = dict(cfg["basic_users"])
            if "plain_paths" in cfg:
                self.plain_patterns = [re.compile(p) for p in cfg["plain_paths"]]
            if "require_auth" in cfg:
                self.require_auth = bool(cfg["require_auth"])

    def check_auth(self, path_only, headers):
        auth = headers.get("authorization", "")
        with self.lock:
            is_plain = any(pat.search(path_only) for pat in self.plain_patterns)
            if is_plain and not auth:
                return True
            if not auth:
                if self.require_auth or self.valid_tokens is not None:
                    self.auth_failures += 1
                    return False
                return True

            if auth.lower().startswith("bearer "):
                tok = auth[7:].strip()
                if tok in self.reject_tokens:
                    self.auth_failures += 1
                    return False
                if self.valid_tokens is not None and tok not in self.valid_tokens:
                    self.auth_failures += 1
                    return False
                return True

            if auth.lower().startswith("basic "):
                b64_part = auth[6:].strip()
                try:
                    decoded = base64.b64decode(b64_part, validate=True).decode("utf-8")
                except Exception:
                    self.auth_failures += 1
                    return False
                if ":" not in decoded:
                    self.auth_failures += 1
                    return False
                user, secret = decoded.split(":", 1)
                kind = self.basic_users.get(user)
                if kind is not None:
                    self.basic_kinds.append(kind)
                if secret in self.reject_tokens:
                    self.auth_failures += 1
                    return False
                if self.valid_tokens is not None and secret not in self.valid_tokens:
                    self.auth_failures += 1
                    return False
                return True

            self.auth_failures += 1
            return False


def host_header_allowed(host_val, expected_port):
    if not host_val:
        return False
    low = host_val.strip().lower()
    allowed = {
        f"127.0.0.1:{expected_port}",
        f"localhost:{expected_port}",
        "127.0.0.1",
        "localhost",
    }
    return low in allowed


def build_error_reply(do_obj):
    status = int(do_obj.get("status", 400))
    reason = str(do_obj.get("reason", ""))
    message = str(do_obj.get("message", ""))
    shape = str(do_obj.get("error_shape", "graph"))
    headers = {}
    if "retry_after" in do_obj:
        headers["Retry-After"] = str(do_obj["retry_after"])
    if "request_id" in do_obj:
        headers["X-Request-Id"] = str(do_obj["request_id"])

    if shape == "xml":
        headers["Content-Type"] = "application/xml; charset=utf-8"
        tag = reason if reason else "error"
        body = f'<?xml version="1.0" encoding="utf-8"?><D:error xmlns:D="DAV:"><D:{tag}/></D:error>'.encode("utf-8")
        return status, headers, body

    headers["Content-Type"] = "application/json; charset=utf-8"
    if shape == "google":
        err_entry = {"reason": reason}
        if message:
            err_entry["message"] = message
        payload = {"error": {"code": status, "status": reason, "message": message, "errors": [err_entry]}}
    elif shape == "inner":
        payload = {"error": {"code": "generalException", "message": message, "innerError": {"code": reason}}}
    elif shape == "string":
        payload = {"error": reason, "message": message}
    else:
        payload = {"error": {"code": reason, "message": message}}
    body = json.dumps(payload, separators=(",", ":")).encode("utf-8")
    return status, headers, body


def handle_service_client(raw_sock, ctx, state):
    tls_conn = None
    try:
        raw_sock.settimeout(30.0)
        tls_conn = ctx.wrap_socket(raw_sock, server_side=True)
        buf = b""
        while not state.stop_event.is_set():
            req, buf = read_http_request(tls_conn, buf)
            if req is None:
                break
            method, target, headers, body = req
            parsed = urllib.parse.urlsplit(target)
            path_only = parsed.path or "/"

            if not host_header_allowed(headers.get("host", ""), state.service_port):
                send_http_response(tls_conn, 400, {"Content-Type": "text/plain"}, b"bad host", keep_alive=False)
                break

            now_ms = int(time.monotonic() * 1000)
            key = f"{method} {path_only}"
            with state.lock:
                state.active_concurrent += 1
                if state.active_concurrent > state.max_concurrent:
                    state.max_concurrent = state.active_concurrent
                state.total_requests += 1
                state.counts[key] = state.counts.get(key, 0) + 1
                state.timestamps_ms.append({"t_ms": now_ms, "method": method, "path": path_only})

            try:
                if not state.check_auth(path_only, headers):
                    state.log_line(f"{method} {path_only} 401")
                    send_http_response(
                        tls_conn,
                        401,
                        {"Content-Type": "application/json"},
                        b'{"error":{"code":"unauthenticated","message":"unauthorized"}}',
                        keep_alive=True,
                    )
                    continue

                do_obj = state.match_rule(method, path_only)
                if do_obj and "delay_ms" in do_obj:
                    delay_left = float(do_obj["delay_ms"]) / 1000.0
                    while delay_left > 0.0 and not state.stop_event.is_set():
                        step = min(delay_left, 0.05)
                        time.sleep(step)
                        delay_left -= step

                if do_obj and do_obj.get("cut_before"):
                    state.log_line(f"{method} {path_only} cut_before")
                    break

                if do_obj and do_obj.get("expire_mark"):
                    for mod in state.modules:
                        if hasattr(mod, "change"):
                            mod.change({"op": "expire_marks"})

                mod_req = {
                    "method": method,
                    "path": path_only,
                    "query": urllib.parse.parse_qs(parsed.query, keep_blank_values=True),
                    "raw_query": parsed.query,
                    "headers": headers,
                    "body": body,
                    "port": state.service_port,
                    "do": do_obj or {},
                }

                if do_obj and do_obj.get("cut_after"):
                    for mod in state.modules:
                        res = mod.handle(mod_req)
                        if res is not None:
                            break
                    state.log_line(f"{method} {path_only} cut_after")
                    break

                if do_obj and do_obj.get("cut_body"):
                    st = int(do_obj.get("status", 200))
                    partial = (
                        f"HTTP/1.1 {st} {status_phrase(st)}\r\n"
                        f"Content-Type: application/json\r\n"
                        f"Content-Length: 4096\r\n\r\n"
                        f"{{\"partial\":true"
                    ).encode("ascii")
                    tls_conn.sendall(partial)
                    state.log_line(f"{method} {path_only} cut_body")
                    break

                if do_obj and do_obj.get("bad_json"):
                    st = int(do_obj.get("status", 200))
                    state.log_line(f"{method} {path_only} {st}")
                    send_http_response(tls_conn, st, {"Content-Type": "application/json"}, b"{not-valid-json")
                    continue

                if do_obj and do_obj.get("wrong_host_next"):
                    bad_url = str(do_obj.get("wrong_host_url", "https://wrong.example/v1/items/changes?mark=99"))
                    payload = json.dumps({"items": [], "next": bad_url}, separators=(",", ":")).encode("utf-8")
                    state.log_line(f"{method} {path_only} 200")
                    send_http_response(tls_conn, 200, {"Content-Type": "application/json"}, payload)
                    continue

                if do_obj and ("status" in do_obj or "reason" in do_obj):
                    st, hdrs, err_body = build_error_reply(do_obj)
                    state.log_line(f"{method} {path_only} {st}")
                    send_http_response(tls_conn, st, hdrs, err_body)
                    continue

                handled = None
                for mod in state.modules:
                    handled = mod.handle(mod_req)
                    if handled is not None:
                        break
                if handled is None:
                    handled = (404, {"Content-Type": "application/json"}, b'{"error":{"code":"notFound","message":"not found"}}')
                st, hdrs, resp_body = handled
                state.log_line(f"{method} {path_only} {st}")
                send_http_response(tls_conn, st, hdrs, resp_body)
                if headers.get("connection", "").lower() == "close":
                    break
            finally:
                with state.lock:
                    state.active_concurrent -= 1
    except (OSError, ssl.SSLError, EOFError):
        pass
    finally:
        if tls_conn is not None:
            try:
                tls_conn.close()
            except OSError:
                pass
        else:
            try:
                raw_sock.close()
            except OSError:
                pass


def handle_control_client(conn, state):
    try:
        conn.settimeout(10.0)
        buf = b""
        while not state.stop_event.is_set():
            req, buf = read_http_request(conn, buf)
            if req is None:
                break
            method, target, headers, body = req
            path_only = urllib.parse.urlsplit(target).path or "/"
            ka = headers.get("connection", "").lower() != "close"

            if method == "POST" and path_only == "/plan":
                data = json.loads(body.decode("utf-8")) if body else []
                rules = data["rules"] if isinstance(data, dict) and "rules" in data else data
                state.set_plan(rules)
                send_http_response(conn, 200, {"Content-Type": "application/json"}, b'{"ok":true}', keep_alive=ka)
            elif method == "POST" and path_only == "/tokens":
                data = json.loads(body.decode("utf-8")) if body else {}
                state.set_tokens(data)
                send_http_response(conn, 200, {"Content-Type": "application/json"}, b'{"ok":true}', keep_alive=ka)
            elif method == "POST" and path_only == "/change":
                data = json.loads(body.decode("utf-8")) if body else {}
                for mod in state.modules:
                    if hasattr(mod, "change"):
                        mod.change(data)
                send_http_response(conn, 200, {"Content-Type": "application/json"}, b'{"ok":true}', keep_alive=ka)
            elif method == "POST" and path_only == "/reset":
                state.reset_stats()
                send_http_response(conn, 200, {"Content-Type": "application/json"}, b'{"ok":true}', keep_alive=ka)
            elif method == "GET" and path_only == "/stats":
                created = 0
                dup_creates = 0
                for mod in state.modules:
                    if hasattr(mod, "get_stats"):
                        ms = mod.get_stats()
                        created += int(ms.get("created", 0))
                        dup_creates += int(ms.get("duplicate_creates", 0))
                with state.lock:
                    snapshot = {
                        "counts": dict(state.counts),
                        "total_requests": state.total_requests,
                        "max_concurrent": state.max_concurrent,
                        "timestamps_ms": list(state.timestamps_ms),
                        "created": created,
                        "duplicate_creates": dup_creates,
                        "basic_kinds": list(state.basic_kinds),
                        "auth_failures": state.auth_failures,
                    }
                payload = json.dumps(snapshot, separators=(",", ":")).encode("utf-8")
                send_http_response(conn, 200, {"Content-Type": "application/json"}, payload, keep_alive=ka)
            elif method == "GET" and path_only == "/data":
                merged = {}
                for mod in state.modules:
                    if hasattr(mod, "get_data"):
                        merged.update(mod.get_data())
                payload = json.dumps(merged, separators=(",", ":")).encode("utf-8")
                send_http_response(conn, 200, {"Content-Type": "application/json"}, payload, keep_alive=ka)
            else:
                send_http_response(conn, 404, {"Content-Type": "application/json"}, b'{"error":"not_found"}', keep_alive=ka)
            if not ka:
                break
    except (OSError, json.JSONDecodeError, ValueError):
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass


def accept_loop(listener, handler, *args):
    while True:
        try:
            sock, _ = listener.accept()
        except OSError:
            break
        t = threading.Thread(target=handler, args=(sock, *args), daemon=True)
        t.start()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--port-file", required=True)
    parser.add_argument("--control-file", required=True)
    parser.add_argument("--module", action="append", required=True)
    parser.add_argument("--data", default=None)
    parser.add_argument("--log-file", default=None)
    args = parser.parse_args()

    script_dir = os.path.dirname(os.path.abspath(__file__))
    mod_names = []
    for entry in args.module:
        for part in entry.split(","):
            part = part.strip()
            if part:
                mod_names.append(part)

    init_data = {}
    if args.data and os.path.exists(args.data):
        with open(args.data, "r", encoding="utf-8") as handle:
            init_data = json.load(handle)

    modules = []
    for name in mod_names:
        mod = load_module(script_dir, name)
        if hasattr(mod, "init"):
            mod.init(init_data)
        modules.append(mod)

    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(certfile=args.cert, keyfile=args.key)

    stop_event = threading.Event()
    state = ServerState(modules, args.log_file, stop_event)

    svc_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    svc_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    svc_sock.bind(("127.0.0.1", 0))
    svc_sock.listen(64)
    state.service_port = svc_sock.getsockname()[1]

    ctrl_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    ctrl_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ctrl_sock.bind(("127.0.0.1", 0))
    ctrl_sock.listen(16)
    ctrl_port = ctrl_sock.getsockname()[1]

    atomic_write_text(args.port_file, f"{state.service_port}\n")
    atomic_write_text(args.control_file, f"{ctrl_port}\n")

    def on_term(_signum, _frame):
        stop_event.set()
        try:
            svc_sock.close()
        except OSError:
            pass
        try:
            ctrl_sock.close()
        except OSError:
            pass

    signal.signal(signal.SIGTERM, on_term)
    signal.signal(signal.SIGINT, on_term)

    t_svc = threading.Thread(target=accept_loop, args=(svc_sock, handle_service_client, ctx, state), daemon=True)
    t_ctrl = threading.Thread(target=accept_loop, args=(ctrl_sock, handle_control_client, state), daemon=True)
    t_svc.start()
    t_ctrl.start()

    while not stop_event.is_set():
        stop_event.wait(0.2)


if __name__ == "__main__":
    main()
