#!/bin/sh
# Checks clipboard shortcuts (select-all, copy, cut and paste) in an iframe of
# another origin, which runs in an agent of its own: form controls, editing
# hosts, document selections, password and read-only guards, immediate,
# deferred and unanswered clipboard callbacks, input ordering while waiting,
# lifecycle transitions while waiting, keydown preventDefault, async API
# refusal, and main-document behavior.
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-remote-frame-clipboard-host-test.c against it, from the top of
# the tree.  Last line: browser-remote-frame-clipboard-host-test: PASS or FAIL.
#   sh tests/browser-remote-frame-clipboard-host-test.sh [BUILD_DIR]
# CFLAGS_EXTRA and MAKE_EXTRA reach the compiler of the test and the make of
# the library (a sanitizer), LIB_DIR a build of the library made elsewhere.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-remote-frame-clipboard-host-test
out=${1:-build/tmp/browser-remote-frame-clipboard}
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

class Handler(http.server.SimpleHTTPRequestHandler):
	def __init__(self, *args, **named):
		super().__init__(*args, directory=work, **named)

	def log_message(self, *args):
		pass

# Three origins: the main page's, the primary cross-origin iframe's, and a third origin for cross-origin frame moves.
servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(3)]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
main_port, frame_port, third_port = (server.server_port for server in servers)

def write_file(filename, html):
	with open(work + '/' + filename, 'w') as out:
		out.write('<!DOCTYPE html><meta charset=utf-8>' + html)

def url(port, filename):
	return 'http://127.0.0.1:%d/%s' % (port, filename)

# The primary cross-origin iframe page with controls, editing host, plain text, password, read-only field, and probes.
write_file('frame.html', r"""<body style="margin:0;font:16px/20px monospace">
<input id=inp value="hello world" style="position:absolute;left:10px;top:10px;width:240px;height:20px;padding:0;border:0">
<input id=inp2 value="" style="position:absolute;left:10px;top:35px;width:240px;height:20px;padding:0;border:0">
<textarea id=ta style="position:absolute;left:10px;top:60px;width:240px;height:40px;padding:0;border:0">line1
line2</textarea>
<div id=ce contenteditable style="position:absolute;left:10px;top:105px;width:240px;height:24px"><b>bold</b> text</div>
<input id=pw type=password value="s3cr3t" style="position:absolute;left:10px;top:135px;width:240px;height:20px;padding:0;border:0">
<input id=ro value="locked" readonly style="position:absolute;left:10px;top:160px;width:240px;height:20px;padding:0;border:0">
<p id=doc style="position:absolute;left:10px;top:185px;width:240px;height:20px;margin:0">frame document text</p>
<button id=rd style="position:absolute;left:10px;top:210px;width:100px;height:20px">read</button>
<input id=pbox value="keep" style="position:absolute;left:120px;top:210px;width:130px;height:20px;padding:0;border:0">
<button id=sw_a style="position:absolute;left:255px;top:10px;width:40px;height:30px">A</button>
<button id=sw_b style="position:absolute;left:255px;top:10px;width:40px;height:30px;display:none">B</button>
<script>
var blockKeys = false;
var swapArmed = false;
var clickA = 0;
var clickB = 0;
addEventListener('keydown', function (e) {
	if (e.key === 'F2') {
		e.preventDefault();
		console.log('F STATE inp=' + JSON.stringify(inp.value) +
			' inp2=' + JSON.stringify(inp2.value) +
			' ta=' + JSON.stringify(ta.value) +
			' ce_text=' + JSON.stringify(ce.textContent) +
			' ce_html=' + JSON.stringify(ce.innerHTML) +
			' ro=' + JSON.stringify(ro.value) +
			' pbox=' + JSON.stringify(pbox.value) +
			' sw_a=' + clickA +
			' sw_b=' + clickB);
		return;
	}
	if (e.key === 'F3') {
		e.preventDefault();
		inp.value = 'hello world';
		inp2.value = '';
		ta.value = 'line1\nline2';
		ce.innerHTML = '<b>bold</b> text';
		pbox.value = 'keep';
		blockKeys = false;
		console.log('F RESET');
		return;
	}
	if (e.key === 'F4') {
		e.preventDefault();
		ce.innerHTML = '';
		inp.value = '';
		inp2.value = '';
		ta.value = '';
		console.log('F CLEARED');
		return;
	}
	if (e.key === 'F6') {
		e.preventDefault();
		blockKeys = !blockKeys;
		console.log('F BLOCK=' + (blockKeys ? '1' : '0'));
		return;
	}
	if (e.key === 'F7') {
		e.preventDefault();
		swapArmed = true;
		clickA = 0;
		clickB = 0;
		sw_a.style.display = 'block';
		sw_b.style.display = 'none';
		console.log('F SWAP_ARMED');
		return;
	}
	if (e.key === 'F8') {
		e.preventDefault();
		swapArmed = false;
		clickA = 0;
		clickB = 0;
		sw_a.style.display = 'block';
		sw_b.style.display = 'none';
		console.log('F SWAP_RESET');
		return;
	}
	if (blockKeys && (e.ctrlKey || e.key === 'Copy' || e.key === 'Cut' || e.key === 'Paste' || e.key === 'Insert' || e.key === 'Delete')) {
		e.preventDefault();
	}
}, true);
pbox.addEventListener('paste', function (e) {
	console.log('F PASTE_PREVENT plain=' + JSON.stringify(e.clipboardData.getData('text/plain')));
	e.preventDefault();
});
inp.addEventListener('input', function () {
	if (inp.value === '!')
		console.log('F GOT_BANG');
	if (inp.value === 'ONE!')
		console.log('F GOT_ONE_BANG');
});
inp.addEventListener('paste', function () {
	if (swapArmed) {
		swapArmed = false;
		sw_a.style.display = 'none';
		sw_b.style.display = 'block';
		console.log('F SWAPPED');
	}
});
sw_a.addEventListener('click', function () {
	clickA++;
});
sw_b.addEventListener('click', function () {
	clickB++;
});
rd.addEventListener('click', function () {
	if (!navigator.clipboard || typeof navigator.clipboard.readText !== 'function') {
		console.log('F READTEXT_REJECTED unavailable');
		return;
	}
	navigator.clipboard.readText().then(
		function (t) { console.log('F READTEXT_OK ' + JSON.stringify(t)); },
		function (err) { console.log('F READTEXT_REJECTED ' + (err && err.name ? err.name : String(err))); }
	);
});
console.log('F READY');
</script>
""")

# Secondary page on the same cross-origin server (for same-origin frame navigation while paste waits).
write_file('other.html', """<body style="margin:0;font:16px/20px monospace">
<input id=alt value="alt" style="position:absolute;left:10px;top:10px;width:240px;height:20px;padding:0;border:0">
<script>
addEventListener('keydown', function (e) {
	if (e.key === 'F2') {
		e.preventDefault();
		console.log('O STATE alt=' + JSON.stringify(alt.value));
	}
}, true);
console.log('O READY');
</script>
""")

# Page on the third origin (for cross-origin agent move while paste waits).
write_file('third.html', """<body style="margin:0;font:16px/20px monospace">
<input id=th value="third" style="position:absolute;left:10px;top:10px;width:240px;height:20px;padding:0;border:0">
<script>
addEventListener('keydown', function (e) {
	if (e.key === 'F2') {
		e.preventDefault();
		console.log('H STATE th=' + JSON.stringify(th.value));
	}
}, true);
console.log('H READY');
</script>
""")

# Main page hosting the cross-origin iframe plus main-document controls and lifecycle action buttons.
write_file('main.html', ("""<body style="margin:0;font:16px/20px monospace">
<input id=topinp value="topval" style="position:absolute;left:10px;top:10px;width:160px;height:20px;padding:0;border:0">
<p id=topdoc style="position:absolute;left:180px;top:10px;width:200px;height:20px;margin:0">main document text</p>
<button id=b_same style="position:absolute;left:10px;top:35px;width:70px;height:20px">same</button>
<button id=b_cross style="position:absolute;left:85px;top:35px;width:70px;height:20px">cross</button>
<button id=b_rm style="position:absolute;left:160px;top:35px;width:70px;height:20px">rm</button>
<button id=b_re style="position:absolute;left:235px;top:35px;width:70px;height:20px">re</button>
<button id=b_sel style="position:absolute;left:310px;top:35px;width:70px;height:20px">sel</button>
<iframe id=f src="%s" style="position:absolute;left:20px;top:70px;width:300px;height:250px;border:0"></iframe>
<script>
var FRAME_URL = %r;
var OTHER_URL = %r;
var THIRD_URL = %r;
b_same.addEventListener('click', function () {
	var f = document.getElementById('f');
	if (f) f.src = OTHER_URL;
});
b_cross.addEventListener('click', function () {
	var f = document.getElementById('f');
	if (f) f.src = THIRD_URL;
});
b_rm.addEventListener('click', function () {
	var f = document.getElementById('f');
	if (f) f.remove();
	console.log('T REMOVED');
});
b_re.addEventListener('click', function () {
	var old = document.getElementById('f');
	if (old) old.remove();
	var f = document.createElement('iframe');
	f.id = 'f';
	f.src = FRAME_URL;
	f.style.cssText = 'position:absolute;left:20px;top:70px;width:300px;height:250px;border:0';
	document.body.appendChild(f);
});
b_sel.addEventListener('click', function () {
	var s = getSelection ? getSelection().toString() : '';
	console.log('T SEL=' + JSON.stringify(s) + ' topinp=' + JSON.stringify(topinp.value));
});
addEventListener('keydown', function (e) {
	if (e.key === 'F5') {
		e.preventDefault();
		var s = getSelection ? getSelection().toString() : '';
		console.log('T STATE topinp=' + JSON.stringify(topinp.value) + ' sel=' + JSON.stringify(s));
	}
}, true);
topinp.addEventListener('input', function () {
	if (topinp.value === '!')
		console.log('T GOT_BANG');
});
console.log('T READY');
</script>
""" % (url(frame_port, 'frame.html'),
       url(frame_port, 'frame.html'),
       url(frame_port, 'other.html'),
       url(third_port, 'third.html'))))

sys.exit(subprocess.run([work + '/test', url(main_port, 'main.html')], timeout=300).returncode)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
