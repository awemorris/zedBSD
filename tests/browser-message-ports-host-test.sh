#!/bin/sh
# Checks the ports of a MessageEvent: a frozen array, the same one at every
# reading, whether a script made the event or a window, a MessagePort, a
# BroadcastChannel or a Worker delivered it.  The constructor copies what its
# init's iterable gives, and refuses what is no sequence of ports; the list a
# page transfers is left as it was, and a delivery runs no iterator of the
# page's.
# Last line: browser-message-ports-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-message-ports-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-message-ports-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-message-ports.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/worker.js" <<'EOT'
onmessage = function (e) {
	var c = new MessageChannel();
	postMessage('worker got = ' + [Object.isFrozen(e.ports), e.ports.length, e.ports === e.ports].join());
	e.ports[0].postMessage('back', []);
	postMessage('with port', [c.port1]);
};
EOT
cat > "$work/test.html" <<'EOT'
<!doctype html><meta charset=utf-8><script>
function say(t) { console.log('CASE ' + t); }
function tell(n, e) { say(n + ' = ' + [Object.isFrozen(e.ports), e.ports.length, e.ports === e.ports, Array.isArray(e.ports)].join()); }
function thrown(f) { try { f(); return 'no error'; } catch (e) { return e.name; } }
function init(ports) { return thrown(function () { new MessageEvent('x', { ports: ports }); }); }
// The events a script makes.
var c = new MessageChannel(), given = [c.port1, c.port2], made = new MessageEvent('x', { ports: given });
tell('made with two', made);
say('made is a copy = ' + [made.ports !== given, made.ports[0] === c.port1, made.ports[1] === c.port2, Object.isFrozen(given)].join());
given.length = 0;
say('the list given changes = ' + made.ports.length);
tell('made with none', new MessageEvent('x'));
tell('made with an empty list', new MessageEvent('x', { ports: [] }));
tell('made with a Set', new MessageEvent('x', { ports: new Set([c.port1]) }));
say('a number = ' + init(3));
say('null = ' + init(null));
say('undefined = ' + init(undefined));
say('no iterator = ' + init({}));
say('not ports = ' + init([{}]));
(function () {
	'use strict';
	say('a write = ' + thrown(function () { made.ports[0] = 1; }));
	say('a push = ' + thrown(function () { made.ports.push(1); }));
})();
// The events that are delivered.
addEventListener('message', function (e) { tell('window ' + e.data, e); });
var sender = new BroadcastChannel('p'), hearer = new BroadcastChannel('p');
hearer.onmessage = function (e) { tell('broadcast', e); };
sender.postMessage(1);
var d = new MessageChannel(), list = [new MessageChannel().port1], windowList = [new MessageChannel().port1];
d.port2.onmessage = function (e) { tell('port ' + e.data, e); };
d.port1.postMessage('plain');
d.port1.postMessage('carries', list);
say('the transfer list stays = ' + [list.length, Object.isFrozen(list)].join());
postMessage('plain', '*');
postMessage('carries', '*', windowList);
say('the window transfer list stays = ' + [windowList.length, Object.isFrozen(windowList)].join());
var worker = new Worker('worker.js'), z = new MessageChannel();
worker.onmessage = function (e) { if (e.data === 'with port') tell('worker with port', e); else say(e.data); };
z.port2.onmessage = function (e) { tell('port ' + e.data, e); };
worker.postMessage(1, [z.port1]);
// An array's iterator that the page changed is not run by a delivery.
setTimeout(function () {
	var real = Array.prototype[Symbol.iterator], walked = 0, heard = 0, q = new MessageChannel();
	Array.prototype[Symbol.iterator] = function () { walked++; return real.call(this); };
	q.port1.postMessage('walk');
	walked = 0;
	q.port2.onmessage = function () { heard++; };
	setTimeout(function () { say('iterators a delivery ran = ' + heard + ' ' + walked); say('end'); }, 300);
}, 700);
</script>
EOT
cat > "$work/want" <<'EOT'
CASE a number = TypeError
CASE a push = TypeError
CASE a write = TypeError
CASE broadcast = true,0,true,true
CASE end
CASE iterators a delivery ran = 1 0
CASE made is a copy = true,true,true,false
CASE made with a Set = true,1,true,true
CASE made with an empty list = true,0,true,true
CASE made with none = true,0,true,true
CASE made with two = true,2,true,true
CASE no iterator = TypeError
CASE not ports = TypeError
CASE null = TypeError
CASE port back = true,0,true,true
CASE port carries = true,1,true,true
CASE port plain = true,0,true,true
CASE the list given changes = 2
CASE the transfer list stays = 1,false
CASE the window transfer list stays = 1,false
CASE undefined = no error
CASE window carries = true,1,true,true
CASE window plain = true,0,true,true
CASE worker got = true,1,true
CASE worker with port = true,1,true,true
EOT
cat > "$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, work = sys.argv[1], sys.argv[2]


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=work))
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
result = subprocess.run([browser, '--run', '--threads', '--settle-ms=3000', 'http://127.0.0.1:%d/test.html' % server.server_address[1]],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
text = result.stdout.decode('utf-8', 'replace')
with open(work + '/out', 'w') as stream:
    stream.write(text)
with open(work + '/got', 'w') as stream:
    stream.writelines(line + '\n' for line in sorted(text.splitlines()) if line.startswith('CASE '))
PY

/usr/bin/python3 -I "$work/run.py" "$browser" "$work"
if diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
