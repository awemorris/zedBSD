#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-foreign-scheme-host-test.c against it, from the top of the
# tree, with its pages from a server on the loopback.
# Last line: PASS or FAIL.
#   sh tests/browser-foreign-scheme-host-test.sh [WORK_DIR]
# LIB_DIR names another build of libbrowser to test (nothing is built then).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-foreign-scheme}
mkdir -p "$out" || exit 1
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
if [ -n "${LIB_DIR:-}" ]; then
	lib=$LIB_DIR
else
	lib=$PWD/build/browser-linux/lib
	make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
		{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror ${TEST_CFLAGS:-} \
    -Iapps/keiland/include -I. tests/browser-foreign-scheme-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (test build)"; exit 1; }
timeout 300 /usr/bin/python3 -I - "$out/test" <<'PY'
import http.server
import subprocess
import sys
import threading

MAIL = "mailto:a@example.com?subject=x"
HEAD = ("<!DOCTYPE html><meta charset=utf-8><title>start</title><style>*{margin:0;padding:0}a,button{display:block;width:300px;height:200px}</style>"
        "<script>addEventListener('beforeunload',function(){console.log('beforeunload')})</script>")
PAGES = {
    "link.html": "<a href='%s'>x</a>" % MAIL,
    "tel.html": "<a href='TEL:123'>x</a>",
    "href.html": "<button onclick=\"location.href='%s'\">x</button>" % MAIL,
    "replace.html": "<button onclick=\"location.replace('some-app://open/1')\">x</button>",
    "get.html": "<form action='%s'><input type=hidden name=a value=1><button>x</button></form>" % MAIL,
    "post.html": "<form method=post action='%s'><input type=hidden name=a value=1><button>x</button></form>" % MAIL,
    "blank.html": "<a target=_blank href='%s'>x</a>" % MAIL,
    "open.html": "<button onclick=\"window.open('%s')\">x</button>" % MAIL,
    "window.html": "<button onclick=\"window.open('about:blank')\">x</button>",
    "parse.html": "<script>location.href='%s'</script><p>more</p><script>document.title='whole'</script>" % MAIL,
}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = (HEAD + PAGES.get(self.path[1:], "")).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
sys.exit(subprocess.call([sys.argv[1], "http://127.0.0.1:%d/" % server.server_port]))
PY
