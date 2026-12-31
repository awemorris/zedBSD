#!/bin/sh
# Downloads in a real window of browser-linux (weston's X11 backend on Xvfb),
# with a new HOME and a server on this machine: a clicked attachment is saved
# in $HOME/Downloads with the page left as it is; a tab opened only for a
# download goes, as does a popup window; Ctrl+Q with a download still going
# asks first (Esc keeps browsing, Quit ends the program and leaves no file);
# the card of the downloads shows as one begins, gives way to that question,
# is closed by a press beside it which the page still gets, and its button
# cancels a download, which leaves no file; and a start page that is a
# download shows about:blank, in the dark appearance.  A download is kept
# going by a shim that waits as its ".part" file is closed.  Pictures of the
# screen with the card are left in the run's directory (card-*.png).
# Last line: browser-shell-download-host-test: PASS or FAIL ...
#   SESSION_SH=path/to/session.sh BROWSER=path/to/browser sh tests/browser-shell-download-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-shell-download}
name=browser-shell-download-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
run=$(mktemp -d "$work/run.XXXXXX") || exit 1
mkdir "$run/home" "$run/second"

cat > "$run/slow-part.c" <<'EOT'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Waits before a ".part" file is closed, so that its download stays going. */
int
fclose(FILE *stream)
{
	static int (*real)(FILE *);
	char link[64];
	char path[4096];
	ssize_t length;

	if (real == NULL)
		real = (int (*)(FILE *))dlsym(RTLD_NEXT, "fclose");
	snprintf(link, sizeof(link), "/proc/self/fd/%d", fileno(stream));
	length = readlink(link, path, sizeof(path) - 1);
	if (length > 5) {
		path[length] = '\0';
		if (strcmp(path + length - 5, ".part") == 0 && strstr(path, "slow") != NULL)
			sleep(6);
	}
	return real(stream);
}
EOT
${CC:-clang} -shared -fPIC -O1 -o "$run/slow-part.so" "$run/slow-part.c" -ldl || { echo "$name: FAIL (shim)"; exit 1; }

cat > "$run/server.py" <<'EOT'
import http.server, sys, threading

PAGE = b"""<!doctype html><meta charset=utf-8>
<style>body { margin: 0 } a { display: block; width: 400px; height: 60px; background: #ccc; border-bottom: 2px solid #000 }</style>
<a href="/file" onclick="stays('file')">file</a>
<a href="/other" target="_blank">other</a>
<a href="#" onclick="window.open('/popup', '_blank', 'width=400,height=300'); return false">popup</a>
<a href="/slow">slow</a>
<script>
function stays(what) { setTimeout(function () { console.log('stays ' + what); }, 1500); }
console.log('ready');
</script>
"""


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        headers = [('Content-Type', 'text/html; charset=utf-8')]
        body = PAGE
        if self.path != '/page.html':
            stem = self.path.strip('/')
            headers = [('Content-Type', 'application/octet-stream'), ('Content-Disposition', 'attachment; filename=%s.bin' % stem)]
            body = (stem.encode() + b'\n') * 2000
        self.send_response(200)
        for key, value in headers:
            self.send_header(key, value)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
server.daemon_threads = True
with open(sys.argv[1], 'w') as handle:
    handle.write('%d\n' % server.server_address[1])
server.serve_forever()
EOT

session=${SESSION_SH:?the script that starts and stops a weston session}
sname=dl$$
server=
pid=
timeout 90 sh $session start x11 $sname > "$run/session.log" 2>&1 || { cat "$run/session.log"; echo "$name: FAIL no session"; exit 1; }
. build/tmp/browser-linux-session-$sname/session.env
export XDG_RUNTIME_DIR WAYLAND_DISPLAY DISPLAY
trap '[ -n "$pid" ] && kill -TERM $pid 2>/dev/null; [ -n "$server" ] && kill -TERM $server 2>/dev/null; sh $session stop $sname > /dev/null 2>&1' EXIT
/usr/bin/python3 -I "$run/server.py" "$run/port" &
server=$!
n=100
while [ $n -gt 0 ] && [ ! -s "$run/port" ]; do sleep 0.1; n=$((n-1)); done
port=$(cat "$run/port")
base=http://127.0.0.1:$port
downloads=$run/home/Downloads
log=$run/first.out
bad=

# Waits up to 20 s for a line of the program's output to hold a text.
saw() {
	n=200
	while [ $n -gt 0 ]; do
		grep -aqF -- "$1" "$log" && return 0
		sleep 0.1; n=$((n-1))
	done
	return 1
}
# Waits up to 20 s for the program to end.
ended() {
	n=200
	while [ $n -gt 0 ] && kill -0 $pid 2>/dev/null; do sleep 0.1; n=$((n-1)); done
	! kill -0 $pid 2>/dev/null
}
# Clicks at a place of the page.
click() {
	xdotool mousemove $((WINDOW_X+$1)) $((WINDOW_Y+$2)); sleep 0.3; xdotool click 1
}
# Checks a downloaded file against what the server sends.
same() {
	yes "$2" | head -n 2000 | cmp -s - "$downloads/$1" || bad="$bad $3"
}
# The last line written of the card, and the number of lines holding a text.
card_line() {
	grep -a 'ZBROWSER DOWNLOADS card=' "$log" | tail -n 1
}
count() {
	grep -acF -- "$1" "$log"
}
# Waits up to 20 s for more lines holding a text than a number.
saw_more() {
	n=200
	while [ $n -gt 0 ]; do
		[ "$(count "$1")" -gt "$2" ] && return 0
		sleep 0.1; n=$((n-1))
	done
	return 1
}
# A field of a line (name=value).
field() {
	printf '%s\n' "$1" | sed -n "s/.* $2=\([0-9]*\).*/\1/p"
}
start() {
	HOME=$1 XDG_DATA_HOME= XDG_CONFIG_HOME= KEILAND_APPEARANCE=$3 KL_LOG_TEXT=1 KEILAND_AUDIO=null LD_PRELOAD="$run/slow-part.so" \
	    timeout 120 "$browser" "$2" > "$log" 2> "$log.err" &
	pid=$!
}

start "$run/home" "$base/page.html" light
if saw 'CONSOLE level=0 ready'; then
	sleep 1
	click 200 30
	saw 'state=done' || bad="$bad done"
	saw 'CONSOLE level=0 stays file' || bad="$bad stays"
	same file.bin file attachment
	click 200 92
	saw 'ZBROWSER TAB close index=0 count=1' || bad="$bad tab"
	saw 'ZBROWSER DOWNLOAD id=2 state=done' || bad="$bad tab-done"
	same other.bin other other
	sleep 0.5
	click 200 154
	saw 'ZBROWSER WINDOW close id=1' || bad="$bad popup"
	same popup.bin popup popup-file
	sleep 0.5

	# A download still going: Ctrl+Q asks, and Esc keeps browsing.
	click 200 216
	saw 'ZBROWSER DOWNLOAD id=4 state=going' || bad="$bad going"
	sleep 0.5

	# The card shows at the top right, beside the page's links.
	line=$(card_line)
	case $line in
	*card=shown*) ;;
	*) bad="$bad card-shown" ;;
	esac
	[ "$(field "$line" y)" = 8 ] && [ "$(field "$line" width)" = 360 ] && [ "$(field "$line" x)" -gt 400 ] || bad="$bad card-place"
	import -window root "$run/card-going.png" 2>> "$run/import.log" || bad="$bad shot"
	xdotool key ctrl+q
	saw 'ZBROWSER QUIT asked' || bad="$bad ask"
	sleep 0.5
	kill -0 $pid 2>/dev/null || bad="$bad alive"

	# The question takes the card's place.
	case $(card_line) in
	*card=hidden*) ;;
	*) bad="$bad card-gives-way" ;;
	esac
	xdotool key Escape
	saw 'ZBROWSER QUIT hidden reason=answered' || bad="$bad keep"
	saw 'ZBROWSER DOWNLOAD id=4 state=done' || bad="$bad slow-done"
	same slow.bin slow slow

	# The end of it shows the card again; a press beside the card closes it, and the page has the press too.
	sleep 0.5
	case $(card_line) in
	*card=shown*) ;;
	*) bad="$bad card-end" ;;
	esac
	hidden=$(count 'card=hidden')
	click 200 30
	saw_more 'card=hidden' "$hidden" || bad="$bad card-outside"
	saw 'ZBROWSER DOWNLOAD id=5 state=done' || bad="$bad card-press"
	same 'file (1).bin' file card-file

	# The card's button cancels a download on its way, which leaves no file.
	click 200 216
	saw 'ZBROWSER DOWNLOAD id=6 state=going' || bad="$bad going-cancel"
	sleep 0.5
	line=$(card_line)
	cx=$(field "$line" x); cy=$(field "$line" y); cw=$(field "$line" width)
	click $((cx + cw - 20)) $((cy + 28))
	saw 'ZBROWSER DOWNLOAD id=6 state=canceled' || bad="$bad canceled"
	sleep 0.5
	import -window root "$run/card-canceled.png" 2>> "$run/import.log" || bad="$bad shot2"
	[ -z "$(ls "$downloads" | grep -F 'slow (1)')" ] || bad="$bad canceled-left"
	[ -z "$(ls "$downloads" | grep -F '.part')" ] || bad="$bad canceled-part"

	# Again, and Quit ends the program, which leaves no file of it.
	click 200 216
	saw 'ZBROWSER DOWNLOAD id=7 state=going' || bad="$bad going2"
	sleep 0.5
	xdotool key ctrl+q
	n=100
	while [ $n -gt 0 ] && [ "$(grep -ac 'ZBROWSER QUIT asked' "$log")" -lt 2 ]; do sleep 0.1; n=$((n-1)); done
	line=$(grep -a 'ZBROWSER QUIT asked' "$log" | tail -n 1)
	quit=${line##* quit=}
	qx=$(echo "$quit" | cut -d, -f1); qy=$(echo "$quit" | cut -d, -f2)
	qw=$(echo "$quit" | cut -d, -f3); qh=$(echo "$quit" | cut -d, -f4)
	sleep 0.8
	click $((qx + qw / 2)) $((qy + qh / 2))
	ended || bad="$bad quit"
	wait $pid || bad="$bad quit-rc"
	pid=
	[ -z "$(ls "$downloads" | grep -F 'slow (1)')" ] || bad="$bad left"
	[ -z "$(ls "$downloads" | grep -F '.part')" ] || bad="$bad part"
else
	bad="$bad ready"
fi

# A start page that is a download: the window stays on about:blank.
log=$run/second.out
downloads=$run/second/Downloads
start "$run/second" "$base/first" dark
saw 'ZBROWSER DOWNLOAD id=1 state=done' || bad="$bad first-done"
saw 'path=about:blank' || bad="$bad blank"
same first.bin first first-file
sleep 1
case $(card_line) in
*card=shown*) ;;
*) bad="$bad card-first" ;;
esac
import -window root "$run/card-dark.png" 2>> "$run/import.log" || bad="$bad shot3"
kill -0 $pid 2>/dev/null || bad="$bad blank-alive"
click 600 400
xdotool key ctrl+q
ended || bad="$bad blank-quit"
pid=

echo "$name: run $run"
if [ -z "$bad" ]; then
	echo "$name: PASS"
	exit 0
fi
grep -a 'DOWNLOAD\|QUIT\|TAB\|WINDOW\|ERROR\|CONSOLE' "$run/first.out" | tail -n 30
grep -a 'DOWNLOAD\|QUIT\|TAB\|WINDOW\|ERROR\|URL\|NAVIGATE' "$run/second.out" 2>/dev/null | tail -n 15
tail -n 5 "$run/first.out.err"
echo "$name: FAIL$bad"
exit 1
