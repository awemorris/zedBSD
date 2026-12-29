#!/bin/sh
# Checks the focus_left callback: Tab past the last element of a page, or
# Shift+Tab past its first, tells the program once, through iframes of the
# page's origin and of another.
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-focus-leave-host-test.c against it, from the top of the tree.
# Last line: browser-focus-leave-host-test: PASS or FAIL.
#   sh tests/browser-focus-leave-host-test.sh [BUILD_DIR]
# CFLAGS_EXTRA and MAKE_EXTRA reach the compiler of the test and the make of
# the library (a sanitizer), LIB_DIR a build of the library made elsewhere.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-focus-leave-host-test
out=${1:-build/tmp/browser-focus-leave}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=${LIB_DIR:-build/browser-linux/lib}
if [ -z "${LIB_DIR:-}" ]; then
	make -f apps/browser/linux/Makefile -j4 CC="${CC:-clang}" ${MAKE_EXTRA:-} browser >"$out/make.log" 2>&1 ||
		{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
case $lib in
/*) ;;
*) lib=$root/$lib ;;
esac
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror ${CFLAGS_EXTRA:-} \
    -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

XDG_DATA_HOME=$out /usr/bin/python3 -I - "$out" <<'PY'
import http.server, subprocess, sys, threading

work = sys.argv[1]

class Handler(http.server.SimpleHTTPRequestHandler):
	def __init__(self, *args, **named):
		super().__init__(*args, directory=work, **named)

	def log_message(self, *args):
		pass

# Two origins: the page's and the frame's.
servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
page, frame = (server.server_port for server in servers)

# Each document writes the elements that take the focus and its window losing and regaining it.
hear = ("<script>document.addEventListener('focus',function(e){if(e.target.id)console.log('focus '+e.target.id)},true);"
	"addEventListener('blur',function(e){if(e.target===window)console.log('window blur')});"
	"addEventListener('focus',function(e){if(e.target===window)console.log('window focus')});</script>")
ready = "<script>addEventListener('load',function(){console.log('ready')})</script>"

def write(name, text):
	with open(work + '/' + name, 'w') as out:
		out.write('<!DOCTYPE html><meta charset=utf-8>' + text)

def iframe(port, name):
	return '<iframe src="http://127.0.0.1:%d/%s"></iframe>' % (port, name)

write('two.html', hear + '<input id=a><input id=b>' + ready)
write('empty.html', hear + '<p>nothing' + ready)
write('cancel.html', hear + '<input id=a><script>addEventListener("keydown",function(e){if(e.key==="Tab")e.preventDefault()},true)</script>' + ready)
write('inner.html', hear + '<input id=f>')
write('nothing.html', hear + '<p>nothing')
write('same.html', hear + '<input id=a>' + iframe(page, 'inner.html') + ready)
write('last.html', hear + '<input id=a>' + iframe(frame, 'inner.html') + ready)
write('first.html', hear + iframe(frame, 'inner.html') + '<input id=b>' + ready)
write('hollow.html', hear + '<input id=a>' + iframe(frame, 'nothing.html') + ready)

sys.exit(subprocess.run([work + '/test', 'http://127.0.0.1:%d/' % page], timeout=600).returncode)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
