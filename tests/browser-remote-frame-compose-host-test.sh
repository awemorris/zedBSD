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

# Three origins: the parent page's, the frame's and a frame's inside the frame's.
servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(3)]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
page, frame, third = (server.server_port for server in servers)

def write(name, text):
	with open(work + '/' + name, 'w') as out:
		out.write('<!DOCTYPE html><meta charset=utf-8>' + text)

def url(port, name):
	return 'http://127.0.0.1:%d/%s' % (port, name)

def box(ident, left, top, width, height, more=''):
	return ('id=%s style="position:absolute;left:%dpx;top:%dpx;width:%dpx;height:%dpx;padding:0;border:0;'
		'background:#eee;outline:0;font:16px/20px monospace%s"' % (ident, left, top, width, height, more))

def iframe(ident, src, left, top, width, height, more=''):
	return ('<iframe id=%s src="%s" style="position:absolute;left:%dpx;top:%dpx;width:%dpx;height:%dpx;border:0%s"></iframe>'
		% (ident, src, left, top, width, height, more))

# What a document hears, one line each, with a mark before it and the value or text of its element.
def hear(mark, types):
	return ('<script>function busy(ms){var t=Date.now();while(Date.now()-t<ms){}}'
		"['%s'].forEach(function(type){addEventListener(type,function(e){"
		"if(e.key==='Process')return;"
		"var el=e.target;var v=typeof el.value==='string'?el.value:el.textContent;"
		"var d=/^key/.test(type)?e.key:JSON.stringify(e.data);"
		"console.log('%s '+type+'@'+el.id+' '+d+' v='+v)},true)});</script>") % ("','".join(types), mark)

heard = ['compositionstart', 'compositionend', 'input', 'keydown', 'keypress', 'keyup']

# The fields of the frame of another origin that the second set of checks types into.
write('act.html', '<body style="margin:0;font:16px/20px monospace">'
	'<input %s value=xy>' % box('p', 10, 10, 200, 20) +
	'<input %s>' % box('q', 10, 40, 200, 20) +
	'<textarea %s>ab</textarea>' % box('t', 10, 70, 200, 40) +
	'<div contenteditable %s>ce</div>' % box('c', 10, 115, 200, 20) +
	'<input type=number %s>' % box('n', 10, 140, 200, 20) +
	'<input %s value=S>' % box('s', 10, 165, 200, 20) +
	'<button id=deny style="position:absolute;left:220px;top:10px;width:60px;height:20px">no</button>' +
	hear('F', heard) +
	'<script>'
	"addEventListener('compositionupdate',function(e){if(/^act:/.test(e.data))parent.postMessage(e.data.slice(4),'*')},true);"
	"addEventListener('keydown',function(e){if(e.key==='K')parent.postMessage('take','*')},true);"
	"s.addEventListener('mousedown',function(){busy(300)});"
	"deny.addEventListener('mousedown',function(e){e.preventDefault()});"
	"p.addEventListener('input',function(e){if(e.data==='Z')p.value='reset'});"
	"q.addEventListener('input',function(e){if(e.data==='W')busy(300)});"
	"console.log('F ready')</script>")

write('side.html', '<body style="margin:0"><input %s value=side>' % box('g', 10, 10, 120, 20) + hear('G', heard) +
	"<script>console.log('G ready')</script>")
write('side2.html', '<body style="margin:0"><input %s value=two>' % box('h', 10, 10, 120, 20) + hear('H', heard) +
	"<script>console.log('H ready')</script>")
write('other.html', '<body style="margin:0"><input %s value=O autofocus>' % box('o', 10, 10, 120, 20) + hear('O', heard) +
	"<script>console.log('O ready')</script>")
write('away.html', '<body style="margin:0"><input %s value=B>' % box('b', 0, 0, 100, 20) + hear('B', heard) +
	"<script>b.focus();console.log('B ready')</script>")

# The parent of the fields, which acts on what the frame asks of it.
write('acts.html', '<body style="margin:0;font:16px/20px monospace">'
	'<input %s value=A>' % box('a', 0, 0, 100, 20) +
	'<input %s value=M>' % box('m', 120, 0, 100, 20) +
	iframe('f', url(frame, 'act.html'), 20, 60, 300, 210) +
	iframe('g', url(third, 'side.html'), 20, 280, 300, 40) +
	iframe('h', url(frame, 'side2.html'), 20, 340, 300, 40) +
	hear('T', heard) +
	'<script>'
	"addEventListener('message',function(e){console.log('T message '+e.data);"
	"if(e.data==='remove')f.remove();"
	"if(e.data==='same')f.src='%s';"
	"if(e.data==='cross')f.src='other.html';"
	"if(e.data==='away')location.href='away.html';"
	"if(e.data==='take'){busy(500);a.focus()}});"
	"m.addEventListener('mousedown',function(){busy(300)});"
	'</script>' % url(frame, 'other.html'))

# A frame's page of the third origin that takes the focus and says so.
write('new.html', '<body style="margin:0;font:16px/20px monospace"><input %s value=new>' % box('p', 10, 10, 200, 20) +
	hear('N', heard) + "<script>p.focus();console.log('N ready');parent.postMessage('there','*')</script>")

# A frame whose key the parent answers by taking the focus and giving the iframe another origin's page, then moving the focus on late.
write('swap.html', '<body style="margin:0;font:16px/20px monospace">'
	'<input %s value=A>' % box('a', 0, 0, 100, 20) +
	iframe('f', url(frame, 'act.html'), 20, 60, 300, 210) +
	iframe('g', url(third, 'side.html'), 20, 280, 300, 40) +
	hear('T', heard) +
	'<script>'
	"addEventListener('message',function(e){"
	"if(e.data==='take'){a.focus();f.src='%s'}"
	"if(e.data==='there'){console.log('T busy');setTimeout(function(){busy(600);g.focus();console.log('T moved')},20)}});"
	"console.log('T ready')</script>" % url(third, 'new.html'))

# The keydown listener of a field that takes long and then moves the focus into the frame.
write('slow.html', '<body style="margin:0;font:16px/20px monospace">'
	'<input %s value=A>' % box('a', 0, 0, 100, 20) +
	iframe('f', url(frame, 'act.html'), 20, 60, 300, 210) +
	hear('T', heard) +
	"<script>a.addEventListener('keydown',function(){busy(300);f.focus()});console.log('T ready')</script>")

# The same frame where the parent is scrolled, the iframe is moved, scaled or bordered, or inside an iframe of the parent's origin.
write('scrolled.html', '<body style="margin:0;height:1000px">' + iframe('f', url(frame, 'act.html'), 20, 60, 300, 210) +
	'<script>onload=function(){scrollTo(0,30)}</script>')
write('tall.html', '<body style="margin:0;height:1000px;font:16px/20px monospace">'
	'<input %s value=xy>' % box('p', 10, 40, 200, 20) +
	'<div contenteditable %s>ce</div>' % box('c', 10, 80, 200, 20) +
	hear('F', heard) + "<script>onload=function(){scrollTo(0,30);console.log('F ready')}</script>")
write('down.html', '<body style="margin:0">' + iframe('f', url(frame, 'tall.html'), 20, 60, 300, 200))
write('moved.html', '<body style="margin:0">' +
	iframe('f', url(frame, 'act.html'), 170, 165, 300, 210, ';transform:translate(-50%,-50%)'))
write('scaled.html', '<body style="margin:0">' + iframe('f', url(frame, 'act.html'), 20, 60, 300, 200, ';transform:scale(0.5)'))
write('bordered.html', '<body style="margin:0">' +
	'<iframe id=f src="%s" style="position:absolute;left:20px;top:60px;width:300px;height:210px;border:5px solid;padding:7px"></iframe>'
	% url(frame, 'act.html'))
write('wrap.html', '<body style="margin:0">' + iframe('f', url(frame, 'act.html'), 30, 20, 260, 210))
write('wrapped.html', '<body style="margin:0">' + iframe('w', 'wrap.html', 20, 60, 320, 260))

# A frame of another origin inside the frame's page.
write('leaf.html', '<body style="margin:0;font:16px/20px monospace"><input %s value=leaf>' % box('l', 10, 10, 120, 20) +
	hear('L', heard) + "<script>console.log('L ready')</script>")
write('mid.html', '<body style="margin:0">' + iframe('i', url(third, 'leaf.html'), 10, 40, 260, 80))
write('three.html', '<body style="margin:0">' + iframe('f', url(frame, 'mid.html'), 20, 60, 300, 200))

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
