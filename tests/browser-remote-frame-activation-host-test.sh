#!/bin/sh
# Checks user activation shared between a cross-origin iframe (running in an
# agent of its own) and its top-level window: click and Enter-key propagation
# to top, sibling and unclicked isolation, five-second expiry, clearing across
# top-level navigation, single-use consumption across frame and top in either
# order and on repeated calls, and isolation across separate views.
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-remote-frame-activation-host-test.c against it, from the top
# of the tree.  Last line: browser-remote-frame-activation-host-test: PASS or FAIL.
#   sh tests/browser-remote-frame-activation-host-test.sh [BUILD_DIR]
# CFLAGS_EXTRA and MAKE_EXTRA reach the compiler of the test and the make of
# the library (a sanitizer), LIB_DIR a build of the library made elsewhere.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-remote-frame-activation-host-test
out=${1:-build/tmp/browser-remote-frame-activation}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=${LIB_DIR:-build/browser-linux/lib}
case $lib in
/*) lib_abs=$lib ;;
*) lib_abs=$root/$lib ;;
esac
if [ -z "${LIB_DIR:-}" ]; then
	ZEDBSD_DIRECT_PYTHON=1 TMPDIR="$root/build/tmp" \
	    make -f apps/browser/linux/Makefile -j4 CC="${CC:-clang}" ${MAKE_EXTRA:-} browser >"$out/make.log" 2>&1 ||
		{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror ${CFLAGS_EXTRA:-} \
    -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib_abs" -lbrowser -Wl,-rpath,"$lib_abs" -Wl,-rpath-link,"$lib_abs" -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 - "$out" <<'PY'
import http.server, subprocess, sys, threading

work = sys.argv[1]
v1_ready = threading.Event()

class Handler(http.server.SimpleHTTPRequestHandler):
	def __init__(self, *args, **named):
		super().__init__(*args, directory=work, **named)

	def do_GET(self):
		if self.path == '/signal_v1':
			v1_ready.set()
			self.send_response(200)
			self.send_header('Content-Type', 'text/plain')
			self.send_header('Cache-Control', 'no-store')
			self.end_headers()
			self.wfile.write(b'ok')
			return
		if self.path == '/wait_v1':
			v1_ready.wait(10.0)
			self.send_response(200)
			self.send_header('Content-Type', 'text/plain')
			self.send_header('Cache-Control', 'no-store')
			self.end_headers()
			self.wfile.write(b'go')
			return
		super().do_GET()

	def log_message(self, *args):
		pass

# Three origins: the top page, the primary cross-origin iframe, and a third-origin sibling.
servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(3)]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
main_port, frame_port, third_port = (server.server_port for server in servers)

def write_file(filename, html):
	with open(work + '/' + filename, 'w') as out:
		out.write('<!DOCTYPE html><meta charset=utf-8>' + html)

def url(port, filename):
	return 'http://127.0.0.1:%d/%s' % (port, filename)

# Target page for window.open calls.
write_file('popup.html', '<p>popup</p>')

# Primary cross-origin iframe page driven by ?mode=...
write_file('frame.html', r"""<body style="margin:0">
<button id=b style="position:absolute;left:0;top:0;width:200px;height:100px">act</button>
<script>
var params = new URLSearchParams(location.search);
var mode = params.get('mode') || 'click';
var mainOrigin = params.get('main') || '';
var b = document.getElementById('b');
if (mode === 'click') {
	b.addEventListener('click', function () {
		parent.postMessage('from-click', '*');
	});
	console.log('F READY');
} else if (mode === 'key') {
	window.addEventListener('focus', function () { b.focus(); });
	b.addEventListener('keydown', function (e) {
		if (e.key === 'Enter')
			parent.postMessage('from-key', '*');
	});
	b.focus();
	parent.postMessage('key-ready', '*');
} else if (mode === 'noclick') {
	parent.postMessage('no-click', '*');
} else if (mode === 'open_then_msg') {
	b.addEventListener('click', function () {
		window.open(mainOrigin + '/popup.html?from=frame1', '_blank', 'noopener');
		parent.postMessage('top-open', '*');
	});
	console.log('F READY');
} else if (mode === 'msg_then_open') {
	b.addEventListener('click', function () {
		parent.postMessage('top-open-first', '*');
	});
	window.addEventListener('message', function (e) {
		if (e.data === 'frame-open-second') {
			window.open(mainOrigin + '/popup.html?from=frame2', '_blank', 'noopener');
			console.log('TF FRAME_DONE');
		}
	});
	console.log('F READY');
} else if (mode === 'sibling_click') {
	b.addEventListener('click', function () {
		parent.postMessage('sib-clicked', '*');
	});
	parent.postMessage('ready:click', '*');
}
</script>
""")

# Unclicked sibling iframe page: checks showPicker() and window.open() on request.
write_file('sibling.html', r"""<body style="margin:0">
<select id=s style="position:absolute;left:0;top:0;width:120px;height:30px"><option>one</option></select>
<script>
var params = new URLSearchParams(location.search);
var id = params.get('id') || 'unknown';
var mainOrigin = params.get('main') || '';
window.addEventListener('message', function (e) {
	if (e.data !== 'probe')
		return;
	window.open(mainOrigin + '/popup.html?from=' + id, '_blank', 'noopener');
	try {
		document.getElementById('s').showPicker();
		console.log('SIB ' + id + ' ACTIVE');
	} catch (err) {
		console.log('SIB ' + id + ' INACTIVE ' + err.name);
	}
	parent.postMessage('done:' + id, '*');
});
parent.postMessage('ready:' + id, '*');
</script>
""")

main_origin = 'http://127.0.0.1:%d' % main_port

# 1. Click in cross-origin iframe -> top clipboard + open.
write_file('click.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'from-click')
		return;
	navigator.clipboard.writeText('click-ok').then(function () {
		console.log('CLICK CLIP_OK');
		window.open('/popup.html?from=click', '_blank', 'noopener');
		console.log('CLICK DONE');
	}, function () {
		console.log('CLICK CLIP_DENIED');
		window.open('/popup.html?from=click', '_blank', 'noopener');
		console.log('CLICK DONE');
	});
});
</script>
""" % url(frame_port, 'frame.html?mode=click'))

# 2. Enter key in cross-origin iframe -> top clipboard + open.
write_file('key.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data === 'key-ready') {
		document.getElementById('f1').focus();
		navigator.clipboard.writeText('before-key').then(function () {
			console.log('KEY BEFORE_OK');
			console.log('KEY FOCUSED');
		}, function () {
			console.log('KEY BEFORE_DENIED');
			console.log('KEY FOCUSED');
		});
		return;
	}
	if (e.data === 'from-key') {
		navigator.clipboard.writeText('key-ok').then(function () {
			console.log('KEY CLIP_OK');
			window.open('/popup.html?from=key', '_blank', 'noopener');
			console.log('KEY DONE');
		}, function () {
			console.log('KEY CLIP_DENIED');
			window.open('/popup.html?from=key', '_blank', 'noopener');
			console.log('KEY DONE');
		});
	}
});
</script>
""" % url(frame_port, 'frame.html?mode=key'))

# 3. Clicked iframe + three unclicked siblings (cross-origin, same-cluster, same-origin child of top).
write_file('siblings.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:150px;height:80px;border:0"></iframe>
<iframe id=f2 src="%s" style="position:absolute;left:160px;top:0;width:150px;height:80px;border:0"></iframe>
<iframe id=f3 src="%s" style="position:absolute;left:0;top:90px;width:150px;height:80px;border:0"></iframe>
<iframe id=f4 src="%s" style="position:absolute;left:160px;top:90px;width:150px;height:80px;border:0"></iframe>
<script>
var readySet = {};
var doneSet = {};
window.addEventListener('message', function (e) {
	if (typeof e.data === 'string' && e.data.indexOf('ready:') === 0) {
		readySet[e.data] = true;
		if (Object.keys(readySet).length === 4)
			console.log('SIB ALL_READY');
		return;
	}
	if (e.data === 'sib-clicked') {
		document.getElementById('f2').contentWindow.postMessage('probe', '*');
		document.getElementById('f3').contentWindow.postMessage('probe', '*');
		document.getElementById('f4').contentWindow.postMessage('probe', '*');
		return;
	}
	if (typeof e.data === 'string' && e.data.indexOf('done:') === 0) {
		doneSet[e.data] = true;
		if (Object.keys(doneSet).length === 3) {
			navigator.clipboard.writeText('top-check').then(function () {
				console.log('SIB TOP_OK');
				console.log('SIB ALL_DONE');
			}, function () {
				console.log('SIB TOP_DENIED');
				console.log('SIB ALL_DONE');
			});
		}
	}
});
</script>
""" % (
	url(frame_port, 'frame.html?mode=sibling_click'),
	url(third_port, 'sibling.html?id=cross&main=' + main_origin),
	url(frame_port, 'sibling.html?id=same_cluster&main=' + main_origin),
	url(main_port, 'sibling.html?id=same_top&main=' + main_origin),
))

# 4. Message without click.
write_file('noclick.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'no-click')
		return;
	navigator.clipboard.writeText('no').then(function () {
		console.log('NOCLICK CLIP_OK');
		window.open('/popup.html?from=noclick', '_blank', 'noopener');
		console.log('NOCLICK DONE');
	}, function () {
		console.log('NOCLICK CLIP_DENIED');
		window.open('/popup.html?from=noclick', '_blank', 'noopener');
		console.log('NOCLICK DONE');
	});
});
</script>
""" % url(frame_port, 'frame.html?mode=noclick'))

# 5. Expiry after six seconds.
write_file('expiry.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'from-click')
		return;
	navigator.clipboard.writeText('now').then(function () {
		console.log('EXPIRY NOW_OK');
	}, function () {
		console.log('EXPIRY NOW_DENIED');
	});
	setTimeout(function () {
		navigator.clipboard.writeText('late').then(function () {
			console.log('EXPIRY LATE_OK');
			window.open('/popup.html?from=late', '_blank', 'noopener');
			console.log('EXPIRY LATE_DONE');
		}, function () {
			console.log('EXPIRY LATE_DENIED');
			window.open('/popup.html?from=late', '_blank', 'noopener');
			console.log('EXPIRY LATE_DONE');
		});
	}, 6000);
});
</script>
""" % url(frame_port, 'frame.html?mode=click'))

# 6. Top navigation clears previous page's activation.
write_file('nav1.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'from-click')
		return;
	navigator.clipboard.writeText('nav1').then(function () {
		console.log('NAV1 OK');
		location.href = '/nav2.html';
	}, function () {
		console.log('NAV1 DENIED');
		location.href = '/nav2.html';
	});
});
</script>
""" % url(frame_port, 'frame.html?mode=click'))

write_file('nav2.html', r"""<body style="margin:0">
<script>
navigator.clipboard.writeText('nav2').then(function () {
	console.log('NAV2 OK');
	window.open('/popup.html?from=nav2', '_blank', 'noopener');
	console.log('NAV2 DONE');
}, function () {
	console.log('NAV2 DENIED');
	window.open('/popup.html?from=nav2', '_blank', 'noopener');
	console.log('NAV2 DONE');
});
</script>
""")

# 7. Frame opens, then top tries to open.
write_file('consume_ft.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'top-open')
		return;
	window.open('/popup.html?from=top2', '_blank', 'noopener');
	navigator.clipboard.writeText('after-ft').then(function () {
		console.log('FT CLIP_OK');
		console.log('FT DONE');
	}, function () {
		console.log('FT CLIP_DENIED');
		console.log('FT DONE');
	});
});
</script>
""" % url(frame_port, 'frame.html?mode=open_then_msg&main=' + main_origin))

# 8. Top opens, then frame tries to open.
write_file('consume_tf.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'top-open-first')
		return;
	window.open('/popup.html?from=top1', '_blank', 'noopener');
	document.getElementById('f1').contentWindow.postMessage('frame-open-second', '*');
});
</script>
""" % url(frame_port, 'frame.html?mode=msg_then_open&main=' + main_origin))

# 9. Top opens twice after one iframe click.
write_file('consume_tt.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'from-click')
		return;
	window.open('/popup.html?from=first', '_blank', 'noopener');
	window.open('/popup.html?from=second', '_blank', 'noopener');
	console.log('TT DONE');
});
</script>
""" % url(frame_port, 'frame.html?mode=click'))

# 10. Two concurrent views: activation in view 1 must not leak to view 2.
write_file('other_v1.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'from-click')
		return;
	navigator.clipboard.writeText('v1').then(function () {
		console.log('V1 CLIP_OK');
		fetch('/signal_v1');
	}, function () {
		console.log('V1 CLIP_DENIED');
		fetch('/signal_v1');
	});
});
</script>
""" % url(frame_port, 'frame.html?mode=click'))

write_file('other_v2.html', r"""<body style="margin:0">
<script>
console.log('V2 READY');
fetch('/wait_v1').then(function () {
	return navigator.clipboard.writeText('v2');
}).then(function () {
	console.log('V2 CLIP_OK');
	window.open('/popup.html?from=v2', '_blank', 'noopener');
	console.log('V2 DONE');
}, function () {
	console.log('V2 CLIP_DENIED');
	window.open('/popup.html?from=v2', '_blank', 'noopener');
	console.log('V2 DONE');
});
</script>
""")

result = subprocess.run([work + '/test', str(main_port), str(frame_port), str(third_port)],
	timeout=180)
sys.exit(result.returncode)
PY
rc=$?
if [ "$rc" -ne 0 ]; then
	echo "$name: FAIL"
fi
exit "$rc"
