#!/bin/sh
# Checks an input method's text that is on its way while the page ends the
# composing it was made for: a script sets the value, moves the focus or
# makes the field anew, or a press goes elsewhere, in a field of the page
# and of its iframes of the same and of another origin.  Nothing of the late
# text is taken, and the next composing works.
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-compose-late-host-test.c against it, from the top of the
# tree.  Last line: browser-compose-late-host-test: PASS or FAIL.
#   sh tests/browser-compose-late-host-test.sh [BUILD_DIR]
# LIB_DIR is a build of the library made elsewhere.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
name=browser-compose-late-host-test
out=${1:-build/tmp/browser-compose-late}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=${LIB_DIR:-build/browser-linux/lib}
if [ -z "${LIB_DIR:-}" ]; then
	make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" browser >"$out/make.log" 2>&1 ||
		{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$root/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

# The fields' page: the field (?kind=) and another one below it, what the script does once the second text is composed (?how=), and the values on the console each time they change.
cat > "$out/field.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body style="margin:0">
<style>#t,#b{position:absolute;left:10px;width:200px;height:20px;padding:0;border:0;outline:0;background:#eee;font:16px/20px monospace;white-space:pre}#t{top:10px}#b{top:60px}</style>
<script>
var how = /how=(\w+)/.exec(location.search)[1], kind = /kind=(\w+)/.exec(location.search)[1];
document.write({input: '<input id=t value=xy>', textarea: '<textarea id=t>xy</textarea>', host: '<div id=t contenteditable>xy</div>'}[kind] + '<input id=b value=B>');
var t = document.getElementById('t'), b = document.getElementById('b'), last = '', acted = 0;
function value(e) { return e.value === undefined ? e.textContent : e.value; }
function act() {
	if (how === 'value') {
		t.value = 'new';
	} else if (how === 'focus') {
		b.focus();
	} else if (how === 'again') {
		var made = t.cloneNode(true);
		if (kind !== 'host')
			made.value = t.value;
		t.replaceWith(made);
		t = made;
		/* An iframe's document is laid out for the question, so that the new field is one the focus can go to. */
		t.getClientRects();
		t.focus();
	}
}
addEventListener('input', function (e) {
	if (acted || value(t) !== 'xyかん')
		return;
	acted = 1;
	setTimeout(act, 50);
}, true);
setInterval(function () {
	var now = 'S t=' + value(t) + ' b=' + value(b);
	if (now !== last)
		console.log(now);
	last = now;
}, 50);
</script>
HTML

/usr/bin/python3 - "$out" <<'PY'
import http.server, subprocess, sys, threading

work = sys.argv[1]

class Handler(http.server.SimpleHTTPRequestHandler):
	def __init__(self, *args, **named):
		super().__init__(*args, directory=work, **named)

	def log_message(self, *args):
		pass

# Two origins: the page's, and the other iframe's.
servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
page, frame = (server.server_port for server in servers)

# The pages that hold the fields' page in an iframe at the same place.
for name, port in (('same.html', page), ('other.html', frame)):
	with open(work + '/' + name, 'w') as out:
		out.write('<!DOCTYPE html><meta charset=utf-8><body style="margin:0"><script>'
			"document.write('<iframe src=\"http://127.0.0.1:%d/field.html' + location.search + '\" "
			"style=\"position:absolute;left:0;top:0;width:300px;height:200px;border:0\"></iframe>')</script>" % port)

sys.exit(subprocess.run([work + '/test', 'http://127.0.0.1:%d/' % page], timeout=600).returncode)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
