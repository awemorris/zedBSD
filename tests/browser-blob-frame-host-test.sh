#!/bin/sh
# Checks the documents that object URLs (blob:...) open in iframes and objects:
# markup, SVG, XHTML, text and JSON of a Blob run or show at the Blob's URL with
# their maker's origin, storage and referrer, from the attribute, a script's
# location, a link's target or a reload, one a frame made too, and a blob: frame
# or page embeds web pages in turn; a sandbox makes the origin opaque; another
# origin's page that was given the URL shows nothing, nor do a revoked URL and a
# URL that frame-src refuses, and the maker's script-src holds in the document.
# A script's navigation reads the URL as the navigating window's origin does.
# Last line: browser-blob-frame-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-blob-frame-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-blob-frame}
name=browser-blob-frame-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/index.html" <<'EOT'
<!doctype html><meta charset=utf-8><body><script>
var probe = 'var ls; try { ls = localStorage.mark } catch (e) { ls = e.name }' +
  'var pa; try { pa = parent.document === document ? "self" : "reach" } catch (e) { pa = e.name }' +
  'console.log("RAN " + [document.URL.replace(/[0-9a-f-]{36}/, "ID"), self.origin, document.contentType, document.referrer, ls, pa].join(" "));';
var html = '<!doctype html><script>' + probe + '<\/script>';
var plain = '<!doctype html><script>console.log("RAN " + [document.URL.replace(/[0-9a-f-]{36}/, "ID"), self.origin, document.referrer].join(" "))<\/script>';
var svg = '<svg xmlns="http://www.w3.org/2000/svg"><script>' + probe + '<\/script></svg>';
function url(text, type) { return URL.createObjectURL(new Blob([text], type === undefined ? {} : { type: type })); }
function seen(f) {
  var d;
  try { d = f.contentDocument; } catch (e) { return e.name; }
  if (d === null) return 'null';
  return d.URL.replace(/[0-9a-f-]{36}/, 'ID') + ' ' + d.contentType + ' ' + d.documentElement.localName;
}
function frame(src, prepare) {
  var f = document.createElement('iframe');
  if (prepare) prepare(f);
  f.onload = function () { console.log('LOAD ' + seen(f)); };
  if (src !== null) f.src = src;
  document.body.append(f);
  return f;
}
function shown(src) {
  var f = document.createElement('iframe');
  f.onload = function () { console.log('LOAD ' + f.contentDocument.contentType + ' ' + f.contentDocument.body.textContent); };
  f.src = src;
  document.body.append(f);
}
function later(what) { setTimeout(function () { console.log(what); }, 700); }
// A frame of another origin; one that is sandboxed stays in the page's own agent.
function foreign(name, sandboxed) {
  var f = document.createElement('iframe');
  if (sandboxed) f.setAttribute('sandbox', 'allow-scripts allow-same-origin');
  f.src = 'http://localhost:' + location.port + '/' + name;
  return f;
}
function give(sandboxed) {
  var f = foreign('user.html', sandboxed);
  onmessage = function (e) { console.log('USER ' + e.data); };
  f.onload = function () { f.contentWindow.postMessage(url(html, 'text/html'), '*'); };
  document.body.append(f);
}
function take(sandboxed) {
  onmessage = function (e) {
    console.log('GOT ' + e.data.slice(0, 5));
    frame(e.data);
    later('DONE');
  };
  document.body.append(foreign('maker.html', sandboxed));
}
// A frame of another origin holds a frame the page navigates: to the URL it was told, or to the page's own.
function cross(mine) {
  onmessage = function (e) {
    var own = String(e.data).indexOf('blob:') === 0;
    if (!own) { console.log('USER ' + e.data); return; }
    console.log('GOT blob:');
    frames[0].frames[0].location = mine ? url(plain, 'text/html') : e.data;
  };
  document.body.append(foreign('middle.html', true));
}
function inside(text) { return JSON.stringify(text).replace(/<\//g, '<\\/'); }
localStorage.mark = 'kept';
var cases = {
  html: function () { frame(url(html, 'text/html')); },
  charset: function () { frame(url(html, 'text/html;charset=utf-8')); },
  hash: function () { frame(url(html, 'text/html') + '#part'); },
  svg: function () { frame(url(svg, 'image/svg+xml')); },
  xhtml: function () { frame(url('<html xmlns="http://www.w3.org/1999/xhtml"><body><p>x</p></body></html>', 'application/xhtml+xml')); },
  text: function () { shown(url('<b>plain</b>', 'text/plain')); },
  json: function () { shown(url('{"a":1}', 'application/json')); },
  untyped: function () { shown(url('<!DOCTYPE html><p>sniff</p>')); },
  policyless: function () { frame(url(html, 'text/html'), function (f) { f.setAttribute('referrerpolicy', 'no-referrer'); }); },
  location: function () {
    var f = frame(null);
    setTimeout(function () { f.contentWindow.location = url(html, 'text/html'); }, 100);
  },
  target: function () {
    frame(null, function (f) { f.name = 'named'; });
    var a = document.createElement('a');
    a.href = url(html, 'text/html');
    a.target = 'named';
    document.body.append(a);
    setTimeout(function () { a.click(); }, 100);
  },
  reload: function () {
    var loads = 0, f = frame(url('<!doctype html><script>console.log("COUNT " + performance.getEntriesByType("navigation")[0].type)<\/script>', 'text/html'));
    f.addEventListener('load', function () { if (loads++ === 0) f.contentWindow.location.reload(); });
  },
  child: function () {
    var f = frame('empty.html');
    f.addEventListener('load', function () {
      var w = f.contentWindow;
      if (w.location.pathname !== '/empty.html') return;
      frame(w.URL.createObjectURL(new w.Blob([html], { type: 'text/html' })));
    });
  },
  nested: function () {
    var within = '<!doctype html><script>var f = document.createElement("iframe");' +
      'f.src = URL.createObjectURL(new Blob([' + inside(html) + '], { type: "text/html" }));' +
      'document.documentElement.append(f);' +
      'var g = document.createElement("iframe"); g.src = "' + location.origin + '/web.html";' +
      'setTimeout(function () { document.documentElement.append(g); }, 200)<\/script>';
    frame(url(within, 'text/html'));
  },
  top: function () {
    location = url('<!doctype html><iframe src="' + location.origin + '/web.html"></iframe>', 'text/html');
  },
  sandbox: function () { frame(url(html, 'text/html'), function (f) { f.setAttribute('sandbox', 'allow-scripts'); }); },
  within: function () {
    var made = '<!doctype html><script>var f = document.createElement("iframe");' +
      'f.onload = function () { console.log("INNER load") };' +
      'f.src = URL.createObjectURL(new Blob([' + inside(html) + '], { type: "text/html" }));' +
      'document.documentElement.append(f)<\/script>';
    frame(null, function (f) { f.setAttribute('sandbox', 'allow-scripts'); f.srcdoc = made; });
  },
  object: function () {
    var o = document.createElement('object');
    o.type = 'text/html';
    o.onload = function () { console.log('OBJECT load'); };
    o.onerror = function () { console.log('OBJECT error'); };
    o.data = url(html, 'text/html');
    document.body.append(o);
  },
  given: function () { give(false); },
  held: function () { give(true); },
  opaque: function () {
    onmessage = function (e) { console.log('USER ' + e.data); };
    var f = frame(null, function (f) { f.setAttribute('sandbox', 'allow-scripts'); f.src = 'user.html'; });
    f.onload = function () { f.contentWindow.postMessage(url(html, 'text/html'), '*'); };
  },
  taken: function () { take(false); },
  borrowed: function () { take(true); },
  crossed: function () { cross(false); },
  mine: function () { cross(true); },
  revoked: function () {
    var u = url(html, 'text/html');
    URL.revokeObjectURL(u);
    frame(u, function (f) { f.name = 'gone'; });
    later('DONE');
  },
  // Pointed to the URL just before it is revoked: the URL was read as it was pointed to.
  departing: function () {
    var u = url(html, 'text/html');
    frame(u);
    URL.revokeObjectURL(u);
  },
  moved: function () {
    var f = frame(null);
    setTimeout(function () {
      var u = url(html, 'text/html');
      f.contentWindow.location = u;
      URL.revokeObjectURL(u);
    }, 100);
  },
  clicked: function () {
    frame(null, function (f) { f.name = 'named'; });
    var a = document.createElement('a');
    a.target = 'named';
    document.body.append(a);
    setTimeout(function () {
      var u = url(html, 'text/html');
      a.href = u;
      a.click();
      URL.revokeObjectURL(u);
    }, 100);
  },
  // An object reads its data after the script: the URL revoked in the meantime names nothing.
  embedded: function () {
    var u = url(html, 'text/html'), o = document.createElement('object');
    o.type = 'text/html';
    o.onload = function () { console.log('OBJECT load'); };
    o.onerror = function () { console.log('OBJECT error'); };
    o.data = u;
    document.body.append(o);
    URL.revokeObjectURL(u);
  },
  after: function () {
    var f = frame(null);
    setTimeout(function () {
      var u = url(html, 'text/html');
      URL.revokeObjectURL(u);
      f.contentWindow.location = u;
      later('DONE');
    }, 100);
  },
  refused: function () {
    var m = document.createElement('meta');
    m.httpEquiv = 'Content-Security-Policy';
    m.content = "frame-src 'self'";
    document.head.append(m);
    var f = document.createElement('iframe');
    f.src = url(html, 'text/html');
    document.body.append(f);
    later('DONE');
  },
  inherited: function () {
    var m = document.createElement('meta');
    m.httpEquiv = 'Content-Security-Policy';
    m.content = "script-src 'none'";
    var u = url(html, 'text/html');
    document.head.append(m);
    frame(u);
  }
};
cases[location.search.slice(1)]();
</script>
EOT
printf '<!doctype html><body>empty' > "$work/empty.html"
printf '<!doctype html><script>console.log("WEB " + document.referrer.slice(0, 5))</script>' > "$work/web.html"
cat > "$work/maker.html" <<'EOT'
<!doctype html><script>
parent.postMessage(URL.createObjectURL(new Blob(['<!doctype html><script>console.log("FOREIGN RAN")<\/script>'], { type: 'text/html' })), '*');
</script>
EOT
cat > "$work/middle.html" <<'EOT'
<!doctype html><body><iframe></iframe><iframe></iframe><script>
var html = '<!doctype html><script>console.log("RAN " + self.origin)<\/script>';
var made = URL.createObjectURL(new Blob([html], { type: 'text/html' }));
var victim = document.querySelectorAll('iframe')[0], own = document.querySelectorAll('iframe')[1];
own.addEventListener('load', function () {
  if (own.contentWindow.location.protocol !== 'blob:') return;
  parent.postMessage(made, '*');
  setTimeout(function () {
    var at;
    try { at = victim.contentWindow.location.href; } catch (e) { at = e.name; }
    parent.postMessage(at, '*');
  }, 700);
});
onload = function () { own.contentWindow.location = made; };
</script>
EOT
cat > "$work/user.html" <<'EOT'
<!doctype html><body><script>
onmessage = function (e) {
  var f = document.createElement('iframe'), loads = 0;
  f.onload = function () { loads++; };
  f.src = e.data;
  document.body.append(f);
  setTimeout(function () {
    var d = f.contentDocument;
    parent.postMessage('loads=' + loads + ' scripts=' + (d === null ? 0 : d.getElementsByTagName('script').length), '*');
  }, 500);
};
</script>
EOT

cat > "$work/run.py" <<'PY'
import functools, http.server, re, subprocess, sys, threading

browser, work = sys.argv[1], sys.argv[2]
page = 'http://H/index.html?%s'


def ran(case, url='blob:http://H/ID', kind='text/html', referrer=None, origin='http://H', storage='kept', parent='reach'):
    if referrer is None:
        referrer = page % case
    return 'RAN %s %s %s %s %s %s' % (url, origin, kind, referrer, storage, parent)


def load(url='blob:http://H/ID', kind='text/html', root='html'):
    return 'LOAD %s %s %s' % (url, kind, root)


blank = load('about:blank')
opaque = {'origin': 'null', 'storage': 'SecurityError', 'parent': 'SecurityError'}
wanted = {
    'html': [ran('html'), load()],
    'charset': [ran('charset'), load()],
    'hash': [ran('hash', url='blob:http://H/ID#part'), load('blob:http://H/ID#part')],
    'svg': [ran('svg', kind='image/svg+xml'), load(kind='image/svg+xml', root='svg')],
    'xhtml': [load(kind='application/xhtml+xml')],
    'text': ['LOAD text/plain <b>plain</b>'],
    'json': ['LOAD application/json {"a":1}'],
    'untyped': ['LOAD text/plain <!DOCTYPE html><p>sniff</p>'],
    'policyless': [ran('policyless', referrer=''), load()],
    'location': [blank, ran('location'), load()],
    'target': [blank, ran('target'), load()],
    'reload': ['COUNT navigate', load(), 'COUNT reload', load()],
    'child': [load('http://H/empty.html'), ran('child'), load()],
    # The inner blob: document's referrer is a blob: URL, which is never sent.
    'nested': [ran('nested', referrer=''), load(), 'WEB '],
    'top': ['WEB '],
    'sandbox': [ran('sandbox', **opaque), 'LOAD null'],
    'within': [ran('within', url='blob:null/ID', referrer='', **opaque), 'INNER load', 'LOAD null'],
    'object': [ran('object'), 'OBJECT load'],
    'given': ['USER loads=0 scripts=0'],
    'held': ['USER loads=0 scripts=0'],
    'opaque': ['USER loads=0 scripts=0'],
    'taken': ['GOT blob:', 'DONE'],
    'borrowed': ['GOT blob:', 'DONE'],
    'crossed': ['RAN http://L', 'GOT blob:', 'USER about:blank'],
    'mine': ['RAN http://L', 'GOT blob:', 'RAN blob:http://H/ID http://H ' + page % 'mine', 'USER SecurityError'],
    'revoked': ['DONE'],
    'departing': [ran('departing'), load()],
    'moved': [blank, ran('moved'), load()],
    'clicked': [blank, ran('clicked'), load()],
    'embedded': ['OBJECT error'],
    'after': [blank, 'DONE'],
    'refused': ['DONE'],
    'inherited': [load()],
}
words = ('RAN', 'LOAD', 'COUNT', 'WEB', 'INNER', 'OBJECT', 'USER', 'GOT', 'DONE', 'FOREIGN')


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=work))
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
port = server.server_address[1]


failed = 0
for case, want in wanted.items():
    result = subprocess.run([browser, '--run', '--threads', '--follow=1', '--settle-ms=2000',
                             'http://127.0.0.1:%d/index.html?%s' % (port, case)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    text = result.stdout.decode('utf-8', 'replace').replace('127.0.0.1:%d' % port, 'H').replace('localhost:%d' % port, 'L')
    got = [line for line in text.splitlines() if line.split(' ')[0] in words]
    if got != want:
        print('FAIL %s: got %r want %r' % (case, got, want))
        failed += 1
print('cases', len(wanted), 'failed', failed)
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
