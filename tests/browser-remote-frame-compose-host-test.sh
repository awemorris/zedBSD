#!/bin/sh
# Checks an input method's text in an iframe of another origin, which runs in
# an agent of its own: what the program's text input is told of the field
# there (its target, caret, value around it and session), the composed and
# the committed text reaching it, and nothing of it reaching the parent's
# page or the field of another session.
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-remote-frame-compose-host-test.c against it, from the top of
# the tree.  Last line: browser-remote-frame-compose-host-test: PASS or FAIL.
#   sh tests/browser-remote-frame-compose-host-test.sh [BUILD_DIR]
# CFLAGS_EXTRA and MAKE_EXTRA reach the compiler of the test and the make of
# the library (a sanitizer), LIB_DIR a build of the library made elsewhere.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-remote-frame-compose-host-test
out=${1:-build/tmp/browser-remote-frame-compose}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=${LIB_DIR:-build/browser-linux/lib}
if [ -z "${LIB_DIR:-}" ]; then
	make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" ${MAKE_EXTRA:-} browser >"$out/make.log" 2>&1 ||
		{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror ${CFLAGS_EXTRA:-} \
    -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$root/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

# The frame's page: fields and an editing host, a password, each writing what it hears to the console.
cat > "$out/frame.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body style="margin:0;font:16px/20px monospace">
<input id=p value=xy style="position:absolute;left:10px;top:10px;width:200px;height:20px;padding:0;border:0;background:#eee;outline:0;font:16px/20px monospace">
<textarea id=t style="position:absolute;left:10px;top:40px;width:200px;height:40px;padding:0;border:0;background:#eee;outline:0;font:16px/20px monospace"></textarea>
<input id=w type=password value=secret style="position:absolute;left:10px;top:120px;width:200px;height:20px;padding:0;border:0;outline:0;font:16px/20px monospace">
<script>
['compositionstart','compositionupdate','compositionend','beforeinput','textInput','input','keydown','keypress','keyup'].forEach(function (type) {
	addEventListener(type, function (e) {
		if (e.key === 'Process')
			return;
		var t = type + '@' + e.target.id;
		if (/^key/.test(type))
			t += ' ' + e.key;
		else
			t += ' ' + JSON.stringify(e.data);
		if (typeof e.target.value === 'string')
			t += ' v=' + e.target.value;
		console.log('F ' + t);
	}, true);
});
console.log('F ready');
</script>
HTML

# A frame's page with an iframe of its own origin, whose script sets the value while it is composed.
cat > "$out/inner.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body style="margin:0">
<input id=o value=A style="position:absolute;left:10px;top:10px;width:120px;height:20px;padding:0;border:0">
<iframe style="position:absolute;left:10px;top:60px;width:300px;height:60px;border:0" srcdoc="<body style='margin:0'><input id=p value=xy style='position:absolute;left:10px;top:10px;width:120px;height:20px;padding:0;border:0'><script>var n=0;p.addEventListener('input',function(){if(n++<1)p.value='xy'})</script>"></iframe>
<script>
addEventListener('input', function (e) { console.log('F input@' + e.target.id + ' v=' + e.target.value); }, true);
console.log('F ready');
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

# Two origins: the parent page's, and the frame's.
servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
page, frame = (server.server_port for server in servers)

def top(name, src, extra):
	with open(work + '/' + name, 'w') as out:
		out.write('<!DOCTYPE html><meta charset=utf-8><body style="margin:0;font:16px/20px monospace">'
			'<input id=a value=A style="position:absolute;left:0;top:0;width:100px;height:20px;padding:0;border:0;background:#ddd">'
			'<iframe id=f src="http://127.0.0.1:%d/%s" style="position:absolute;left:20px;top:60px;border:0;width:300px;height:200px"></iframe>'
			'%s'
			'<script>'
			"var f=document.getElementById('f');"
			"addEventListener('message',function(e){console.log('T message '+e.data)});"
			"addEventListener('blur',function(){console.log('T blur active='+(document.activeElement&&document.activeElement.id))});"
			"['compositionstart','compositionupdate','compositionend','beforeinput','input','keydown','keyup'].forEach(function(type){"
			"  document.addEventListener(type,function(e){console.log('T '+type+'@'+e.target.id+' '+(e.key||JSON.stringify(e.data))+' v='+e.target.value)},true);"
			'});'
			'</script>' % (frame, src, extra))

top('top.html', 'frame.html', '')
top('nest.html', 'inner.html', '')

# The same origin's iframe whose script sets the value each time, then the frame of another origin below it.
top('two.html', 'frame.html',
	'<iframe id=d style="position:absolute;left:20px;top:280px;width:300px;height:60px;border:0" '
	'srcdoc="<body style=\'margin:0\'><input id=p value=xy style=\'position:absolute;left:10px;top:10px;width:120px;height:20px;padding:0;border:0\'>'
	'<script>var n=0;p.addEventListener(\'input\',function(){if(n++<3)p.value=\'xy\'})</script>"></iframe>')

sys.exit(subprocess.run([work + '/test', 'http://127.0.0.1:%d/' % page], timeout=600).returncode)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
