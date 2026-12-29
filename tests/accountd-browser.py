#!/usr/bin/python3
# A stand-in browser for accountd's sign-in host tests: it opens the page whose
# URL is in a file (the stand-in service answers with a redirect to the
# program's loopback port) and follows the redirect.  Nothing of the URL, the
# code or the state is printed.  Uses only the Python standard library.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import argparse
import http.client
import socket
import ssl
import sys
import urllib.parse


def parse_arguments():
    parser = argparse.ArgumentParser()
    parser.add_argument("--ca", required=True)
    parser.add_argument("--url-file", required=True)
    parser.add_argument("--host", choices=("localhost", "127.0.0.1", "::1"))
    parser.add_argument("--first", action="append", default=[],
                        choices=("wrong-state", "wrong-path", "post", "favicon", "silent8"))
    parser.add_argument("--page")
    parser.add_argument("--no-follow", action="store_true")
    return parser.parse_args()


def authorize(url, ca):
    """Fetches the service's page and returns its status and redirect."""
    parts = urllib.parse.urlsplit(url)
    context = ssl.create_default_context(cafile=ca)
    connection = http.client.HTTPSConnection(parts.hostname, parts.port or 443, context=context, timeout=10)
    connection.request("GET", parts.path + "?" + parts.query)
    response = connection.getresponse()
    response.read()
    location = response.getheader("Location")
    connection.close()
    return response.status, location


def open_loopback(address, port):
    family = socket.AF_INET6 if ":" in address else socket.AF_INET
    connection = socket.socket(family, socket.SOCK_STREAM)
    connection.settimeout(10)
    connection.connect((address, port))
    return connection


def send_request(address, port, host, method, target):
    """Sends one request to the loopback port and returns the status and body."""
    connection = open_loopback(address, port)
    connection.sendall(f"{method} {target} HTTP/1.1\r\nHost: {host}\r\nConnection: close\r\n\r\n".encode("ascii"))
    reply = b""
    try:
        while True:
            chunk = connection.recv(4096)
            if not chunk:
                break
            reply += chunk
    except OSError:
        pass
    connection.close()
    head, _, body = reply.partition(b"\r\n\r\n")
    words = head.split(b" ")
    status = int(words[1]) if len(words) > 1 else 0
    return status, body


def main():
    arguments = parse_arguments()
    with open(arguments.url_file, "r", encoding="ascii") as handle:
        url = handle.read().strip()
    status, location = authorize(url, arguments.ca)
    if status != 302 or location is None:
        print(f"browser: authorize answered {status}")
        return 3
    if arguments.no_follow:
        return 0
    parts = urllib.parse.urlsplit(location)
    port = parts.port
    address = arguments.host or "127.0.0.1"
    if address == "localhost":
        address = "127.0.0.1"
    host = parts.netloc
    if arguments.host is not None:
        host = f"[{arguments.host}]:{port}" if ":" in arguments.host else f"{arguments.host}:{port}"
    target = parts.path + "?" + parts.query

    silent = []
    for kind in arguments.first:
        if kind == "wrong-state":
            send_request(address, port, host, "GET", parts.path + "?code=x&state=wrong")
        elif kind == "wrong-path":
            send_request(address, port, host, "GET", "/wrong?" + parts.query)
        elif kind == "post":
            send_request(address, port, host, "POST", target)
        elif kind == "favicon":
            send_request(address, port, host, "GET", "/favicon.ico")
        else:
            silent = [open_loopback(address, port) for _ in range(8)]

    status, body = send_request(address, port, host, "GET", target)
    for connection in silent:
        connection.close()
    if arguments.page is not None:
        with open(arguments.page, "wb") as handle:
            handle.write(body)
    if status != 200:
        print(f"browser: the program answered {status}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
