#!/bin/sh
# Checks BroadcastChannel among the windows of a page: a message goes to the
# other channels of its name in the window and in the frames of the origin, in
# later tasks and in the order the channels were made, with a copy for each made
# in the receiver's window; not to the channel that sent it, a closed one, one
# made after the call, one of another name or a frame of another origin.  A
# frame that is sent to another origin and back answers its parent over one, and
# the errors are the standard ones.
# Last line: browser-broadcast-channel-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-broadcast-channel-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-broadcast-channel}
name=browser-broadcast-channel-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/index.html" <<'EOT'
<!doctype html><meta charset=utf-8><body><pre id=out></pre><script>
function say(t) { console.log('SAY ' + t); out.textContent += 'SAY ' + t + '\n'; }
function hear(name, mark) {
  var c = new BroadcastChannel(name);
  c.addEventListener('message', function (e) { say(mark + ' ' + JSON.stringify(e.data)); });
  return c;
}
function err(f) { try { f(); return 'no error'; } catch (e) { return e.name + ' ' + (e instanceof DOMException); } }
function frame(src, then) { var f = document.createElement('iframe'); f.onload = then || null; f.src = src; document.body.append(f); return f; }
var there = location.origin.replace('127.0.0.1', 'localhost');
// The names, the errors and what a channel is.
var P = BroadcastChannel.prototype, c = new BroadcastChannel(12);
say([c.name, String(c), c instanceof EventTarget, c.onmessage, c.onmessageerror, BroadcastChannel.length, P.postMessage.length].join());
say(Object.keys(P).sort().join());
say(err(function () { new BroadcastChannel(); }));
say(err(function () { BroadcastChannel('x'); }));
say(err(function () { c.postMessage(); }));
say(err(function () { c.postMessage(function () { }); }));
say(err(function () { c.postMessage(Symbol()); }));
c.close(); c.close();
say(err(function () { c.postMessage(1); }));
// One window: the order, the sender, the names, a channel that closes and one that is late.
var a = hear('own', 'a'), b = hear('own', 'b'), other = hear('else', 'else'), shut = hear('own', 'shut'), d = hear('own', 'd');
a.postMessage(1);
shut.close();
b.postMessage(2);
hear('own', 'late');
say('sent');
setTimeout(function () {
  // Each channel has a copy of its own of a message that holds more than plain data.
  var v = { m: new Map([[1, 2]]), t: new Date(5), b: new Uint8Array([7, 8]).buffer }, first = null;
  var x = new BroadcastChannel('copy'), y = new BroadcastChannel('copy');
  v.self = v;
  y.onmessage = x.onmessage = function (e) {
    var g = e.data;
    say([this.name, e.type, e.origin === origin, e.source, e.ports.length, g !== v && g !== first, g.self === g, g.m instanceof Map && g.m.get(1), g.t.getTime(), new Uint8Array(g.b)[1]].join());
    first = g;
  };
  new BroadcastChannel('copy').postMessage(v);
  v.m.clear();
  setTimeout(frames1, 300);
}, 300);
function frames1() {
  var up = new BroadcastChannel('frames');
  up.onmessage = function (e) { say('up ' + e.data); if (e.data === 'ready') up.postMessage(new Map([['k', 'v']])); };
  // A frame of another origin hears nothing and is not heard.
  frame(there + '/foreign.html', function () { frame('child.html', function () { setTimeout(hop, 500); }); });
}
function hop() {
  // A frame that goes to another origin first and is sent back here answers under the name it was given.
  var c = new BroadcastChannel('state-1');
  c.onmessage = function (e) { c.close(); say('answer ' + e.data.payload); say('end'); };
  frame(there + '/hop?state-1');
}
</script>
EOT
cat > "$work/child.html" <<'EOT'
<!doctype html><script>
var c = new BroadcastChannel('frames');
c.onmessage = function (e) { c.postMessage(e.data instanceof Map && e.origin === origin ? 'own Map ' + e.data.get('k') : 'other ' + e.data); };
c.postMessage('ready');
</script>
EOT
cat > "$work/foreign.html" <<'EOT'
<!doctype html><script>
var c = new BroadcastChannel('frames');
c.onmessage = function (e) { new BroadcastChannel('frames').postMessage('foreign'); };
c.postMessage('foreign');
</script>
EOT
cat > "$work/answer.html" <<'EOT'
<!doctype html><script>
var c = new BroadcastChannel(location.search.slice(1));
c.postMessage({ v: 1, payload: location.hash });
c.close();
</script>
EOT
cat > "$work/want.txt" <<'EOT'
SAY 12,[object BroadcastChannel],true,,,1,1
SAY close,name,onmessage,onmessageerror,postMessage
SAY TypeError false
SAY TypeError false
SAY TypeError false
SAY DataCloneError true
SAY DataCloneError true
SAY InvalidStateError true
SAY sent
SAY b 1
SAY d 1
SAY a 2
SAY d 2
SAY copy,message,true,,0,true,true,2,5,8
SAY copy,message,true,,0,true,true,2,5,8
SAY up ready
SAY up own Map v
SAY answer #code
SAY end
EOT

# Two origins of one server: 127.0.0.1 and localhost.  With SERVE=1 it stays, for a look with another browser.
cat > "$work/run.py" <<'PY'
import functools, http.server, os, subprocess, sys, threading

browser, work = sys.argv[1], sys.argv[2]


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if not self.path.startswith('/hop?'):
            return super().do_GET()
        self.send_response(302)
        self.send_header('Location', 'http://127.0.0.1:%d/answer.html?%s#code' % (port, self.path[5:]))
        self.send_header('Content-Length', '0')
        self.end_headers()


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=work))
server.daemon_threads = True
port = server.server_address[1]
if os.environ.get('SERVE') == '1':
    print('http://127.0.0.1:%d/index.html' % port, flush=True)
    server.serve_forever()
threading.Thread(target=server.serve_forever, daemon=True).start()
result = subprocess.run([browser, '--run', '--threads', '--follow=1', '--settle-ms=6000', 'http://127.0.0.1:%d/index.html' % port],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
text = result.stdout.decode('utf-8', 'replace')
with open(work + '/out.txt', 'w') as stream:
    stream.write(text)
with open(work + '/got.txt', 'w') as stream:
    stream.writelines(line + '\n' for line in text.splitlines() if line.startswith('SAY '))
PY

/usr/bin/python3 -I "$work/run.py" "$browser" "$work"
if diff "$work/want.txt" "$work/got.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
