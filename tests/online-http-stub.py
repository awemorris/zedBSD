#!/usr/bin/python3
# Local TLS stub server for libonline HTTPS client host tests.
# Binds strictly on 127.0.0.1 ephemeral ports and selects test scenarios by
# request path.  Credentials and Authorization header values are never logged
# or echoed back.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import argparse
import email.utils
import json
import signal
import socket
import ssl
import threading
import time
import warnings


STREAM_BLOCK_SIZE = 65536
STREAM_BLOCKS = 512
STREAM_TOTAL_BYTES = STREAM_BLOCK_SIZE * STREAM_BLOCKS
PATTERN_2X = bytes(((i * 131 + 17) & 0xFF) for i in range(STREAM_BLOCK_SIZE + 256))


def stream_block(blk_index):
    offset = blk_index % 251
    return PATTERN_2X[offset : offset + STREAM_BLOCK_SIZE]


def log_line(log_file, lock, text):
    if log_file is None:
        return
    with lock:
        with open(log_file, "a", encoding="utf-8") as handle:
            handle.write(text + "\n")
            handle.flush()


def recv_exact(conn, count):
    chunks = []
    remaining = count
    while remaining > 0:
        data = conn.recv(min(remaining, STREAM_BLOCK_SIZE))
        if not data:
            return None
        chunks.append(data)
        remaining -= len(data)
    return b"".join(chunks)


def read_request(conn, buf):
    while b"\r\n\r\n" not in buf:
        if len(buf) > 131072:
            return None, buf
        chunk = conn.recv(16384)
        if not chunk:
            return None, buf
        buf += chunk
    head_end = buf.index(b"\r\n\r\n")
    head_raw = buf[:head_end]
    rest = buf[head_end + 4 :]

    lines = head_raw.split(b"\r\n")
    if not lines:
        return None, rest
    req_parts = lines[0].decode("ascii", errors="replace").split(" ")
    if len(req_parts) < 2:
        return None, rest
    method = req_parts[0]
    path = req_parts[1]

    headers = {}
    for line in lines[1:]:
        if b":" not in line:
            continue
        name, val = line.split(b":", 1)
        key = name.decode("ascii", errors="replace").strip().lower()
        value = val.decode("latin-1").strip()
        headers[key] = value

    content_len = 0
    if "content-length" in headers:
        try:
            content_len = int(headers["content-length"])
        except ValueError:
            content_len = 0

    return (method, path, headers, content_len), rest


def read_body_into_memory(conn, rest, content_len):
    if content_len <= 0:
        return b"", rest
    if len(rest) >= content_len:
        return rest[:content_len], rest[content_len:]
    need = content_len - len(rest)
    more = recv_exact(conn, need)
    if more is None:
        return None, b""
    return rest + more, b""


def stream_verify_upload(conn, rest, content_len):
    total_read = 0
    blk_index = 0
    matched = True
    pending = rest

    while total_read < content_len:
        while len(pending) < min(STREAM_BLOCK_SIZE, content_len - total_read):
            want = min(STREAM_BLOCK_SIZE, content_len - total_read - len(pending))
            chunk = conn.recv(want)
            if not chunk:
                return total_read, False, b""
            pending += chunk
        take = min(STREAM_BLOCK_SIZE, content_len - total_read)
        piece = pending[:take]
        pending = pending[take:]
        expected = stream_block(blk_index)[:take]
        if piece != expected:
            matched = False
        total_read += take
        blk_index += 1

    return total_read, matched, pending


def send_json(conn, status_line, obj, extra_headers=None, keep_alive=True):
    body = json.dumps(obj, separators=(",", ":")).encode("utf-8")
    hdrs = [
        f"HTTP/1.1 {status_line}",
        "Content-Type: application/json; charset=utf-8",
        f"Content-Length: {len(body)}",
    ]
    if not keep_alive:
        hdrs.append("Connection: close")
    if extra_headers:
        hdrs.extend(extra_headers)
    payload = ("\r\n".join(hdrs) + "\r\n\r\n").encode("ascii") + body
    conn.sendall(payload)


class StubState:
    def __init__(self, port, log_file, stop_event):
        self.port = port
        self.log_file = log_file
        self.stop_event = stop_event
        self.lock = threading.Lock()
        self.next_conn_id = 0
        self.post_drop_hits = 0
        self.dropped_after_read = 0


def handle_main_client(raw_sock, ctx, state):
    tls_conn = None
    with state.lock:
        state.next_conn_id += 1
        conn_id = state.next_conn_id

    drop_next_request = False
    try:
        raw_sock.settimeout(20.0)
        tls_conn = ctx.wrap_socket(raw_sock, server_side=True)
        buf = b""
        while not state.stop_event.is_set():
            req, buf = read_request(tls_conn, buf)
            if req is None:
                break
            method, path, headers, content_len = req

            # Log only method, route prefix and connection id (never secrets or query data).
            route = path.split("?", 1)[0]
            if len(route) > 48:
                route = route[:48] + "..."
            log_line(state.log_file, state.lock, f"conn={conn_id} {method} {route}")

            if drop_next_request:
                if content_len > 0 and content_len <= 1048576:
                    _, buf = read_body_into_memory(tls_conn, buf, content_len)
                with state.lock:
                    state.dropped_after_read += 1
                    if route == "/pool-post-drop":
                        state.post_drop_hits += 1
                break

            if route == "/upload-32m":
                got_bytes, matched, buf = stream_verify_upload(tls_conn, buf, content_len)
                if got_bytes != content_len:
                    break
                send_json(tls_conn, "200 OK", {"bytes": got_bytes, "match": matched})
                continue

            body_bytes = b""
            if content_len > 0:
                if content_len > 2 * 1024 * 1024:
                    break
                body_bytes, buf = read_body_into_memory(tls_conn, buf, content_len)
                if body_bytes is None:
                    break

            if route == "/ok-cl":
                body = b"hello world"
                resp = (
                    b"HTTP/1.1 200 OK\r\n"
                    b"Content-Type: Application/JSON; charset=utf-8\r\n"
                    b"ETag: \"v1-etag\"\r\n"
                    b"X-Request-Id: req-ok-42\xc3\xa9!\r\n"
                    b"DAV: 1, 2\r\n"
                    b"DAV: calendar-access, sync-collection\r\n"
                    b"Retry-After: 120\r\n"
                    b"Range: bytes=0-99\r\n"
                    b"Content-Length: 11\r\n"
                    b"\r\n"
                    + body
                )
                tls_conn.sendall(resp)
                continue

            if route == "/ok-chunked":
                p1 = b"chunked-"
                p2 = b"body-"
                p3 = b"ok"
                resp = (
                    b"HTTP/1.1 200 OK\r\n"
                    b"Content-Type: text/plain\r\n"
                    b"Transfer-Encoding: chunked\r\n"
                    b"\r\n"
                    + f"{len(p1):x};ext=1\r\n".encode("ascii") + p1 + b"\r\n"
                    + f"{len(p2):X}\r\n".encode("ascii") + p2 + b"\r\n"
                    + f"{len(p3):x}\r\n".encode("ascii") + p3 + b"\r\n"
                    + b"0\r\nX-Trailer: ignored\r\n\r\n"
                )
                tls_conn.sendall(resp)
                continue

            if route == "/ok-eof":
                resp = b"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n\r\neof-clean-ok"
                tls_conn.sendall(resp)
                try:
                    tls_conn.unwrap()
                except OSError:
                    pass
                break

            if route == "/bad-unclean-eof":
                resp = b"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n\r\neof-unclean"
                tls_conn.sendall(resp)
                # Close raw socket without TLS close_notify.
                break

            if route == "/ok-204":
                tls_conn.sendall(b"HTTP/1.1 204 No Content\r\nETag: \"etag-204\"\r\n\r\n")
                continue

            if route == "/ok-304":
                tls_conn.sendall(b"HTTP/1.1 304 Not Modified\r\nContent-Length: 999999\r\n\r\n")
                continue

            if route == "/ok-1xx":
                resp = (
                    b"HTTP/1.1 100 Continue\r\n\r\n"
                    b"HTTP/1.1 103 Early Hints\r\nLink: </style.css>; rel=preload\r\n\r\n"
                    b"HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\n1xx-ok"
                )
                tls_conn.sendall(resp)
                continue

            if route == "/bad-101":
                tls_conn.sendall(b"HTTP/1.1 101 Switching Protocols\r\n\r\n")
                break

            if route == "/bad-1xx-9":
                interim = b"HTTP/1.1 100 Continue\r\n\r\n" * 9
                tls_conn.sendall(interim + b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok")
                break

            if route == "/echo":
                auth_val = headers.get("authorization", "")
                has_auth = len(auth_val) > 0
                auth_kind = "none"
                auth_ok = False
                if auth_val.startswith("Bearer "):
                    auth_kind = "bearer"
                    auth_ok = auth_val == "Bearer test-tok-1"
                elif auth_val.startswith("Basic "):
                    auth_kind = "basic"
                    auth_ok = auth_val == "Basic dXNlcjpwYXNz"
                reply_obj = {
                    "method": method,
                    "has_auth": has_auth,
                    "auth_kind": auth_kind,
                    "auth_ok": auth_ok,
                    "accept_encoding": headers.get("accept-encoding", ""),
                    "x_custom": headers.get("x-custom", ""),
                    "body_len": len(body_bytes),
                    "conn_id": conn_id,
                }
                if method == "PATCH" and len(body_bytes) <= 256:
                    reply_obj["body"] = body_bytes.decode("utf-8", errors="replace")
                send_json(tls_conn, "200 OK", reply_obj)
                continue

            if route == "/retry-after-cap":
                send_json(
                    tls_conn,
                    "429 Too Many Requests",
                    {"error": "rate"},
                    extra_headers=["Retry-After: 999999"],
                )
                continue

            if route == "/retry-after-imf":
                future_ts = time.time() + 120.0
                imf = email.utils.formatdate(future_ts, usegmt=True)
                send_json(
                    tls_conn,
                    "503 Service Unavailable",
                    {"error": "busy"},
                    extra_headers=[f"Retry-After: {imf}"],
                )
                continue

            if route == "/dav-long":
                line1 = "DAV: " + ("a" * 160)
                line2 = "DAV: " + ("b" * 160)
                send_json(tls_conn, "207 Multi-Status", {"ok": True}, extra_headers=[line1, line2])
                continue

            if route.startswith("/cut/"):
                # A 200 whose body ends at one place, by a close with or without close_notify.
                _, _, where, how = route.split("/")
                chunked = b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                parts = {
                    "length": b"HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\npartial",
                    "chunk-line": chunked + b"5",
                    "chunk-data": chunked + b"10\r\nshort",
                    "chunk-crlf": chunked + b"2\r\nok",
                    "trailer": chunked + b"0\r\nX-Tr",
                }
                tls_conn.sendall(parts[where])
                if how == "clean":
                    try:
                        tls_conn.unwrap()
                    except OSError:
                        pass
                break

            if route == "/redir-stay":
                target = f"https://localhost:{state.port}/redir-stay-land"
                tls_conn.sendall(
                    f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 0\r\n\r\n".encode("ascii")
                )
                continue

            if route == "/dup-cl-same":
                tls_conn.sendall(
                    b"HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 5\r\n\r\n12345"
                )
                continue

            if route == "/dup-cl-diff":
                tls_conn.sendall(
                    b"HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 6\r\n\r\n12345"
                )
                break

            if route == "/cl-and-chunked":
                tls_conn.sendall(
                    b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nok\r\n0\r\n\r\n"
                )
                break

            if route == "/hdr-64k-ok":
                body = b"ok"
                prefix = b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nX-Pad: "
                pad_len = 65536 - len(prefix) - 4
                tls_conn.sendall(prefix + (b"p" * pad_len) + b"\r\n\r\n" + body)
                continue

            if route == "/hdr-64k-over":
                body = b"ok"
                prefix = b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nX-Pad: "
                pad_len = 65537 - len(prefix) - 4
                tls_conn.sendall(prefix + (b"p" * pad_len) + b"\r\n\r\n" + body)
                break

            if route == "/lines-100-ok":
                lines = [b"HTTP/1.1 200 OK", b"Content-Length: 2"]
                for i in range(99):
                    lines.append(f"X-H-{i}: v".encode("ascii"))
                tls_conn.sendall(b"\r\n".join(lines) + b"\r\n\r\nok")
                continue

            if route == "/lines-101-over":
                lines = [b"HTTP/1.1 200 OK", b"Content-Length: 2"]
                for i in range(100):
                    lines.append(f"X-H-{i}: v".encode("ascii"))
                tls_conn.sendall(b"\r\n".join(lines) + b"\r\n\r\nok")
                break

            if route == "/body-1m-ok":
                size = 1048576
                tls_conn.sendall(f"HTTP/1.1 200 OK\r\nContent-Length: {size}\r\n\r\n".encode("ascii"))
                chunk = b"m" * STREAM_BLOCK_SIZE
                for _ in range(size // STREAM_BLOCK_SIZE):
                    tls_conn.sendall(chunk)
                continue

            if route == "/body-1m-over":
                size = 1048577
                tls_conn.sendall(f"HTTP/1.1 200 OK\r\nContent-Length: {size}\r\n\r\n".encode("ascii"))
                chunk = b"m" * STREAM_BLOCK_SIZE
                for _ in range(16):
                    tls_conn.sendall(chunk)
                tls_conn.sendall(b"m")
                break

            if route == "/chunk-overflow":
                tls_conn.sendall(
                    b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n10000000000000000\r\nabc\r\n0\r\n\r\n"
                )
                break

            if route == "/chunk-over-limit":
                tls_conn.sendall(
                    b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n80001\r\n"
                    + (b"c" * 524289)
                    + b"\r\n80000\r\n"
                    + (b"c" * 524288)
                    + b"\r\n0\r\n\r\n"
                )
                break

            if route.startswith("/url-ok"):
                send_json(tls_conn, "200 OK", {"path_len": len(path)})
                continue

            if route == "/drop-before-reply":
                break

            if route == "/trunc-body":
                tls_conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\npartial")
                break

            if route == "/trunc-body-502":
                tls_conn.sendall(b"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 100\r\n\r\npart")
                break

            if route == "/download-32m":
                tls_conn.sendall(
                    f"HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: {STREAM_TOTAL_BYTES}\r\n\r\n".encode("ascii")
                )
                for blk in range(STREAM_BLOCKS):
                    tls_conn.sendall(stream_block(blk))
                continue

            if route == "/range-206":
                body = b"0123456789"
                req_range = headers.get("range", "")
                req_if_range = headers.get("if-range", "")
                resp = (
                    b"HTTP/1.1 206 Partial Content\r\n"
                    b"Content-Range: bytes 10-19/100\r\n"
                    + f"X-Seen-Range: {req_range}\r\n".encode("ascii")
                    + f"X-Seen-If-Range: {req_if_range}\r\n".encode("ascii")
                    + b"ETag: \"r-etag\"\r\n"
                    + f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
                    + body
                )
                tls_conn.sendall(resp)
                continue

            if route == "/range-wrong-start":
                body = b"0123456789"
                resp = (
                    b"HTTP/1.1 206 Partial Content\r\n"
                    b"Content-Range: bytes 12-21/100\r\n"
                    + f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
                    + body
                )
                tls_conn.sendall(resp)
                break

            if route == "/range-no-cr":
                tls_conn.sendall(b"HTTP/1.1 206 Partial Content\r\nContent-Length: 10\r\n\r\n0123456789")
                break

            if route == "/range-200":
                tls_conn.sendall(
                    b"HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n" + (b"Z" * 100)
                )
                break

            if route == "/redir-cross":
                target = f"https://localhost:{state.port}/redir-land"
                tls_conn.sendall(
                    f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 0\r\n\r\n".encode("ascii")
                )
                continue

            if route == "/redir-back-1":
                target = f"https://localhost:{state.port}/redir-back-2"
                tls_conn.sendall(
                    f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 0\r\n\r\n".encode("ascii")
                )
                continue

            if route == "/redir-back-2":
                target = f"https://127.0.0.1:{state.port}/redir-land"
                tls_conn.sendall(
                    f"HTTP/1.1 307 Temporary Redirect\r\nLocation: {target}\r\nContent-Length: 0\r\n\r\n".encode("ascii")
                )
                continue

            if route == "/redir-land":
                has_auth = "authorization" in headers and len(headers["authorization"]) > 0
                send_json(
                    tls_conn,
                    "200 OK",
                    {"has_auth": has_auth, "host": headers.get("host", "")},
                )
                continue

            if route == "/redir-http":
                target = f"http://127.0.0.1:{state.port}/echo"
                tls_conn.sendall(
                    f"HTTP/1.1 301 Moved Permanently\r\nLocation: {target}\r\nContent-Length: 0\r\n\r\n".encode("ascii")
                )
                continue

            if route == "/redir-loop":
                target = f"https://127.0.0.1:{state.port}/redir-loop"
                tls_conn.sendall(
                    f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 0\r\n\r\n".encode("ascii")
                )
                continue

            if route == "/redir-range":
                target = f"https://127.0.0.1:{state.port}/range-206"
                tls_conn.sendall(
                    f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 0\r\n\r\n".encode("ascii")
                )
                continue

            if route == "/redir-post":
                target = f"https://127.0.0.1:{state.port}/echo"
                tls_conn.sendall(
                    f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 4\r\n\r\npost".encode("ascii")
                )
                continue

            if route == "/pool-get":
                send_json(tls_conn, "200 OK", {"conn_id": conn_id})
                continue

            if route == "/pool-prime-drop-next":
                send_json(tls_conn, "200 OK", {"conn_id": conn_id})
                drop_next_request = True
                continue

            if route == "/pool-prime-idle-close":
                send_json(tls_conn, "200 OK", {"conn_id": conn_id}, keep_alive=True)
                try:
                    tls_conn.unwrap()
                except OSError:
                    pass
                break

            if route == "/pool-post-drop":
                with state.lock:
                    state.post_drop_hits += 1
                break

            if route == "/pool-stats":
                with state.lock:
                    snap = {
                        "post_drop_hits": state.post_drop_hits,
                        "dropped_after_read": state.dropped_after_read,
                    }
                send_json(tls_conn, "200 OK", snap)
                continue

            if route == "/pool-reset":
                with state.lock:
                    state.post_drop_hits = 0
                    state.dropped_after_read = 0
                send_json(tls_conn, "200 OK", {"ok": True})
                continue

            if route == "/stall-headers":
                state.stop_event.wait(10.0)
                break

            if route == "/stall-body":
                tls_conn.sendall(
                    b"HTTP/1.1 200 OK\r\nContent-Length: 100000\r\n\r\n0123456789abcdef"
                )
                state.stop_event.wait(10.0)
                break

            if route == "/err-404":
                body = (b"E404-" * 20480)[:102400]
                resp = (
                    b"HTTP/1.1 404 Not Found\r\n"
                    b"Content-Type: text/plain\r\n"
                    + f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
                    + body
                )
                tls_conn.sendall(resp)
                continue

            if route == "/err-500":
                body = b'{"error":"internal_failure","code":500}'
                resp = (
                    b"HTTP/1.1 500 Internal Server Error\r\n"
                    b"Content-Type: application/json\r\n"
                    + f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
                    + body
                )
                tls_conn.sendall(resp)
                continue

            send_json(tls_conn, "404 Not Found", {"error": "unknown_route"})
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
                raw_sock.close()
            except OSError:
                pass


def handle_stall_handshake(raw_sock, stop_event):
    try:
        stop_event.wait(10.0)
    finally:
        try:
            raw_sock.close()
        except OSError:
            pass


def make_tls_context(cert_file, key_file, tls11_only):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    if tls11_only:
        warnings.filterwarnings("ignore", category=DeprecationWarning)
        ctx.set_ciphers("DEFAULT:@SECLEVEL=0")
        ctx.minimum_version = ssl.TLSVersion.TLSv1_1
        ctx.maximum_version = ssl.TLSVersion.TLSv1_1
    else:
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(certfile=cert_file, keyfile=key_file)
    return ctx


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mode", choices=["main", "tls11", "stall-handshake"], default="main")
    parser.add_argument("--cert", default=None)
    parser.add_argument("--key", default=None)
    parser.add_argument("--port-file", required=True)
    parser.add_argument("--log-file", default=None)
    args = parser.parse_args()

    ctx = None
    if args.mode != "stall-handshake":
        if not args.cert or not args.key:
            raise SystemExit("--cert and --key are required for TLS modes")
        ctx = make_tls_context(args.cert, args.key, args.mode == "tls11")

    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("127.0.0.1", 0))
    sock.listen(64)
    port = sock.getsockname()[1]

    with open(args.port_file, "w", encoding="utf-8") as handle:
        handle.write(f"{port}\n")

    stop_event = threading.Event()
    state = StubState(port, args.log_file, stop_event)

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
        if args.mode == "stall-handshake":
            worker = threading.Thread(
                target=handle_stall_handshake,
                args=(conn, stop_event),
                daemon=True,
            )
        else:
            worker = threading.Thread(
                target=handle_main_client,
                args=(conn, ctx, state),
                daemon=True,
            )
        worker.start()


if __name__ == "__main__":
    main()
