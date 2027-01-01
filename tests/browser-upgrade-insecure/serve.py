# Serves the pages of a directory and the small resources they name, over TLS and in the clear on one port: a
# connection's first byte tells which.  The first part of a path names a case, whose policy its page is sent with.
# One line a request goes to the log: the scheme it came over and its path.
#   python3 serve.py PAGES PORT CERTIFICATE LOG
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
import socket
import ssl
import struct
import sys
import threading
import zlib

POLICY = "Content-Security-Policy: "
REPORT = "Content-Security-Policy-Report-Only: "
HEADERS = {
    "header": POLICY + "upgrade-insecure-requests\r\n",
    "listed": POLICY + "default-src https: wss: 'unsafe-inline'; Upgrade-Insecure-Requests\r\n",
    "report": REPORT + "upgrade-insecure-requests\r\n",
}


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


PNG = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 7, 7, 8, 2, 0, 0, 0)) +
       chunk(b"IDAT", zlib.compress((b"\0" + b"\xff\0\0" * 7) * 7)) + chunk(b"IEND", b""))

pages, port, certificate, log_path = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(certificate)
log = open(log_path, "w", buffering=1)


def answer(case, name):
    """The Content-Type and the body of a resource."""
    if name.endswith(".html"):
        text = open(pages + "/" + name, encoding="utf-8").read()
        meta = '<meta http-equiv="Content-Security-Policy" content="upgrade-insecure-requests">' if case == "meta" else ""
        text = text.replace("META", meta).replace("HOST", "localhost:%d/%s" % (port, case)).replace("CASE", case)
        return "text/html", text.encode()
    if name.endswith(".png"):
        return "image/png", PNG
    if name.endswith(".js"):
        return "text/javascript", b"window.ran = (window.ran || '') + ' " + name[:-3].encode() + b"';"
    if name.endswith(".css"):
        return "text/css", b"#styled { height: 33px; }"
    return "text/plain", b"text"


def serve(connection):
    try:
        secure = connection.recv(1, socket.MSG_PEEK) == b"\x16"
        if secure:
            connection = context.wrap_socket(connection, server_side=True)
        request = b""
        while b"\r\n\r\n" not in request:
            part = connection.recv(65536)
            if not part:
                return
            request += part
        path = request.decode("latin-1").split(" ")[1]
        if path.count("/") < 2:
            path = "/none/favicon.ico"
        case, name = path[1:].split("/", 1)
        if name != "favicon.ico":
            log.write("%s %s %s\n" % (case, "https" if secure else "http", name))
        kind, body = answer(case, name)
        extra = HEADERS.get(case, "") if name == "index.html" else ""
        connection.sendall(("HTTP/1.1 200 OK\r\nContent-Type: %s\r\n%sContent-Length: %d\r\nConnection: close\r\n\r\n" %
                            (kind, extra, len(body))).encode() + body)
        connection.close()
    except OSError:
        pass


listener = socket.create_server(("127.0.0.1", port), backlog=64)
while True:
    accepted, _ = listener.accept()
    threading.Thread(target=serve, args=(accepted,), daemon=True).start()
