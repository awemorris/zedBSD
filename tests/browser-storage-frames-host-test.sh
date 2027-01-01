#!/bin/sh
# Checks which windows of a page a BroadcastChannel message and a storage event
# reach when documents of other origins stand between them: the windows of the
# sender's origin whose storage has the same place.  So a frame of another site
# reaches its own frames and the other frames of its origin; a document of the
# page's origin embedded by another site's document neither hears the page nor
# is heard by it; one embedded by another origin of the page's site is as the
# page itself.  What want.txt marks with * goes between frames that may have no
# script heap in common: it is right when told, and no failure when not.
# Last line: browser-storage-frames-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-storage-frames-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-storage-frames}
name=browser-storage-frames-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The page's own origin is 127.0.0.1 at one port; the other port is of its site, localhost is another site.
cat > "$work/index.html" <<'EOT'
<!doctype html><meta charset=utf-8><body><pre id=out></pre><script>
var seen = [], own = location.hostname, port = PORT, near = 'http://' + own + ':NEAR', there = 'http://localhost:' + port, here = location.origin;
var wanted = ['same', 'near', 'back', 'mid', 'in', 'deep', 'side'], ready = [];
onmessage = function (e) {
  if (e.data.ready) { ready.push(e.data.ready); if (ready.length === wanted.length) go(); }
  if (e.data.heard) seen.push(e.data.heard);
};
function tell(text) { var f; for (f of document.querySelectorAll('iframe')) f.contentWindow.postMessage(text, '*'); }
function go() { tell('channel'); speak('channel'); setTimeout(function () { tell('storage'); speak('storage'); }, 1000); setTimeout(end, 2000); }
function end() {
  var text = seen.sort().map(function (t) { return 'SAY ' + t; }).concat('SAY end').join('\n');
  out.textContent = text;
  console.log(text);
}
</script><script src=part.js></script><script>
part('top');
for (const [n, u] of [['same', here + '/leaf.html?same'], ['near', near + '/near.html?near'], ['mid', there + '/mid.html?mid'], ['side', there + '/leaf.html?side']]) {
  const f = document.createElement('iframe'); f.src = u; document.body.append(f);
}
</script>
EOT
# A document: it says what it hears to the page, and speaks when told to, telling the frames below it too.
cat > "$work/part.js" <<'EOT'
var me, channel;
function part(name) {
  me = name;
  channel = new BroadcastChannel('frames');
  channel.onmessage = function (e) { top.postMessage({ heard: 'channel ' + e.data + ' > ' + me }, '*'); };
  addEventListener('storage', function (e) { if (e.key === 'from-' + e.newValue.split(' ')[0]) top.postMessage({ heard: 'storage ' + e.newValue.split(' ')[0] + ' > ' + me }, '*'); });
}
function speak(how) {
  if (how === 'channel') channel.postMessage(me);
  else localStorage.setItem('from-' + me, me + ' ' + Date.now());
}
EOT
cat > "$work/leaf.html" <<'EOT'
<!doctype html><script src=part.js></script><script>
part(location.search.slice(1));
onmessage = function (e) { speak(e.data); for (var f of document.querySelectorAll('iframe')) f.contentWindow.postMessage(e.data, '*'); };
onload = function () { top.postMessage({ ready: me }, '*'); };
</script>
EOT
{ cat "$work/leaf.html"; echo '<iframe src="/leaf.html?in"></iframe><iframe src="http://127.0.0.1:PORT/leaf.html?deep"></iframe>'; } > "$work/mid.html"
{ cat "$work/leaf.html"; echo '<iframe src="http://127.0.0.1:PORT/leaf.html?back"></iframe>'; } > "$work/near.html"
cat > "$work/want.txt" <<'EOT'
SAY channel back > same *
SAY channel back > top *
SAY channel in > mid
SAY channel in > side *
SAY channel mid > in
SAY channel mid > side *
SAY channel same > back *
SAY channel same > top
SAY channel side > in *
SAY channel side > mid *
SAY channel top > back *
SAY channel top > same
SAY storage back > same *
SAY storage back > top *
SAY storage in > mid
SAY storage in > side *
SAY storage mid > in
SAY storage mid > side *
SAY storage same > back *
SAY storage same > top
SAY storage side > in *
SAY storage side > mid *
SAY storage top > back *
SAY storage top > same
SAY end
EOT

# The servers.  With SERVE=1 they stay, for a look with another browser.
cat > "$work/run.py" <<'PY'
import http.server, os, subprocess, sys, threading

browser, work = sys.argv[1], sys.argv[2]


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        name = self.path.split('?')[0].lstrip('/')
        if name not in ('index.html', 'part.js', 'leaf.html', 'mid.html', 'near.html'):
            self.send_error(404)
            return
        with open(work + '/' + name, encoding='utf-8') as stream:
            body = stream.read().replace('PORT', str(ports[0])).replace('NEAR', str(ports[1])).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'text/javascript' if name.endswith('.js') else 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


servers = [http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
ports = [server.server_address[1] for server in servers]
for server in servers:
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
url = 'http://127.0.0.1:%d/index.html' % ports[0]
if os.environ.get('SERVE') == '1':
    print(url, flush=True)
    threading.Event().wait()
with open(work + '/want.txt') as stream:
    want = stream.read().splitlines()
may = {line.removesuffix(' *') for line in want}
must = {line for line in want if not line.endswith(' *')}
bad = 0
result = subprocess.run([browser, '--run', '--threads', '--follow=1', '--settle-ms=6000', url],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
text = result.stdout.decode('utf-8', 'replace')
with open(work + '/out.txt', 'w') as stream:
    stream.write(text)
got = [line for line in text.splitlines() if line.startswith('SAY ')]
for line in sorted(must - set(got)):
    print('missing: ' + line)
    bad = 1
for line in got:
    if line not in may or got.count(line) != 1:
        print('wrong: ' + line)
        bad = 1
sys.exit(bad)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
