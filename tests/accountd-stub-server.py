#!/usr/bin/python3
# Local TLS stub servers for accountd OAuth and HTTPS host tests.
# Uses only the Python standard library (http.server, ssl, socket, threading)
# and binds strictly on 127.0.0.1 ephemeral ports.  No token or secret value is
# ever written to the log or stats files.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import argparse
import base64
import hashlib
import http.server
import json
import os
import signal
import socket
import ssl
import sys
import threading
import time
import urllib.parse


def log_line(log_file, lock, text):
    if log_file is None:
        return
    with lock:
        with open(log_file, "a", encoding="utf-8") as handle:
            handle.write(text + "\n")
            handle.flush()


def read_mode(mode_file):
    if mode_file is None or not os.path.exists(mode_file):
        return {"mode": "ok"}
    with open(mode_file, "r", encoding="utf-8") as handle:
        return json.load(handle)


def write_stats(stats_file, lock, stats):
    if stats_file is None:
        return
    tmp = stats_file + ".new"
    with lock:
        with open(tmp, "w", encoding="utf-8") as handle:
            json.dump(stats, handle)
            handle.flush()
        os.replace(tmp, stats_file)


def make_server_context(cert_file, key_file):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(certfile=cert_file, keyfile=key_file)
    return ctx


def base64url(data):
    return base64.urlsafe_b64encode(data).decode("ascii").rstrip("=")


def id_claims(service, port, client_id, nonce, mode_cfg):
    """The claims of one sign-in's id_token; mode "id_claims" overrides, null removes."""
    now = int(time.time())
    host = f"https://127.0.0.1:{port}"
    claims = {"aud": client_id, "nonce": nonce, "iat": now, "exp": now + 3600}
    if service == "ms-work":
        tid = "72f988bf-86f1-41af-91ab-2d7cd011db47"
        claims.update(
            iss=f"{host}/{tid}/v2.0",
            tid=tid,
            oid="0a1b2c3d-0000-4000-8000-000000000001",
            preferred_username="adele@contoso.example",
            name="Adele Vance",
        )
    elif service == "ms-personal":
        tid = "9188040d-6c67-4c5b-b112-36a304b66dad"
        claims.update(
            iss=f"{host}/{tid}/v2.0",
            tid=tid,
            oid="00000000-0000-0000-1111-222233334444",
            preferred_username="taro@outlook.example",
            name="Taro",
        )
    else:
        claims.update(iss=host, sub="110169484474386276334", email="hanako@example.com", name="Hanako")
    for key, value in mode_cfg.get("id_claims", {}).items():
        if value is None:
            claims.pop(key, None)
        else:
            claims[key] = value
    return claims


def id_token(claims):
    header = {"typ": "JWT", "alg": "RS256"}
    return ".".join([
        base64url(json.dumps(header).encode("utf-8")),
        base64url(json.dumps(claims, ensure_ascii=False).encode("utf-8")),
        base64url(b"sig"),
    ])


def granted_scope(service, asked, mode_cfg):
    """The scope the token reply names, or None when it names none."""
    if "granted_scope" in mode_cfg:
        return mode_cfg["granted_scope"]
    words = asked.split()
    if service == "google":
        names = {
            "email": "https://www.googleapis.com/auth/userinfo.email",
            "profile": "https://www.googleapis.com/auth/userinfo.profile",
        }
        return " ".join(names.get(word, word) for word in words)
    plain = ("openid", "profile", "email")
    return " ".join(
        word if word in plain else "https://graph.microsoft.com/" + word
        for word in words if word != "offline_access"
    )


class OAuthHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        # Suppress default stderr logging so no query or header leaks accidentally.
        return

    def reply(self, status, headers, body):
        headers = dict(headers)
        headers["Connection"] = "close"
        self.send_response(status)
        for key, value in headers.items():
            self.send_header(key, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if body:
            self.wfile.write(body)
        self.wfile.flush()
        self.close_connection = True

    def reply_json(self, status, body_obj):
        body = json.dumps(body_obj, ensure_ascii=False).encode("utf-8")
        self.reply(status, {"Content-Type": "application/json; charset=utf-8"}, body)

    def do_GET(self):
        cfg = self.server.stub_config
        lock = self.server.stub_lock
        parts = urllib.parse.urlsplit(self.path)
        service = parts.path.split("/")[1] if parts.path.count("/") >= 2 else ""
        mode_cfg = read_mode(cfg["mode_file"])
        log_line(cfg["log_file"], lock, f"GET {parts.path}")
        if parts.path.endswith("/authorize") and service in ("ms-work", "ms-personal", "google"):
            self.authorize(service, parts.query, mode_cfg)
        elif parts.path.endswith("/me") and service in ("ms-work", "ms-personal"):
            self.profile(service, mode_cfg)
        else:
            self.reply(404, {}, b"")

    def authorize(self, service, query, mode_cfg):
        """The page of a sign-in: sends the browser back with a code or an error."""
        cfg = self.server.stub_config
        lock = self.server.stub_lock
        stats = self.server.stub_stats
        asked = {key: values[0] for key, values in urllib.parse.parse_qs(query, keep_blank_values=True).items()}
        with lock:
            stats["authorize_count"] += 1
            seen = {}
            for key, value in asked.items():
                if key in ("state", "nonce", "code_challenge"):
                    seen[key + "_len"] = len(value)
                else:
                    seen[key] = value
            stats["authorize"] = seen
        write_stats(cfg["stats_file"], lock, stats)
        required = ("client_id", "redirect_uri", "scope", "state", "nonce", "code_challenge")
        if (any(not asked.get(name) for name in required)
                or asked.get("response_type") != "code"
                or asked.get("code_challenge_method") != "S256"):
            self.reply(400, {}, b"")
            return
        how = mode_cfg.get("authorize", "ok")
        if how == "silent":
            self.reply(200, {"Content-Type": "text/html"}, b"<html>waiting</html>")
            return
        redirect = asked["redirect_uri"]
        if not urllib.parse.urlsplit(redirect).path:
            redirect += "/"
        if isinstance(how, dict):
            answer = {"error": how["error"]}
            if "description" in how:
                answer["error_description"] = how["description"]
            answer["state"] = asked["state"]
        else:
            code = "stub-code-" + asked["state"]
            with lock:
                self.server.stub_codes[code] = {
                    "client_id": asked["client_id"],
                    "redirect_uri": asked["redirect_uri"],
                    "scope": asked["scope"],
                    "nonce": asked["nonce"],
                    "challenge": asked["code_challenge"],
                    "used": False,
                }
            answer = {"code": code, "state": asked["state"]}
        self.reply(302, {"Location": redirect + "?" + urllib.parse.urlencode(answer)}, b"")

    def profile(self, service, mode_cfg):
        """Microsoft Graph's /me: the address and the name of the signed-in user."""
        cfg = self.server.stub_config
        lock = self.server.stub_lock
        stats = self.server.stub_stats
        with lock:
            stats["me_count"] += 1
        write_stats(cfg["stats_file"], lock, stats)
        if not self.headers.get("Authorization", "").startswith("Bearer stub-access-"):
            self.reply(401, {}, b"")
            return
        how = mode_cfg.get("me", "ok")
        if how == "fail":
            self.reply(500, {}, b"")
        elif how == "html":
            self.reply(200, {"Content-Type": "text/html"}, b"<html>me</html>")
        elif isinstance(how, dict):
            self.reply_json(200, how)
        elif service == "ms-work":
            self.reply_json(200, {"displayName": "Adele Vance", "mail": "adele.vance@contoso.example",
                                  "userPrincipalName": "adele@contoso.example"})
        else:
            self.reply_json(200, {"displayName": "Taro", "mail": None, "userPrincipalName": "taro@outlook.example"})

    def exchange(self, form, seq, mode_cfg, has_secret):
        """Exchanges a sign-in's code for tokens (grant_type=authorization_code)."""
        cfg = self.server.stub_config
        lock = self.server.stub_lock
        stats = self.server.stub_stats
        service = self.path.split("/")[1]

        def field(name):
            return form.get(name, [""])[0]

        with lock:
            stats["exchange_count"] += 1
            record = self.server.stub_codes.get(field("code"))
            challenge = base64url(hashlib.sha256(field("code_verifier").encode("utf-8")).digest())
            good = (record is not None and not record["used"]
                    and record["client_id"] == field("client_id")
                    and record["redirect_uri"] == field("redirect_uri")
                    and record["challenge"] == challenge)
            if good:
                record["used"] = True
        write_stats(cfg["stats_file"], lock, stats)
        if service.startswith("ms-") and has_secret:
            status, body_obj = 400, {"error": "invalid_request",
                                     "error_description": "SENSITIVE_DESC_DO_NOT_LOG secret forbidden"}
        elif not good:
            status, body_obj = 400, {"error": "invalid_grant",
                                     "error_description": "AADSTS70008: SENSITIVE_DESC_DO_NOT_LOG"}
        else:
            status = 200
            body_obj = {
                "access_token": f"stub-access-{seq}",
                "token_type": "Bearer",
                "expires_in": int(mode_cfg.get("expires_in", 3599)),
                "refresh_token": f"rt-signin-{seq}",
                "id_token": id_token(id_claims(service, self.server.server_address[1], record["client_id"],
                                               record["nonce"], mode_cfg)),
            }
            scope = granted_scope(service, record["scope"], mode_cfg)
            if scope is not None:
                body_obj["scope"] = scope
            for name in mode_cfg.get("omit", []):
                body_obj.pop(name, None)
        log_line(cfg["log_file"], lock, f"POST {self.path} seq={seq} grant=authorization_code status={status}")
        self.reply_json(status, body_obj)

    def do_POST(self):
        cfg = self.server.stub_config
        lock = self.server.stub_lock
        stats = self.server.stub_stats

        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length) if length > 0 else b""
        form = urllib.parse.parse_qs(raw.decode("utf-8", errors="replace"), keep_blank_values=True)

        scope_vals = form.get("scope", [])
        scope_str = scope_vals[0] if scope_vals else ""
        scope_words = scope_str.split()
        has_scope = len(scope_vals) > 0
        has_offline = "offline_access" in scope_words
        has_secret = "client_secret" in form and len(form["client_secret"][0]) > 0
        refresh_in = form.get("refresh_token", [""])[0]

        mode_cfg = read_mode(cfg["mode_file"])
        mode = mode_cfg.get("mode", "ok")
        delay_ms = int(mode_cfg.get("delay_ms", 0))

        with lock:
            stats["count"] += 1
            seq = stats["count"]
            stats["last_path"] = self.path
            stats["has_scope"] = has_scope
            stats["has_offline_access"] = has_offline
            stats["has_client_secret"] = has_secret
            stats["offline_word_count"] = scope_words.count("offline_access")
            stats["seen_rt_len"] = len(refresh_in)
            stats["seen_rt_tag"] = "rotated" if refresh_in.startswith("rt-rotated-") else "initial"
        write_stats(cfg["stats_file"], lock, stats)

        if delay_ms > 0:
            time.sleep(delay_ms / 1000.0)

        if form.get("grant_type", [""])[0] == "authorization_code" and mode == "ok":
            self.exchange(form, seq, mode_cfg, has_secret)
            return

        status = 200
        headers = {"Content-Type": "application/json; charset=utf-8", "Connection": "close"}
        body_obj = None
        raw_body = None

        # Enforce provider rules: Microsoft must not send client_secret; Google must not send scope.
        is_ms = self.path.startswith("/ms-")
        is_google = self.path.startswith("/google/")

        if mode == "ok" or mode == "no_refresh" or mode == "slow_ok":
            if is_ms and has_secret:
                status = 400
                body_obj = {"error": "invalid_request", "error_description": "SENSITIVE_DESC_DO_NOT_LOG secret forbidden"}
            elif is_google and has_scope:
                status = 400
                body_obj = {"error": "invalid_request", "error_description": "SENSITIVE_DESC_DO_NOT_LOG scope forbidden"}
            else:
                body_obj = {
                    "access_token": f"stub-access-{seq}",
                    "token_type": "Bearer",
                    "expires_in": int(mode_cfg.get("expires_in", 3600)),
                }
                if is_ms:
                    # Microsoft returns a rotated refresh token ONLY when offline_access was requested.
                    if has_offline and mode != "no_refresh":
                        with lock:
                            stats["issued_refresh_seq"] += 1
                            rseq = stats["issued_refresh_seq"]
                        write_stats(cfg["stats_file"], lock, stats)
                        body_obj["refresh_token"] = f"rt-rotated-{rseq}"
                elif is_google:
                    if mode != "no_refresh" and mode_cfg.get("rotate_refresh", False):
                        with lock:
                            stats["issued_refresh_seq"] += 1
                            rseq = stats["issued_refresh_seq"]
                        write_stats(cfg["stats_file"], lock, stats)
                        body_obj["refresh_token"] = f"rt-rotated-{rseq}"
        elif mode == "429":
            status = 429
            if "retry_after" in mode_cfg:
                headers["Retry-After"] = str(mode_cfg["retry_after"])
            body_obj = {"error": "temporarily_unavailable", "error_description": "SENSITIVE_DESC_DO_NOT_LOG rate limit"}
        elif mode == "503":
            status = 503
            if "retry_after" in mode_cfg:
                headers["Retry-After"] = str(mode_cfg["retry_after"])
            body_obj = {"error": "server_error", "error_description": "SENSITIVE_DESC_DO_NOT_LOG busy"}
        elif mode == "invalid_grant":
            status = 400
            body_obj = {
                "error": "invalid_grant",
                "error_description": "AADSTS50173: SENSITIVE_DESC_DO_NOT_LOG token revoked",
            }
            if "claims" in mode_cfg:
                body_obj["claims"] = mode_cfg["claims"]
        elif mode == "interaction_required":
            status = 400
            body_obj = {
                "error": "interaction_required",
                "error_description": "AADSTS50076: SENSITIVE_DESC_DO_NOT_LOG mfa required",
            }
            if "claims" in mode_cfg:
                body_obj["claims"] = mode_cfg["claims"]
        elif mode == "login_required":
            status = 400
            body_obj = {"error": "login_required", "error_description": "SENSITIVE_DESC_DO_NOT_LOG"}
        elif mode == "consent_required":
            status = 400
            body_obj = {"error": "consent_required", "error_description": "SENSITIVE_DESC_DO_NOT_LOG"}
        elif mode == "invalid_client":
            status = 400
            body_obj = {"error": "invalid_client", "error_description": "AADSTS700016: SENSITIVE_DESC_DO_NOT_LOG"}
        elif mode == "temporarily_unavailable":
            status = 400
            if "retry_after" in mode_cfg:
                headers["Retry-After"] = str(mode_cfg["retry_after"])
            body_obj = {"error": "temporarily_unavailable", "error_description": "SENSITIVE_DESC_DO_NOT_LOG"}
        elif mode == "server_error":
            status = 400
            body_obj = {"error": "server_error", "error_description": "SENSITIVE_DESC_DO_NOT_LOG"}
        elif mode == "redirect":
            status = 302
            headers["Location"] = "https://127.0.0.1/elsewhere"
            raw_body = b""
        elif mode == "bad_json":
            status = 200
            raw_body = b"{not json"
        elif mode == "non_json_200":
            status = 200
            headers["Content-Type"] = "text/html"
            raw_body = b"<html>ok</html>"
        elif mode == "drop":
            log_line(cfg["log_file"], lock, f"POST {self.path} mode=drop seq={seq}")
            self.close_connection = True
            return
        else:
            status = 400
            body_obj = {"error": mode, "error_description": "SENSITIVE_DESC_DO_NOT_LOG"}

        if raw_body is None:
            raw_body = json.dumps(body_obj).encode("utf-8") if body_obj is not None else b""

        log_line(
            cfg["log_file"],
            lock,
            f"POST {self.path} seq={seq} mode={mode} status={status} offline={int(has_offline)} secret={int(has_secret)}",
        )

        self.send_response(status)
        for key, value in headers.items():
            self.send_header(key, value)
        self.send_header("Content-Length", str(len(raw_body)))
        self.end_headers()
        if raw_body:
            self.wfile.write(raw_body)
        self.wfile.flush()
        self.close_connection = True


def build_raw_response(path):
    """Returns (payload_bytes, one_byte_at_a_time, close_cleanly) for raw HTTPS framing tests."""
    if path == "/hdr-32k-ok":
        body = b'{"access_token":"tok-hdr-ok","token_type":"Bearer"}'
        prefix = f"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {len(body)}\r\nX-Pad: ".encode("ascii")
        # Total header block including final "\r\n\r\n" == 32768 bytes exactly.
        pad_len = 32768 - len(prefix) - 4
        return (prefix + (b"a" * pad_len) + b"\r\n\r\n" + body, False, True)
    if path == "/hdr-32k-over":
        body = b'{"access_token":"tok-hdr-over","token_type":"Bearer"}'
        prefix = f"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {len(body)}\r\nX-Pad: ".encode("ascii")
        pad_len = 32769 - len(prefix) - 4
        return (prefix + (b"a" * pad_len) + b"\r\n\r\n" + body, False, True)
    if path == "/body-256k-ok":
        # Exact 256 KiB (262144 bytes) valid JSON body.
        head = b'{"access_token":"tok-256k","token_type":"Bearer","pad":"'
        tail = b'"}'
        body = head + (b"b" * (262144 - len(head) - len(tail))) + tail
        resp = f"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {len(body)}\r\n\r\n".encode("ascii") + body
        return (resp, False, True)
    if path == "/body-256k-over":
        body = b"x" * 262145
        resp = f"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {len(body)}\r\n\r\n".encode("ascii") + body
        return (resp, False, True)
    if path == "/dup-cl":
        return (b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nContent-Length: 2\r\n\r\n{}", False, True)
    if path == "/cl-and-chunked":
        return (b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n0\r\n\r\n", False, True)
    if path == "/bad-cl":
        return (b"HTTP/1.1 200 OK\r\nContent-Length: 12abc\r\n\r\n{}", False, True)
    if path == "/extra-after-cl":
        body = b'{"access_token":"tok-extra","token_type":"Bearer"}'
        resp = f"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {len(body)}\r\n\r\n".encode("ascii") + body + b"GARBAGE_AFTER_BODY"
        return (resp, False, True)
    if path == "/chunked-ok":
        p1 = b'{"access_token":'
        p2 = b'"tok-chunked",'
        p3 = b'"token_type":"bearer","expires_in":120}'
        chunks = (
            f"{len(p1):x};ext=1\r\n".encode("ascii") + p1 + b"\r\n"
            + f"{len(p2):X}\r\n".encode("ascii") + p2 + b"\r\n"
            + f"{len(p3):x}\r\n".encode("ascii") + p3 + b"\r\n"
            + b"0\r\nX-Trailer: ignored\r\n\r\nTRAILING_IGNORED"
        )
        resp = b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n" + chunks
        return (resp, False, True)
    if path == "/chunked-bad-size":
        return (b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nZZZ\r\nabc\r\n0\r\n\r\n", False, True)
    if path == "/chunked-bad-crlf":
        return (b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n{}XX0\r\n\r\n", False, True)
    if path == "/chunked-over-256k":
        chunk = b"a" * 131073
        chunks = f"{len(chunk):x}\r\n".encode("ascii") + chunk + b"\r\n" + f"{len(chunk):x}\r\n".encode("ascii") + chunk + b"\r\n0\r\n\r\n"
        return (b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n" + chunks, False, True)
    if path == "/trunc-hdr":
        return (b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n", False, False)
    if path == "/trunc-cl":
        return (b'HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n{"access_token":"cut', False, False)
    if path == "/trunc-chunked":
        return (b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n10\r\nshort", False, False)
    if path == "/one-byte-cl":
        body = b'{"access_token":"tok-one-byte","token_type":"Bearer","expires_in":900}'
        resp = f"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {len(body)}\r\n\r\n".encode("ascii") + body
        return (resp, True, True)
    if path == "/one-byte-chunked":
        body = b'{"access_token":"tok-1b-chk","token_type":"Bearer"}'
        resp = (
            b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n"
            + f"{len(body):x}\r\n".encode("ascii") + body + b"\r\n0\r\n\r\n"
        )
        return (resp, True, True)
    if path == "/redirect-302":
        return (b"HTTP/1.1 302 Found\r\nLocation: https://127.0.0.1/other\r\nContent-Length: 0\r\n\r\n", False, True)
    if path == "/retry-after-429":
        body = b'{"error":"temporarily_unavailable"}'
        resp = f"HTTP/1.1 429 Too Many Requests\r\nContent-Type: application/json\r\nRetry-After: 42\r\nContent-Length: {len(body)}\r\n\r\n".encode("ascii") + body
        return (resp, False, True)
    return (b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2\r\n\r\n{}", False, True)


def handle_raw_client(conn, ctx, log_file, lock):
    tls_conn = None
    try:
        conn.settimeout(5.0)
        tls_conn = ctx.wrap_socket(conn, server_side=True)
        buf = b""
        while b"\r\n\r\n" not in buf and len(buf) < 65536:
            chunk = tls_conn.recv(4096)
            if not chunk:
                break
            buf += chunk
        first_line = buf.split(b"\r\n", 1)[0].decode("ascii", errors="replace")
        parts = first_line.split(" ")
        path = parts[1] if len(parts) >= 2 else "/"
        log_line(log_file, lock, f"RAW {path}")

        payload, one_byte, clean_close = build_raw_response(path)
        if one_byte:
            for index in range(len(payload)):
                tls_conn.sendall(payload[index : index + 1])
        else:
            tls_conn.sendall(payload)
        if clean_close:
            try:
                tls_conn.unwrap()
            except OSError:
                pass
    except OSError:
        pass
    finally:
        if tls_conn is not None:
            try:
                tls_conn.close()
            except OSError:
                pass
        else:
            try:
                conn.close()
            except OSError:
                pass


def run_raw_server(cert_file, key_file, port_file, log_file):
    ctx = make_server_context(cert_file, key_file)
    lock = threading.Lock()
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("127.0.0.1", 0))
    sock.listen(32)
    port = sock.getsockname()[1]
    with open(port_file, "w", encoding="utf-8") as handle:
        handle.write(f"{port}\n")
    stop_event = threading.Event()

    def on_term(_sig, _frame):
        stop_event.set()
        try:
            sock.close()
        except OSError:
            pass

    signal.signal(signal.SIGTERM, on_term)
    signal.signal(signal.SIGINT, on_term)

    while not stop_event.is_set():
        try:
            conn, _addr = sock.accept()
        except OSError:
            break
        worker = threading.Thread(target=handle_raw_client, args=(conn, ctx, log_file, lock), daemon=True)
        worker.start()


def run_oauth_server(cert_file, key_file, port_file, mode_file, stats_file, log_file):
    ctx = make_server_context(cert_file, key_file)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), OAuthHandler)
    server.socket = ctx.wrap_socket(server.socket, server_side=True)
    server.stub_config = {
        "mode_file": mode_file,
        "stats_file": stats_file,
        "log_file": log_file,
    }
    server.stub_lock = threading.Lock()
    server.stub_stats = {
        "count": 0,
        "last_path": "",
        "has_scope": False,
        "has_offline_access": False,
        "has_client_secret": False,
        "offline_word_count": 0,
        "issued_refresh_seq": 0,
        "seen_rt_len": 0,
        "seen_rt_tag": "",
        "authorize_count": 0,
        "exchange_count": 0,
        "me_count": 0,
        "authorize": {},
    }
    server.stub_codes = {}
    write_stats(stats_file, server.stub_lock, server.stub_stats)

    port = server.server_address[1]
    with open(port_file, "w", encoding="utf-8") as handle:
        handle.write(f"{port}\n")

    def on_term(_sig, _frame):
        threading.Thread(target=server.shutdown, daemon=True).start()

    signal.signal(signal.SIGTERM, on_term)
    signal.signal(signal.SIGINT, on_term)
    server.serve_forever()
    server.server_close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--port-file", required=True)
    parser.add_argument("--mode-file", default=None)
    parser.add_argument("--stats-file", default=None)
    parser.add_argument("--log-file", default=None)
    parser.add_argument("--raw", action="store_true")
    args = parser.parse_args()

    if args.raw:
        run_raw_server(args.cert, args.key, args.port_file, args.log_file)
    else:
        run_oauth_server(args.cert, args.key, args.port_file, args.mode_file, args.stats_file, args.log_file)


if __name__ == "__main__":
    main()
