#!/bin/sh
# Checks EventSource (server-sent events) against a server on 127.0.0.1: the
# page's lines of names, errors and events as a desktop browser reports them,
# a stream sent one byte at a time with CR-only lines and characters of more
# than one byte, other origins with and without CORS (and no preflight for
# Last-Event-ID), a page that replaces the built-ins, and a stream open for
# many seconds whose process does not grow.
# Last line: browser-event-source-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-event-source-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-event-source}
name=browser-event-source-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading, time

browser = sys.argv[1]
options = []
longs = []

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.0'
    def log_message(self, *args):
        pass
    def head(self, status, kind, cors=None):
        self.send_response(status)
        self.send_header('Content-Type', kind)
        if cors is not None:
            self.send_header('Access-Control-Allow-Origin', cors)
        self.end_headers()
    def send(self, data):
        self.wfile.write(data)
        self.wfile.flush()
    def do_OPTIONS(self):
        options.append(self.path)
        self.send_response(204)
        self.end_headers()
    def do_GET(self):
        path = self.path.split('?')[0]
        other = 'http://127.0.0.1:%d' % PORTS[0]
        lid = self.headers.get('Last-Event-ID') or 'none'
        if path == '/sse204':
            self.send_response(204)
            self.end_headers()
        elif path == '/ssebad':
            self.head(200, 'text/plain')
            self.send(b'data: x\n\n')
        elif path == '/sse1' or path == '/sse9':
            self.head(200, 'text/event-stream; charset=utf-8')
            self.send(('﻿retry: 200\nid: 7\ndata: a' + lid + '\ndata:b\r\nevent: foo\rdata:  c\n\n: c\ndata\n\ndata: tail').encode())
        elif path == '/bytes':
            self.head(200, 'text/event-stream')
            stream = '﻿data: é€\U0001f600\r\n\rdata:x\rdata:y\r\rid: 9\x00\ndata: z\r\n\r\ndata:\n\nevent: e\ndata: last\n\n'.encode()
            for i in range(len(stream)):
                self.send(stream[i:i + 1])
                time.sleep(0.002)
            time.sleep(30)
        elif path == '/cors':
            self.head(200, 'text/event-stream', '*')
            self.send(('retry: 100\nid: k\ndata: %s\n\n' % lid).encode())
        elif path == '/nocors':
            self.head(200, 'text/event-stream')
            self.send(b'data: hidden\n\n')
            time.sleep(30)
        elif path == '/long':
            # One stream of 20 seconds; the connection after it is told to stop, so the page settles.
            longs.append(1)
            if len(longs) > 1:
                self.send_response(204)
                self.end_headers()
                return
            self.head(200, 'text/event-stream')
            for i in range(400):
                self.send(b'data: tick\n\n')
                time.sleep(0.05)
        elif path == '/events.html':
            self.head(200, 'text/html; charset=utf-8')
            self.send(EVENTS_PAGE.encode())
        elif path == '/page':
            self.head(200, 'text/html; charset=utf-8')
            self.send(PAGE.replace('OTHER', 'http://127.0.0.1:%d' % PORTS[1]).encode())
        elif path == '/long.html':
            self.head(200, 'text/html; charset=utf-8')
            self.send(LONG_PAGE.encode())
        else:
            self.send_response(404)
            self.end_headers()

class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, request, client_address):
        pass

servers = [Server(('127.0.0.1', 0), Handler), Server(('127.0.0.1', 0), Handler)]
PORTS = [s.server_address[1] for s in servers]
for s in servers:
    threading.Thread(target=s.serve_forever, daemon=True).start()
HOME = 'http://127.0.0.1:%d' % PORTS[0]

EVENTS_PAGE = r'''<!DOCTYPE html><meta charset="utf-8"><pre id=o>x</pre><script>var L=[];function P(s){L.push(s);o.textContent=L.join('\n');console.log('GOT '+s.replace(/\n/g,'\\n'))}function T(n,f){try{P(n+' = '+f())}catch(e){P(n+' THROW '+e.name+': '+e.message)}}
T('names',()=>Object.getOwnPropertyNames(EventSource.prototype)+'|'+Object.getOwnPropertyNames(EventSource)+'|'+EventSource.length);T('noarg',()=>new EventSource());T('bad',()=>new EventSource('http://['));T('call',()=>EventSource('x'));T('ftp',()=>new EventSource('ftp://x/').url);
function go(u,o,ms,n){var e=new EventSource(u,o),t='['+u+'] ';P(t+[e.url,e.readyState,e.withCredentials]);for(const k of ['open','message','error','foo'])e.addEventListener(k,v=>P(t+k+' rs='+e.readyState+' '+v.constructor.name+' '+JSON.stringify([v.data,v.lastEventId,v.origin,v.type,v.bubbles,v.isTrusted])));setTimeout(()=>{e.close();P(t+'closed '+e.readyState)},ms);return e}
go('/sse1',undefined,700);setTimeout(()=>go('/sse204',{withCredentials:true},300),1000);setTimeout(()=>go('/ssebad',{},300),1400);setTimeout(()=>go('/nofile',{},300),1800);setTimeout(()=>{var e=new EventSource('/sse9');e.onopen=()=>{P('onopen');e.close();P('closed in open '+e.readyState)};e.onmessage=()=>P('MUST NOT')},2200)</script>'''

def lines_of_events():
    home = HOME
    head = [
        'names = url,withCredentials,readyState,onopen,onmessage,onerror,CONNECTING,OPEN,CLOSED,close,constructor|length,name,prototype,CONNECTING,OPEN,CLOSED|1',
        "noarg THROW TypeError: Failed to construct 'EventSource': 1 argument required, but only 0 present.",
        "bad THROW SyntaxError: Failed to construct 'EventSource': Cannot open an EventSource to 'http://['. The URL is invalid.",
        "call THROW TypeError: Failed to construct 'EventSource': Please use the 'new' operator, this DOM object constructor cannot be called as a function.",
        'ftp = ftp://x/',
        '[/sse1] ' + home + '/sse1,0,false',
    ]
    def foo(data):
        return '[/sse1] foo rs=1 MessageEvent ["%s","7","%s","foo",false,true]' % (data, home)
    message = '[/sse1] message rs=1 MessageEvent ["","7","%s","message",false,true]' % home
    opened = '[/sse1] open rs=1 Event [null,null,null,"open",false,true]'
    lost = '[/sse1] error rs=0 Event [null,null,null,"error",false,true]'
    stream = []
    for i in range(4):
        stream += [opened, foo('anone\\nb\\n c' if i == 0 else 'a7\\nb\\n c'), message, lost]
    tail = ['[/sse1] closed 2']
    for u, cred in (('/sse204', 'true'), ('/ssebad', 'false'), ('/nofile', 'false')):
        tail += ['[%s] %s%s,0,%s' % (u, home, u, cred), '[%s] error rs=2 Event [null,null,null,"error",false,true]' % u, '[%s] closed 2' % u]
    tail += ['onopen', 'closed in open 2']
    return head + stream + tail

PAGE = r'''<!DOCTYPE html><meta charset="utf-8"><script>
function say(n, v) { console.log('GOT ' + n + ' = ' + v); }
var fetchReal = window.fetch;
window.fetch = function () { throw new Error('page fetch'); };
window.Map = function () { throw new Error('page Map'); };
Promise.prototype.then = function () { throw new Error('page then'); };
Array.prototype.push = function () { throw new Error('page push'); };
var bytes = [], source = new EventSource('/bytes');
source.onmessage = function (e) { bytes[bytes.length] = JSON.stringify(e.data) + ':' + e.lastEventId; };
source.addEventListener('e', function (e) { bytes[bytes.length] = 'e ' + e.data; source.close(); say('bytes', bytes.join('|')); });
var cors = [], other = new EventSource('OTHER/cors', { withCredentials: false });
other.onmessage = function (e) {
  cors[cors.length] = e.data + ':' + e.lastEventId;
  if (cors.length === 2) { other.close(); say('cors', cors.join(',')); }
};
var refused = new EventSource('OTHER/nocors'), seen = [];
refused.onmessage = function () { seen[seen.length] = 'message'; };
refused.onerror = function () { say('nocors', refused.readyState + ',' + seen.length); };
var data = new EventSource('data:text/event-stream,data:%20d%0A%0A');
data.onmessage = function (e) { data.close(); say('data', e.data); };
</script>'''

LONG_PAGE = r'''<!DOCTYPE html><meta charset="utf-8"><script>
var n = 0, source = new EventSource('/long');
source.onmessage = function () { if (++n % 50 === 0) console.log('GOT ticks = ' + n); };
</script>'''

WANT = {'bytes': '"é€\U0001f600":|"x\\ny":|"z":|"":|e last', 'cors': 'none:k,k:k', 'nocors': '2,0', 'data': 'd'}

def got_lines(text):
    out = []
    for line in text.splitlines():
        at = line.find('GOT ')
        if at >= 0:
            out.append(line[at + 4:])
    return out

failed = 0
for mode, extra in [('sync', []), ('threads', ['--threads'])]:
    run = subprocess.run([browser, '--run', '--settle-ms=8000'] + extra + [HOME + '/events.html'], capture_output=True, text=True, errors='replace', timeout=90)
    got = got_lines(run.stdout)
    want = lines_of_events()
    wrong = ['line %d: got %r want %r' % (i, got[i] if i < len(got) else None, want[i] if i < len(want) else None)
             for i in range(max(len(got), len(want))) if (got[i] if i < len(got) else None) != (want[i] if i < len(want) else None)]
    failed += len(wrong)
    print('%s %s events: %d of %d%s' % ('FAIL' if wrong else 'PASS', mode, len(want) - len(wrong), len(want), ''.join('\n    ' + w for w in wrong[:6])))
    del options[:]
    run = subprocess.run([browser, '--run', '--settle-ms=6000'] + extra + [HOME + '/page'], capture_output=True, text=True, errors='replace', timeout=90)
    values = {}
    for line in got_lines(run.stdout):
        key, _, value = line.partition(' = ')
        values[key] = value
    wrong = ['%s=%r want %r' % (n, values.get(n), WANT[n]) for n in WANT if values.get(n) != WANT[n]]
    if options:
        wrong.append('preflight: %r' % options)
    failed += len(wrong)
    print('%s %s streams: %d wrong%s' % ('FAIL' if wrong else 'PASS', mode, len(wrong), ''.join('\n    ' + w for w in wrong)))

# A stream that stays open: the memory of the process stops growing.
process = subprocess.Popen([browser, '--run', '--settle-ms=30000', HOME + '/long.html'], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, errors='replace')
def rss():
    with open('/proc/%d/status' % process.pid) as f:
        for line in f:
            if line.startswith('VmRSS:'):
                return int(line.split()[1])
    return 0
time.sleep(4)
early = rss()
time.sleep(12)
late = rss()
output, _ = process.communicate(timeout=120)
ticks = [int(l.partition(' = ')[2]) for l in got_lines(output) if l.startswith('ticks')]
grown = late - early
bad = not ticks or max(ticks) < 200 or grown > 8192
failed += 1 if bad else 0
print('%s long stream: %d events, memory %+d kB' % ('FAIL' if bad else 'PASS', max(ticks) if ticks else 0, grown))
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
