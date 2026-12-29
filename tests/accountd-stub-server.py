#!/usr/bin/python3
# Local TLS stub servers for accountd OAuth and HTTPS host tests.
# Uses only the Python standard library (http.server, ssl, socket, threading)
# and binds strictly on 127.0.0.1 ephemeral ports.  No token or secret value is
# ever written to the log or stats files.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import argparse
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


class OAuthHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        # Suppress default stderr logging so no query or header leaks accidentally.
        return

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
    }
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
