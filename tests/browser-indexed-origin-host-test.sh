#!/bin/sh
# Checks the storage keys of IndexedDB (page/indexed-key.c): the fixed samples,
# the sites of URLs, and the key of each window of pages with frames, in a view
# of the caller's thread and in one of its own threads.
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile), links
# tests/browser-indexed-origin-host-test.c with its objects (the test reaches
# inside the engine) and serves the pages on two ports of this machine.
# Last line: browser-indexed-origin-host-test: PASS or FAIL.
#   sh tests/browser-indexed-origin-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
name=browser-indexed-origin-host-test
work=${1:-$root/build/tmp/browser-indexed-origin}
. ./tests/browser-host-heap.sh
mkdir -p "$work/home" "$root/build/tmp" || { echo "$name: FAIL (mkdir)"; exit 1; }
work=$(cd "$work" && pwd)
cc=${CC:-cc}
build=build/browser-linux

ZEDBSD_DIRECT_PYTHON=1 TMPDIR="$root/build/tmp" \
    make -f apps/browser/linux/Makefile -j3 "$build/lib/libbrowser.so" "$build/libexec/keiland-pdf" >"$work/make.log" 2>&1 ||
	{ echo "$name: FAIL (libbrowser build, see $work/make.log)"; exit 1; }

# The objects of the library.  WebGL's and WebGPU's are left out: they need EGL or a GPU, and bind/webgl-none.c
# and webgpu-none.c answer what the others ask of them.
objects=$(ZEDBSD_DIRECT_PYTHON=1 TMPDIR="$root/build/tmp" \
    make -n -W userland/desktop/libbrowser/base/vector.c -f apps/browser/linux/Makefile "$build/lib/libbrowser.so" |
    grep -- '-soname,libbrowser.so' | tr ' ' '\n' | grep '\.o$' | grep -vE '/webgl/|/bind/webg(l|pu)(-[a-z]+)?\.o$')
[ -n "$objects" ] || { echo "$name: FAIL (objects)"; exit 1; }
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

# shellcheck disable=SC2086
"$cc" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
    "tests/$name.c" tests/browser-storage-crash.c userland/tests/browser-threads/threads-posix.c \
    userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
    -Wl,--wrap=page_window_ancestor_origins -Wl,--wrap=page_create -Wl,--wrap=page_destroy -Wl,--wrap=getaddrinfo \
    -L"$build/lib" -ltruetype -ljpeg -lpng -lz -lgif -lzed-egl -lzed-gles -l:libvulkan.so.1 \
    -Wl,-rpath,"$root/$build/lib" -Wl,-rpath-link,"$build/lib" \
    -lm -ldl -lpthread -o "$work/test" >"$work/link.log" 2>&1 ||
	{ cat "$work/link.log"; echo "$name: FAIL (build)"; exit 1; }

# The engine's data stays in the work directory, and no proxy is asked for the loopback.
HOME="$work/home" XDG_DATA_HOME="$work/home" XDG_CONFIG_HOME="$work/home" XDG_CACHE_HOME="$work/home" \
    XDG_RUNTIME_DIR="$work/home" http_proxy= HTTP_PROXY= \
    /usr/bin/python3 -I - "$work" "$root" <<'PY'
import http.server, os, subprocess, sys, threading, urllib.parse

work, root = sys.argv[1], sys.argv[2]

# Each document starts a worker, by which a view of its own threads shows the test its window.
WORKER = "<script>try{new Worker('data:text/javascript,')}catch(e){console.log(String(e))}</script>"

def page(body):
	return ('<!DOCTYPE html><meta charset=utf-8>' + WORKER + body).encode()

def frame(url, more=''):
	return '<iframe %s src="%s"></iframe>' % (more, url)

class Handler(http.server.BaseHTTPRequestHandler):
	def do_GET(self):
		path = urllib.parse.urlparse(self.path).path
		here = 'http://a.test:%d' % ports[0]
		if path == '/top':
			data = '<!--who=data-->' + WORKER
			body = page(frame(here + '/leaf?who=same')
				+ frame('http://sub.a.test:%d/leaf?who=sub' % ports[0])
				+ frame('http://a.test:%d/leaf?who=port' % ports[1])
				+ frame('http://b.test:%d/leaf?who=other' % ports[0])
				+ frame('http://b.test:%d/mid?who=mid' % ports[0])
				+ frame(here + '/leaf?who=sandbox', 'sandbox="allow-scripts"')
				+ frame('data:text/html,' + urllib.parse.quote(data, safe='=')))
		elif path == '/mid':
			body = page(frame(here + '/leaf?who=through'))
		elif path == '/ip':
			body = page(frame(here + '/leaf?who=underip'))
		elif path == '/wrap':
			body = page(frame('http://a.test:%d/leaf?who=sameunderfile' % ports[1])
				+ frame('http://b.test:%d/leaf?who=otherunderfile' % ports[0]))
		else:
			body = page('leaf')
		self.send_response(200)
		self.send_header('Content-Type', 'text/html')
		self.send_header('Cache-Control', 'no-store')
		self.send_header('Content-Length', str(len(body)))
		self.end_headers()
		self.wfile.write(body)

	def log_message(self, *args):
		pass

servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
ports = [server.server_port for server in servers]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()

# The local file with a local file and a web page in frames; the web page has web frames of its own.
filetop = os.path.join(work, 'who=filetop.html')
with open(filetop, 'wb') as out:
	out.write(page(frame('who=filechild.html') + frame('http://a.test:%d/wrap?who=underfile' % ports[0])))
with open(os.path.join(work, 'who=filechild.html'), 'wb') as out:
	out.write(page('leaf'))

sys.exit(subprocess.run([work + '/test', os.path.join(root, 'tests/data/browser-indexed-site-1.txt'), filetop,
	str(ports[0]), str(ports[1])], timeout=900).returncode)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
