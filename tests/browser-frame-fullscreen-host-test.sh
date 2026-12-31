#!/bin/sh
# Checks full screen asked from a document in an iframe: the permissions
# (allow, allowfullscreen, Permissions-Policy, the chain of iframes), enter
# and leave with each document's fullscreenElement and change events, a
# request without a press, a finger's tap, and an iframe that is removed or
# navigates while fullscreen.  The frames of another origin run in agents of their own
# (--threads).
# Last line: browser-frame-fullscreen-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-fullscreen-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-fullscreen}
name=browser-frame-fullscreen-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" <<'PY'
import http.server, subprocess, sys, threading

browser, work = sys.argv[1:3]

# The frame's document: a button that enters and leaves, and what it sees told to the console.
FRAME = '''<!DOCTYPE html><meta charset=utf-8><body style="margin:0">
<div id=d style="background:#eee;width:100%;height:120px"><button id=b style="width:200px;height:40px">go</button></div>
<script>
var params = new URLSearchParams(location.search), me = params.get('n') || 'F', act = params.get('act') || '';
function say(text) { console.log('FS ' + me + ' ' + text); }
say('enabled ' + document.fullscreenEnabled);
document.addEventListener('fullscreenchange', function () {
	var element = document.fullscreenElement;
	say('change ' + (element ? element.id : 'null'));
	if (element && act === 'remove') parent.postMessage('remove', '*');
	if (element && act === 'nav') location.href = 'blank.html';
});
function ask() { d.requestFullscreen().then(function () { say('resolved'); }, function (error) { say('refused ' + error.message); }); }
b.onclick = function () { if (document.fullscreenElement) document.exitFullscreen(); else ask(); };
if (act === 'timer') setTimeout(ask, 50);
if (act === 'down') b.onpointerdown = ask;
if (act === 'cancel') b.onpointercancel = ask;
var child = params.get('child');
if (child) {
	var inner = document.createElement('iframe');
	inner.id = 'inner';
	inner.setAttribute('allowfullscreen', '');
	inner.style.cssText = 'display:block;border:0;width:300px;height:130px';
	inner.src = child;
	document.body.insertBefore(inner, document.body.firstChild);
}
</script>
'''

class Handler(http.server.SimpleHTTPRequestHandler):
	def __init__(self, *args, **named):
		super().__init__(*args, directory=work, **named)

	def log_message(self, *args):
		pass

	def end_headers(self):
		if 'deny' in self.path:
			self.send_header('Permissions-Policy', 'fullscreen=()')
		super().end_headers()

servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
for server in servers:
	threading.Thread(target=server.serve_forever, daemon=True).start()
port, other = (server.server_port for server in servers)
here = 'http://127.0.0.1:%d' % port
there = 'http://localhost:%d' % other

for file in ('frame.html', 'deny.html'):
	open(work + '/' + file, 'w').write(FRAME)
open(work + '/blank.html', 'w').write('<!DOCTYPE html><body>left')

TOP = '''<!DOCTYPE html><meta charset=utf-8><body style="margin:0">
<style>iframe { display: block; border: 0; width: 400px; height: 130px; }</style>
%s
<script>
function say(text) { console.log('FS TOP ' + text); }
say('enabled ' + document.fullscreenEnabled);
document.addEventListener('fullscreenchange', function (event) {
	var element = document.fullscreenElement;
	say('change ' + (element ? element.id : 'null') + ' at ' + (event.target === document ? 'document' : event.target.id) + ' w=' + innerWidth);
});
addEventListener('keydown', function (event) { if (event.key === 's') say('state ' + document.fullscreenElement + ' w=' + innerWidth); });
addEventListener('message', function (event) { if (event.data === 'remove') { document.getElementById('f').remove(); say('removed ' + document.fullscreenElement); } });
</script>
'''

def page(file, frames):
	open(work + '/' + file, 'w').write(TOP % frames)

def run(file, keys, extra=()):
	command = [browser, '--run', '--threads', '--settle-ms=400', '--screen=1600x900', '--width=800', '--height=600']
	command += list(extra) + ['--key=' + keys if keys else '--key=x', here + '/' + file]
	result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=100)
	text = result.stdout.decode('utf-8', 'replace')
	return [line[line.index('FS ') + 3:].strip() for line in text.splitlines() if 'FS ' in line]

failures = []

def check(label, got, want):
	if got != want:
		failures.append(label)
		print(label)
		print('  got ', got)
		print('  want', want)

# The permissions: each iframe says whether full screen is enabled in it.
def frame_src(origin, name, extra=''):
	return '%s/frame.html?n=%s%s' % (origin, name, extra)

cases = [
	('a', here, '', 'true'),
	('b', here, 'allowfullscreen', 'true'),
	('c', here, 'allow="fullscreen"', 'true'),
	('d', here, 'allow="fullscreen \'none\'"', 'false'),
	('e', there, '', 'false'),
	('f', there, 'allowfullscreen', 'true'),
	('g', there, 'allow="fullscreen"', 'true'),
	('h', there, 'allow="fullscreen \'self\'"', 'false'),
	('i', there, 'allow="fullscreen %s"' % there, 'true'),
	('j', there, 'allow="fullscreen \'none\'" allowfullscreen', 'false'),
	('k', there, 'allow="camera" allowfullscreen', 'true'),
	('l', there, 'sandbox="allow-scripts"', 'false'),
	('m', here, 'sandbox="allow-scripts"', 'false'),
]
for start in range(0, len(cases), 5):
	group = cases[start:start + 5]
	page('perm%d.html' % start, ''.join('<iframe src="%s" %s></iframe>' % (frame_src(origin, name), attributes)
		for name, origin, attributes, _ in group))
	got = sorted(line for line in run('perm%d.html' % start, '') if ' enabled ' in line and not line.startswith('TOP'))
	check('permissions %d' % start, got, sorted('%s enabled %s' % (name, value) for name, _, _, value in group))

# A chain that is cut in the middle, and one that is not.
import urllib.parse
def nested(outer, attributes, label, want):
	inner = frame_src(here, 'in' + label)
	page('nest%s.html' % label, '<iframe src="%s&child=%s" %s></iframe>' % (frame_src(outer, 'out' + label),
		urllib.parse.quote(inner, safe=''), attributes))
	got = sorted(line for line in run('nest%s.html' % label, '') if ' enabled ' in line and not line.startswith('TOP'))
	check('nested %s' % label, got, sorted(want))

nested(there, 'allowfullscreen', 'Y', ['outY enabled true', 'inY enabled true'])
nested(there, '', 'N', ['outN enabled false', 'inN enabled false'])

# The headers of the parent and of the frame.
page('deny-top.html', '<iframe src="%s" allowfullscreen></iframe>' % frame_src(here, 'p'))
got = sorted(line for line in run('deny-top.html', '') if ' enabled ' in line)
check('parent header', got, ['TOP enabled false', 'p enabled false'])
page('head.html', '<iframe src="%s/deny.html?n=q" allowfullscreen></iframe>' % here)
got = sorted(line for line in run('head.html', '') if ' enabled ' in line)
check('frame header', got, ['TOP enabled true', 'q enabled false'])

# Enter, leave by the button; enter again and leave by Escape.
def events(lines):
	return [line for line in lines if ' enabled ' not in line]

for label, origin in (('same', here), ('other', there)):
	page(label + '.html', '<iframe id=f src="%s" allow="fullscreen"></iframe>' % frame_src(origin, 'F'))
	got = events(run(label + '.html', 'press@20:20,press@20:20,press@20:20,Escape'))
	enter = ['TOP change f at f w=1600', 'F change d', 'F resolved']
	leave = ['TOP change null at f w=800', 'F change null']
	check(label + ' enter and leave', sorted(got), sorted(enter + leave + enter + leave))
	check(label + ' order', [line for line in got if line.startswith('TOP')], [enter[0], leave[0], enter[0], leave[0]])

# A frame of a frame of another origin: every document hears of it, and all of them leave.
page('deep.html', '<iframe id=f src="%s&child=%s" allow="fullscreen"></iframe>' % (frame_src(there, 'M'),
	urllib.parse.quote(frame_src(here, 'I'), safe='')))
got = events(run('deep.html', 'press@20:20,press@20:20'))
check('deep', sorted(got), sorted(['TOP change f at f w=1600', 'M change inner', 'I change d', 'I resolved',
	'TOP change null at f w=800', 'M change null', 'I change null']))

# A finger's tap lets the frame ask, by itself and after the finger's own events.
finger = 'touch:1,20,20,down;touch:1,20,20,up'
for label in ('same', 'other'):
	for steps in ('tap:1,20,20', finger + ';tap:1,20,20'):
		got = events(run(label + '.html', '', ['--steps=' + steps]))
		check('%s %s' % (label, steps), sorted(got), sorted(['TOP change f at f w=1600', 'F change d', 'F resolved']))

# A finger that only went down, or was taken away, does not: it may be a scroll.
for act, steps in (('down', 'touch:1,20,20,down'), ('cancel', 'touch:1,20,20,down;touch:1,20,20,cancel')):
	page(act + '.html', '<iframe id=f src="%s" allow="fullscreen"></iframe>' % frame_src(there, 'F', '&act=' + act))
	got = events(run(act + '.html', '', ['--steps=' + steps]))
	check('finger ' + act, got, ['F refused Permissions check failed'])

# A request with no press of the person, and one with no permission.
page('timer.html', '<iframe id=f src="%s" allow="fullscreen"></iframe>' % frame_src(there, 'F', '&act=timer'))
got = events(run('timer.html', ''))
check('no press', got, ['F refused Permissions check failed'])
page('nope.html', '<iframe id=f src="%s"></iframe>' % frame_src(there, 'F'))
got = events(run('nope.html', 'press@20:20'))
check('no permission', got, ['F refused Disallowed by permissions policy'])

# The iframe removed, or the frame navigating, while fullscreen: the window comes back and the top holds nothing.
for label, origin in (('same', here), ('other', there)):
	page('remove-%s.html' % label, '<iframe id=f src="%s" allow="fullscreen"></iframe>' % frame_src(origin, 'F', '&act=remove'))
	got = [line for line in events(run('remove-%s.html' % label, 'press@20:20,s')) if line.startswith('TOP')]
	# The change at the document is told as the element goes, before the window's size comes back.
	check(label + ' removed', got, ['TOP change f at f w=1600', 'TOP removed null', 'TOP change null at document w=1600',
		'TOP state null w=800'])
	page('nav-%s.html' % label, '<iframe id=f src="%s" allow="fullscreen"></iframe>' % frame_src(origin, 'F', '&act=nav'))
	got = [line for line in events(run('nav-%s.html' % label, 'press@20:20')) if line.startswith('TOP')]
	check(label + ' navigated', got, ['TOP change f at f w=1600', 'TOP change null at f w=800'])

sys.exit(1 if failures else 0)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
