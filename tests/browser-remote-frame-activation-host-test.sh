#!/bin/sh
# Checks user activation shared between a cross-origin iframe (running in an
# agent of its own) and its top-level window: click and Enter-key propagation
# to top, sibling and unclicked isolation, five-second expiry, clearing across
# top-level navigation, single-use consumption across frame and top in either
# order, on repeated calls and when both ask at once, and isolation across
# separate views.  Also that a page hears activation only from the time it is
# shown (a page still loading, or one gone back to, takes none given before),
# keeps its sticky activation when gone back to, and that showPicker() and
# navigator.userActivation follow the shared activation.  Also that one press of
# the mouse, though it fires pointerdown and mousedown, opens one window, and that
# a local file asked for opens nothing and lets the script go on.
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
	    make -f apps/browser/linux/Makefile -j3 CC="${CC:-clang}" ${MAKE_EXTRA:-} browser >"$out/make.log" 2>&1 ||
		{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror ${CFLAGS_EXTRA:-} \
    -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib_abs" -lbrowser -Wl,-rpath,"$lib_abs" -Wl,-rpath-link,"$lib_abs" -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 - "$out" <<'PY'
import http.server, subprocess, sys, threading, time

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
		if self.path == '/slow.js':
			# Holds a page in its loading for a while.
			time.sleep(2.5)
			self.send_response(200)
			self.send_header('Content-Type', 'text/javascript')
			self.send_header('Cache-Control', 'no-store')
			self.end_headers()
			self.wfile.write(b'var slow=1;')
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
} else if (mode === 'announce') {
	b.addEventListener('click', function () {
		parent.postMessage('from-click', '*');
		console.log('F CLICKED');
	});
	window.addEventListener('message', function (e) {
		if (e.data !== 'work')
			return;
		console.log('F BUSY');
		var start = Date.now();
		while (Date.now() - start < 600) {
		}
	});
	parent.postMessage('ready', '*');
} else if (mode === 'race') {
	b.addEventListener('click', function () {
		parent.postMessage('race', '*');
		var end = performance.now() + Math.random() * 0.8;
		while (performance.now() < end) {
		}
		window.open(mainOrigin + '/popup.html?from=raceframe', '_blank', 'noopener');
		console.log('R FRAME_DONE');
	});
	console.log('F READY');
} else if (mode === 'down') {
	b.addEventListener('pointerdown', function () {
		parent.postMessage('down', '*');
		var start = Date.now();
		while (Date.now() - start < 30) {
		}
	});
	b.addEventListener('click', function () {
		window.open(mainOrigin + '/popup.html?from=downframe', '_blank', 'noopener');
		console.log('DN FRAME_DONE');
	});
	console.log('F READY');
} else if (mode === 'localfile') {
	b.addEventListener('click', function () {
		window.open('file:///nonexistent-page', '_blank', 'noopener');
		console.log('LF FRAME_AFTER');
	});
	console.log('F READY');
}
</script>
""")

# Unclicked sibling iframe page: checks showPicker() and window.open() on request.
write_file('sibling.html', r"""<body style="margin:0">
<input id=s type=file style="position:absolute;left:0;top:0;width:120px;height:30px">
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
<button id=b style="position:absolute;left:0;top:0;width:200px;height:100px">again</button>
<script>
document.getElementById('b').addEventListener('click', function () {
	navigator.clipboard.writeText('nav2').then(function () {
		console.log('NAV2 AGAIN_OK');
	}, function () {
		console.log('NAV2 AGAIN_DENIED');
	});
});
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

# The iframe of the pages below: it says it is ready and tells of its clicks.
announce = ('<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>\n'
	% url(frame_port, 'frame.html?mode=announce'))

# 11. A page still loading: A leaves for B, whose script waits on a slow script while A is still shown.
write_file('n1a.html', '<body style="margin:0">\n' + announce + """<script>
var left = false;
window.addEventListener('message', function (e) {
	if (e.data !== 'ready' || left)
		return;
	left = true;
	setTimeout(function () {
		location.href = '/n1b.html';
	}, 300);
});
</script>
""")

write_file('n1b.html', r"""<body style="margin:0">
<button id=b style="position:absolute;left:0;top:0;width:200px;height:100px">open</button>
<script>
console.log('PB START');
</script>
<script src=/slow.js></script>
<script>
document.getElementById('b').addEventListener('click', function () {
	window.open('/popup.html?from=n3', '_blank', 'noopener');
	console.log('N3 DONE');
});
window.open('/popup.html?from=n1b', '_blank', 'noopener');
console.log('PB DONE');
</script>
""")

# 12. A page gone back to: C leaves for D, whose iframe is busy when it is clicked and hears the click while D, going
# back, works in its pagehide.
write_file('n2c.html', '<body style="margin:0">\n' + announce + """<script>
var left = false;
window.addEventListener('message', function (e) {
	if (e.data !== 'ready' || left)
		return;
	left = true;
	setTimeout(function () {
		location.href = '/n2d.html';
	}, 300);
});
window.addEventListener('pageshow', function (e) {
	if (!e.persisted)
		return;
	console.log('PC PERSISTED');
	window.open('/popup.html?from=n2c', '_blank', 'noopener');
	console.log('PC DONE');
});
</script>
""")

write_file('n2d.html', '<body style="margin:0">\n' + announce + """<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'ready')
		return;
	setTimeout(function () {
		document.getElementById('f1').contentWindow.postMessage('work', '*');
		setTimeout(function () {
			history.back();
		}, 250);
	}, 300);
});
window.addEventListener('pagehide', function () {
	console.log('PD HIDE');
	var start = Date.now();
	while (Date.now() - start < 800) {
	}
});
</script>
""")

# 13. Sticky activation of a page gone back to, clicked through its iframe (click=1) or not (click=0).
write_file('n4e.html', '<body style="margin:0">\n' + announce + """<script>
var click = new URLSearchParams(location.search).get('click') === '1';
var left = false;
window.addEventListener('message', function (e) {
	if (left || e.data !== (click ? 'from-click' : 'ready'))
		return;
	left = true;
	setTimeout(function () {
		location.href = '/n4f.html';
	}, 300);
});
window.addEventListener('pageshow', function (e) {
	if (e.persisted)
		console.log('PE HBA ' + navigator.userActivation.hasBeenActive);
});
console.log('PE LOADED');
</script>
""")

write_file('n4f.html', r"""<body style="margin:0">
<script>
window.addEventListener('load', function () {
	setTimeout(function () {
		history.back();
	}, 300);
});
</script>
""")

# 14. Both the iframe and top open a window after one click, 400 times over.
write_file('r1.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'race')
		return;
	window.open('/popup.html?from=racetop', '_blank', 'noopener');
	console.log('R TOP_DONE');
});
</script>
""" % url(frame_port, 'frame.html?mode=race&main=' + main_origin))

# 15. showPicker() after the click's activation has been used up.
write_file('p1.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<select id=s style="position:absolute;left:0;top:120px;width:120px;height:30px"><option>one</option></select>
<input id=d type=date style="position:absolute;left:0;top:170px;width:160px;height:30px">
<script>
function probe(name, id) {
	try {
		document.getElementById(id).showPicker();
		console.log('P1 ' + name + ' SHOWN');
	} catch (err) {
		console.log('P1 ' + name + ' ' + err.name);
	}
}
window.addEventListener('message', function (e) {
	if (e.data !== 'from-click')
		return;
	window.open('/popup.html?from=p1', '_blank', 'noopener');
	probe('SELECT', 's');
	probe('DATE', 'd');
	console.log('P1 DONE');
});
</script>
""" % url(frame_port, 'frame.html?mode=click'))

# 16. navigator.userActivation of top, whose iframe alone is clicked.
write_file('a1.html', '<body style="margin:0">\n' + announce + """<script>
window.addEventListener('message', function (e) {
	if (e.data === 'ready')
		console.log('A1 BEFORE ' + navigator.userActivation.hasBeenActive);
	if (e.data === 'from-click')
		console.log('A1 AFTER ' + navigator.userActivation.hasBeenActive);
});
</script>
""")

# 17. The iframe asks top at its pointerdown and opens at its click: one press, one window.
write_file('m1.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
<script>
window.addEventListener('message', function (e) {
	if (e.data !== 'down')
		return;
	window.open('/popup.html?from=downtop', '_blank', 'noopener');
	console.log('DN TOP_DONE');
});
</script>
""" % url(frame_port, 'frame.html?mode=down&main=' + main_origin))

# 18. Top alone opens at its button's pointerdown and at its click.
write_file('m2.html', r"""<body style="margin:0">
<button id=b style="position:absolute;left:0;top:0;width:200px;height:100px">open</button>
<script>
var b = document.getElementById('b');
b.addEventListener('pointerdown', function () {
	window.open('/popup.html?from=pointerdown', '_blank', 'noopener');
	console.log('PO DOWN');
});
b.addEventListener('click', function () {
	window.open('/popup.html?from=click', '_blank', 'noopener');
	console.log('PO CLICK');
});
console.log('PO READY');
</script>
""")

# 19. A local file asked for by top: nothing opens, and the click's activation is used up.
write_file('lf.html', r"""<body style="margin:0">
<button id=b style="position:absolute;left:0;top:0;width:200px;height:100px">open</button>
<script>
document.getElementById('b').addEventListener('click', function () {
	window.open('file:///nonexistent-page', '_blank', 'noopener');
	console.log('LF ACTIVE ' + navigator.userActivation.isActive);
	window.open('/popup.html?from=afterfile', '_blank', 'noopener');
	console.log('LF DONE');
});
console.log('LF READY');
</script>
""")

# 20. A local file asked for by the iframe: nothing opens, and its script goes on.
write_file('lff.html', """<body style="margin:0">
<iframe id=f1 src="%s" style="position:absolute;left:0;top:0;width:200px;height:100px;border:0"></iframe>
""" % url(frame_port, 'frame.html?mode=localfile'))

result = subprocess.run([work + '/test', str(main_port), str(frame_port), str(third_port)],
	timeout=300)
sys.exit(result.returncode)
PY
rc=$?
if [ "$rc" -ne 0 ]; then
	echo "$name: FAIL"
fi
exit "$rc"
