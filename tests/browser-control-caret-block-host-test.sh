#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-control-caret-block-host-test.c against it, from the top of the
# tree, with two servers on this machine for the page whose iframe is of
# another origin.  Last line: browser-control-caret-block-host-test: PASS or
# FAIL.
#   sh tests/browser-control-caret-block-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-control-caret-block-host-test
out=${1:-build/tmp/browser-control-caret-block}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$root/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 - "$out" <<'PY'
import http.server, subprocess, sys, threading

work = sys.argv[1]

class Handler(http.server.SimpleHTTPRequestHandler):
	def __init__(self, *args, **named):
		super().__init__(*args, directory=work, **named)

	def log_message(self, *args):
		pass

# Two origins: the parent page's and the frame's.
servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
page, frame = (server.server_port for server in servers)

def write(name, text):
	with open(work + '/' + name, 'w') as out:
		out.write('<!DOCTYPE html><meta charset=utf-8>' + text)

# The frame's field, its caret red, with the caret before a character; a second frame page for navigation in kana input.
write('frame.html', '<body style="margin:0;font:16px/20px monospace">'
	'<input id=p value=abc style="border:0;padding:0;outline:0;caret-color:#ff0000;font:16px/20px monospace;'
	'width:200px;height:20px">')
write('frame2.html', '<body style="margin:0;font:16px/20px monospace">'
	'<input id=p value=xyz style="border:0;padding:0;outline:0;caret-color:#ff0000;font:16px/20px monospace;'
	'width:200px;height:20px">')
write('top.html', '<body style="margin:0">'
	'<iframe id=f style="border:0;display:block;width:300px;height:100px" src="http://127.0.0.1:%d/frame.html"></iframe>'
	'<input id=outer value=def style="border:0;padding:0;outline:0;font:16px/20px monospace;width:200px;height:20px">'
	'<script>addEventListener("keydown",function(e){if(e.key==="F3"){f.src="http://127.0.0.1:%d/frame2.html";}});</script>' % (frame, frame))

sys.exit(subprocess.run([work + '/test', work, 'http://127.0.0.1:%d' % page], timeout=300).returncode)
PY
rc=$?
if [ "$rc" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
exit 0
