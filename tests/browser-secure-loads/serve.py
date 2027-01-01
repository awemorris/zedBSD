# Serves the pages of a directory and the small resources they name, over TLS and in the clear on one port: a
# connection's first byte tells which.  The first part of a path names a case, which the log and the pages repeat.
# A name that begins with "to-" is answered with a redirect to the rest of the name at the plain address 0.0.0.0 of the
# same server.  One line a request goes to the log: the case, the scheme it came over and the name.
#   python3 serve.py PAGES PORT CERTIFICATE LOG
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
import socket
import ssl
import struct
import sys
import threading
import zlib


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
        text = text.replace("OWN", "localhost:%d/%s" % (port, case)).replace("FAR", "0.0.0.0:%d/%s" % (port, case))
        return "text/html", text.replace("CASE", case).encode()
    if name.endswith(".png"):
        return "image/png", PNG
    if name.endswith(".js"):
        return "text/javascript", b"globalThis.ran = (globalThis.ran || '') + ' " + name[:-3].encode() + b"';"
    if name.endswith(".css"):
        return "text/css", b"#" + name[:-4].encode() + b" { height: 33px; }"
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
        if name.startswith("to-"):
            connection.sendall(("HTTP/1.1 302 Found\r\nLocation: http://0.0.0.0:%d/%s/%s\r\nAccess-Control-Allow-Origin: *\r\n"
                                "Content-Length: 0\r\nConnection: close\r\n\r\n" % (port, case, name[3:])).encode())
        else:
            kind, body = answer(case, name)
            connection.sendall(("HTTP/1.1 200 OK\r\nContent-Type: %s\r\nAccess-Control-Allow-Origin: *\r\nContent-Length: %d\r\n"
                                "Connection: close\r\n\r\n" % (kind, len(body))).encode() + body)
        connection.close()
    except OSError:
        pass


listener = socket.create_server(("127.0.0.1", port), backlog=64)
while True:
    accepted, _ = listener.accept()
    threading.Thread(target=serve, args=(accepted,), daemon=True).start()
