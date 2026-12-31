#!/bin/sh
# Builds tests/browser-shell-resubmit-host-test.c with the browser shell's
# prompt.c, unresponsive.c, about.c and touch.c against libbrowser and
# libkeiland of the Linux build (apps/browser/linux/Makefile), and runs it
# with a local server that counts the POSTs, from the top of the tree.  The
# card's pictures (PPM, and PNG) are left in the work directory.
# Last line: browser-shell-resubmit-host-test: PASS or FAIL.
#   sh tests/browser-shell-resubmit-host-test.sh [WORK_DIR [LINUX_BUILD_DIR]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-shell-resubmit-host-test
work=${1:-build/tmp/browser-shell-resubmit}
linux=${2:-build/browser-linux}
[ -f "$linux/lib/libbrowser.so" ] && [ -f "$linux/lib/libkeiland.so" ] || { echo "$name: FAIL (build apps/browser/linux first)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
lib=$(cd "$linux/lib" && pwd)
shell=userland/desktop/browser/shell
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Iapps/keiland/include -I. -Iuserland/desktop/browser \
    tests/browser-shell-resubmit-host-test.c "$shell/prompt.c" "$shell/unresponsive.c" "$shell/about.c" "$shell/touch.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread -L"$lib" -lbrowser -lkeiland -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -lm \
    -o "$work/test" || { echo "$name: FAIL (build)"; exit 1; }

# The server: a form that posts on a key, a count of the POSTs in a file, and another page.
cat > "$work/server.py" <<'PY'
import http.server, sys

posts = 0

FORM = """<!DOCTYPE html><title>form</title><form method="post" action="/posted"><input name="v" value="1"></form><script>
console.log('form');
addEventListener('keydown', function (e) { if (e.key === 'o') document.forms[0].submit(); });
</script>"""

class Server(http.server.BaseHTTPRequestHandler):
	def page(self, text):
		body = text.encode()
		self.send_response(200)
		self.send_header('Content-Type', 'text/html; charset=utf-8')
		self.send_header('Content-Length', str(len(body)))
		self.send_header('Cache-Control', 'no-store')
		self.end_headers()
		self.wfile.write(body)

	def do_GET(self):
		if self.path == '/form':
			self.page(FORM)
		else:
			self.page("<!DOCTYPE html><script>console.log('other')</script>")

	def do_POST(self):
		global posts
		self.rfile.read(int(self.headers.get('Content-Length', '0')))
		posts += 1
		with open(sys.argv[1], 'w') as count:
			count.write('%d\n' % posts)
		self.page("<!DOCTYPE html><script>console.log('posted %d')</script>" % posts)

	def log_message(self, form, *args):
		pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Server)
print(server.server_address[1], flush=True)
server.serve_forever()
PY
rm -f "$work/posts" "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/posts" >"$work/port" &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT
port=
for _ in 1 2 3 4 5 6 7 8 9 10; do
	port=$(head -n 1 "$work/port" 2>/dev/null)
	[ -n "$port" ] && break
	sleep 0.3
done
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

timeout 120 "$work/test" "http://127.0.0.1:$port" "$work/posts" "$work"
status=$?

# The pictures as PNG, for a person's eye.
/usr/bin/python3 -I - "$work" <<'PY'
import glob, struct, sys, zlib
for path in glob.glob(sys.argv[1] + '/*.ppm'):
	with open(path, 'rb') as source:
		source.readline()
		width, height = map(int, source.readline().split())
		source.readline()
		pixels = source.read()
	rows = b''.join(b'\0' + pixels[y * width * 3:(y + 1) * width * 3] for y in range(height))
	def chunk(kind, data):
		return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
	with open(path[:-4] + '.png', 'wb') as out:
		out.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)) +
		    chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))
PY
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
