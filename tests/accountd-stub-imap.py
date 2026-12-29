#!/usr/bin/python3
# Local IMAP/TLS stub server for accountd Apple host tests.
# Uses only the Python standard library (socket, ssl, threading, json) and
# binds strictly on 127.0.0.1 ephemeral ports.  No password or raw LOGIN line
# is ever written to the log or stats files.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import argparse
import json
import os
import signal
import socket
import ssl
import threading
import time


def log_line(log_file, lock, text):
    if log_file is None:
        return
    with lock:
        with open(log_file, "a", encoding="utf-8") as handle:
            handle.write(text + "\n")
            handle.flush()


def read_mode(mode_file):
    if mode_file is None or not os.path.exists(mode_file):
        return {"mode": "reject_all"}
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


def read_crlf_line(tls_conn, buf, max_len=32768):
    while b"\r\n" not in buf:
        if len(buf) > max_len:
            return None, buf
        chunk = tls_conn.recv(4096)
        if not chunk:
            return None, buf
        buf += chunk
    line, rest = buf.split(b"\r\n", 1)
    return line, rest


def parse_quoted(text, pos):
    """Parses one RFC 3501 quoted string starting at pos; returns (value, next_pos) or (None, pos)."""
    if pos >= len(text) or text[pos] != '"':
        return None, pos
    pos += 1
    out = []
    while pos < len(text):
        ch = text[pos]
        if ch == "\\":
            pos += 1
            if pos >= len(text):
                return None, pos
            esc = text[pos]
            if esc not in ('"', "\\"):
                return None, pos
            out.append(esc)
            pos += 1
        elif ch == '"':
            return "".join(out), pos + 1
        else:
            out.append(ch)
            pos += 1
    return None, pos


def parse_login_line(raw_line):
    """Parses 'a1 LOGIN "<user>" "<password>"' strictly; returns (user, password) or None."""
    try:
        text = raw_line.decode("ascii")
    except UnicodeDecodeError:
        return None
    prefix = "a1 LOGIN "
    if not text.startswith(prefix):
        return None
    pos = len(prefix)
    user, pos = parse_quoted(text, pos)
    if user is None:
        return None
    if pos >= len(text) or text[pos] != " ":
        return None
    pos += 1
    password, pos = parse_quoted(text, pos)
    if password is None or pos != len(text):
        return None
    return user, password


def sleep_interruptible(seconds, stop_event):
    deadline = time.monotonic() + seconds
    while not stop_event.is_set():
        left = deadline - time.monotonic()
        if left <= 0:
            break
        time.sleep(min(0.05, left))


def handle_client(conn, ctx, cfg, lock, stats, stop_event):
    tls_conn = None
    saw_logout = False
    status_note = "none"
    mode = "unknown"
    conn_seq = 0
    try:
        conn.settimeout(10.0)
        tls_conn = ctx.wrap_socket(conn, server_side=True)
        mode_cfg = read_mode(cfg["mode_file"])
        mode = mode_cfg.get("mode", "reject_all")
        delay_ms = int(mode_cfg.get("delay_ms", 0))

        with lock:
            stats["connections"] += 1
            conn_seq = stats["connections"]
        write_stats(cfg["stats_file"], lock, stats)

        if mode == "drop_greeting":
            status_note = "drop_greeting"
            return
        if mode == "silent_greeting":
            status_note = "silent_greeting"
            sleep_interruptible(45.0, stop_event)
            return
        if mode == "bye_greeting":
            status_note = "bye_greeting"
            tls_conn.sendall(b"* BYE Server unavailable\r\n")
            return
        if mode == "bad_greeting":
            status_note = "bad_greeting"
            tls_conn.sendall(b"* PREAUTH Unexpected\r\n")
            return
        if mode == "long_line_ok":
            # Exact 8192 bytes on wire including "\r\n".
            pad = b"x" * (8192 - len(b"* OK ") - 2)
            tls_conn.sendall(b"* OK " + pad + b"\r\n")
        elif mode == "long_line_over":
            # 8193 bytes on wire including "\r\n" (exceeds 8 KiB cap).
            status_note = "long_line_over"
            pad = b"x" * (8193 - len(b"* OK ") - 2)
            tls_conn.sendall(b"* OK " + pad + b"\r\n")
            return
        else:
            tls_conn.sendall(b"* OK IMAP4rev1 Service Ready\r\n")

        buf = b""
        login_line, buf = read_crlf_line(tls_conn, buf)
        if login_line is None:
            status_note = "eof_before_login"
            return

        with lock:
            stats["login_attempts"] += 1
        write_stats(cfg["stats_file"], lock, stats)

        if delay_ms > 0:
            sleep_interruptible(delay_ms / 1000.0, stop_event)

        if mode == "drop_after_greeting":
            status_note = "drop_after_greeting"
            return
        if mode == "silent_login":
            status_note = "silent_login"
            sleep_interruptible(45.0, stop_event)
            return
        if mode == "unexpected_cont":
            status_note = "unexpected_cont"
            tls_conn.sendall(b"+ go ahead\r\n")
            return

        parsed = parse_login_line(login_line)
        if parsed is None:
            status_note = "bad_syntax"
            with lock:
                stats["bad_syntax"] += 1
            write_stats(cfg["stats_file"], lock, stats)
            tls_conn.sendall(b"a1 BAD Invalid LOGIN syntax\r\n")
        elif mode == "many_lines_ok":
            # Greeting (1) + 98 untagged + 1 tagged a1 OK = 100 lines total.
            status_note = "many_lines_ok"
            for i in range(98):
                tls_conn.sendall(f"* OK info {i}\r\n".encode("ascii"))
            tls_conn.sendall(b"a1 OK LOGIN completed\r\n")
        elif mode == "many_lines_over":
            # Greeting (1) + 99 untagged + 1 tagged a1 OK = 101 lines total.
            status_note = "many_lines_over"
            for i in range(99):
                tls_conn.sendall(f"* OK info {i}\r\n".encode("ascii"))
            tls_conn.sendall(b"a1 OK LOGIN completed\r\n")
            return
        elif mode == "bad_all":
            status_note = "bad"
            tls_conn.sendall(b"a1 BAD Command refused\r\n")
        elif mode == "reject_all":
            status_note = "no"
            tls_conn.sendall(b"a1 NO Authentication failed\r\n")
        elif mode in ("accept", "long_line_ok"):
            user, password = parsed
            expected_user = mode_cfg.get("expected_user", "")
            expected_password = mode_cfg.get("expected_password", "")
            extra = int(mode_cfg.get("extra_untagged", 0))
            for i in range(extra):
                tls_conn.sendall(f"* CAPABILITY IMAP4rev1 X{i}\r\n".encode("ascii"))
            if user == expected_user and password == expected_password:
                status_note = "ok"
                with lock:
                    stats["matched_user"] = user
                write_stats(cfg["stats_file"], lock, stats)
                tls_conn.sendall(b"a1 OK LOGIN completed\r\n")
            else:
                status_note = "no"
                tls_conn.sendall(b"a1 NO Authentication failed\r\n")
        else:
            status_note = "unknown_mode"
            tls_conn.sendall(b"a1 NO Unknown mode\r\n")

        # Expect optional a2 LOGOUT and reply cleanly.
        tls_conn.settimeout(2.0)
        logout_line, buf = read_crlf_line(tls_conn, buf)
        if logout_line == b"a2 LOGOUT":
            saw_logout = True
            with lock:
                stats["saw_logout"] += 1
            write_stats(cfg["stats_file"], lock, stats)
            tls_conn.sendall(b"* BYE Logging out\r\na2 OK LOGOUT completed\r\n")
        try:
            tls_conn.unwrap()
        except OSError:
            pass
    except OSError:
        pass
    finally:
        log_line(
            cfg["log_file"],
            lock,
            f"CONN {conn_seq} mode={mode} status={status_note} logout={int(saw_logout)}",
        )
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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--port-file", required=True)
    parser.add_argument("--mode-file", default=None)
    parser.add_argument("--stats-file", default=None)
    parser.add_argument("--log-file", default=None)
    args = parser.parse_args()

    ctx = make_server_context(args.cert, args.key)
    lock = threading.Lock()
    cfg = {
        "mode_file": args.mode_file,
        "stats_file": args.stats_file,
        "log_file": args.log_file,
    }
    stats = {
        "connections": 0,
        "login_attempts": 0,
        "matched_user": "",
        "saw_logout": 0,
        "bad_syntax": 0,
    }
    write_stats(args.stats_file, lock, stats)

    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("127.0.0.1", 0))
    sock.listen(32)
    port = sock.getsockname()[1]
    with open(args.port_file, "w", encoding="utf-8") as handle:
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
        worker = threading.Thread(
            target=handle_client,
            args=(conn, ctx, cfg, lock, stats, stop_event),
            daemon=True,
        )
        worker.start()


if __name__ == "__main__":
    main()
