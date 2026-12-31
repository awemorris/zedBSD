# The https server of tests/browser-client-hints-host-test.sh: the page, which
# asks for the client hints, and /headers, which answers with the lines of the
# request itself.
#   serve.py PAGES PORT PEM
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
import http.server
import json
import pathlib
import ssl
import sys

HINTS = ("Sec-CH-UA-Arch, Sec-CH-UA-Bitness, Sec-CH-UA-Full-Version, "
	"Sec-CH-UA-Full-Version-List, Sec-CH-UA-Platform-Version")


class Handler(http.server.BaseHTTPRequestHandler):
	def do_GET(self):
		if self.path == "/headers":
			body = json.dumps({name.lower(): value for name, value in self.headers.items()}).encode()
			kind = "application/json"
		else:
			body = (pathlib.Path(sys.argv[1]) / "index.html").read_bytes()
			kind = "text/html"
		self.send_response(200)
		self.send_header("Content-Type", kind)
		self.send_header("Content-Length", str(len(body)))
		self.send_header("Accept-CH", HINTS)
		self.end_headers()
		self.wfile.write(body)


server = http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[2])), Handler)
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(sys.argv[3])
server.socket = context.wrap_socket(server.socket, server_side=True)
server.serve_forever()
