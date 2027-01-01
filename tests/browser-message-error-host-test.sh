#!/bin/sh
# Checks the messageerror of a message that was written and cannot be read
# back: at a window, a MessagePort, a BroadcastChannel and a Worker, with a
# null value, once, and with the messages after it still delivered.  A sandboxed
# frame of another origin is sent a WebAssembly.Module, which only its own origin
# may read; in one page, the deepest array the writer takes is sent, which the
# reader cannot rebuild.  A port that holds such a message and is carried to a
# worker delivers it there in its place.  Nothing is fired for a target origin
# that does not match, a closed port, a removed listener or a port not started.
# Last line: browser-message-error-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-message-error-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-message-error}
name=browser-message-error-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/frame.html" <<'EOT'
<!doctype html><meta charset=utf-8><script>
function say(t) { console.log('SAY ' + t); }
var M = new WebAssembly.Module(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0]));
var inner = '<script>' +
  'function told(w, e) { parent.postMessage([w, e.type, String(e.data === null ? null : typeof e.data), e.origin === "" ? "empty" : e.origin === "null" ? "null" : "page", e.source === parent ? "parent" : String(e.source), e.ports.length, Object.isFrozen(e.ports), e.isTrusted].join(), "*"); }' +
  'addEventListener("message", function (e) { if (e.ports.length) { var p = e.ports[0]; p.onmessage = function (x) { told("port", x); }; p.onmessageerror = function (x) { told("port", x); }; p.addEventListener("messageerror", function (x) { told("port listener", x); }); } told("window", e); });' +
  'onmessageerror = function (e) { told("window", e); };<\/script>';
addEventListener('message', function (e) { say(e.data); });
var f = document.createElement('iframe'); f.sandbox = 'allow-scripts'; f.srcdoc = inner;
f.onload = function () {
  var c = new MessageChannel(), w = f.contentWindow;
  w.postMessage(M, '*'); w.postMessage('plain', '*');
  c.port1.postMessage(M); c.port1.postMessage('before');
  w.postMessage('port', '*', [c.port2]);
  setTimeout(function () { c.port1.postMessage(M); c.port1.postMessage('after'); }, 500);
  setTimeout(function () { say('end'); }, 1500);
};
document.addEventListener('DOMContentLoaded', function () { document.body.append(f); });
</script><body>
EOT

cat > "$work/deep.html" <<'EOT'
<!doctype html><meta charset=utf-8><body><script>
function say(t) { console.log('SAY ' + t); }
function nest(n) { var a = []; for (var i = 0; i < n; i++) a = [a]; return a; }
// The deepest array send() takes without a throw.
function deepest(send) {
  var lo = 1, hi = 1 << 17, mid;
  while (lo < hi) { mid = (lo + hi + 1) >> 1; try { send(nest(mid)); lo = mid; } catch (e) { hi = mid - 1; } }
  return lo;
}
function told(d) { return d === null ? 'null' : typeof d === 'string' ? d : 'a value'; }
function listen(t, name) {
  ['message', 'messageerror'].forEach(function (k) {
    t.addEventListener(k, function (e) {
      say([name, e.type, told(e.data), e.origin === origin, e.source === window, e.ports.length].join());
    });
  });
}
function wait() { return new Promise(function (r) { setTimeout(r, 400); }); }
function worker(text) { return new Worker(URL.createObjectURL(new Blob([text]))); }
var body = "function told(d) { return d === null ? 'null' : typeof d === 'string' ? d : 'a value'; }" +
  "function hear(w, e) { postMessage([w, e.type, told(e.data)].join()); }" +
  "onmessageerror = function (e) { hear('worker', e); };" +
  "onmessage = function (e) { if (e.data !== 'port') { hear('worker', e); return; }" +
  "var p = e.ports[0]; p.onmessageerror = function (x) { hear('carried', x); }; p.onmessage = function (x) { hear('carried', x); }; };";
(async function () {
  var nowhere = 'http://nowhere.invalid';
  listen(window, 'window');
  var window_max = deepest(function (v) { postMessage(v, nowhere); });
  postMessage(nest(window_max), '*'); postMessage('after', '*');
  await wait();

  var shut = new MessageChannel(); shut.port2.close();
  var port_max = deepest(function (v) { shut.port1.postMessage(v); });
  var c = new MessageChannel(); listen(c.port2, 'port'); c.port2.start();
  c.port1.postMessage(nest(port_max)); c.port1.postMessage('after');
  await wait();

  var search = new BroadcastChannel('search'), a = new BroadcastChannel('x'), b = new BroadcastChannel('x');
  var channel_max = deepest(function (v) { search.postMessage(v); });
  listen(b, 'broadcast');
  a.postMessage(nest(channel_max)); a.postMessage('after');
  await wait();

  var w = worker(body), quiet = worker('onmessage = onmessageerror = function () {};');
  w.onmessage = function (e) { say(e.data); };
  var worker_max = deepest(function (v) { quiet.postMessage(v); });
  w.postMessage(nest(worker_max)); w.postMessage('after');
  await wait();

  // A port that was not started holds the error, and is carried away with it.
  var held = new MessageChannel();
  held.port1.postMessage(nest(port_max)); held.port1.postMessage('next');
  w.postMessage('port', [held.port2]);
  await wait();

  // The receiving port leaves for a worker while the message is being written.
  var left = new MessageChannel();
  left.port1.postMessage({ get move() { w.postMessage('port', [left.port2]); return nest(port_max - 2); } });
  left.port1.postMessage('next');
  await wait();

  say('quiet');
  postMessage(nest(window_max), nowhere);
  var closed = new MessageChannel(); listen(closed.port2, 'closed'); closed.port2.start(); closed.port2.close();
  closed.port1.postMessage(nest(port_max));
  var gone = new MessageChannel(), f = function () { say('removed listener heard'); };
  gone.port2.addEventListener('messageerror', f); gone.port2.removeEventListener('messageerror', f);
  gone.port2.onmessageerror = function () { say('cleared handler heard'); };
  gone.port2.onmessageerror = 5;
  say('handler ' + gone.port2.onmessageerror);
  gone.port2.start(); gone.port1.postMessage(nest(port_max));
  var late = new MessageChannel();
  late.port2.onmessageerror = function (e) { say('late ' + e.type + ' ' + told(e.data)); };
  late.port1.postMessage(nest(port_max));
  await wait();
  say('start');
  late.port2.start();
  await wait();
  say('end');
})();
</script>
EOT

cat > "$work/frame.want" <<'EOT'
SAY window,messageerror,null,page,parent,0,true,true
SAY window,message,string,page,parent,0,true,true
SAY window,message,string,page,parent,1,true,true
SAY port,messageerror,null,empty,null,0,true,true
SAY port listener,messageerror,null,empty,null,0,true,true
SAY port,message,string,empty,null,0,true,true
SAY port,messageerror,null,empty,null,0,true,true
SAY port listener,messageerror,null,empty,null,0,true,true
SAY port,message,string,empty,null,0,true,true
SAY end
EOT

cat > "$work/deep.want" <<'EOT'
SAY window,messageerror,null,true,true,0
SAY window,message,after,true,true,0
SAY port,messageerror,null,false,false,0
SAY port,message,after,false,false,0
SAY broadcast,messageerror,null,true,false,0
SAY broadcast,message,after,true,false,0
SAY worker,messageerror,null
SAY worker,message,after
SAY carried,messageerror,null
SAY carried,message,next
SAY carried,messageerror,null
SAY carried,message,next
SAY quiet
SAY handler null
SAY start
SAY late messageerror null
SAY end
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
for page in ('frame', 'deep'):
    result = subprocess.run([browser, '--run', '--threads', '--follow=1', '--settle-ms=8000',
                             'http://127.0.0.1:%d/%s.html' % (server.server_address[1], page)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    text = result.stdout.decode('utf-8', 'replace')
    with open('%s/%s.out' % (work, page), 'w') as stream:
        stream.write(text)
    with open('%s/%s.got' % (work, page), 'w') as stream:
        stream.writelines(line + '\n' for line in text.splitlines() if line.startswith('SAY '))
PY

/usr/bin/python3 -I "$work/run.py" "$browser" "$work"
# The deep array tells nothing unless the browser cannot read back what it wrote.
if grep -q ',message,a value' "$work/deep.got"; then
	echo "cannot be checked: the deepest array was read back"
	echo "$name: FAIL"
	exit 1
fi
failed=0
diff "$work/frame.want" "$work/frame.got" || failed=1
diff "$work/deep.want" "$work/deep.got" || failed=1
if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
