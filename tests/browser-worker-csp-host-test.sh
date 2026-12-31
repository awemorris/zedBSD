#!/bin/sh
# Checks dedicated workers under a Content-Security-Policy, as Chromium judges
# them: the owner's worker-src at the making of a worker, then the worker's own
# policy (its maker's for a blob: or data: script, its response's headers for
# one from a server) for importScripts, import(), eval, fetch and a nested
# worker; the static imports of a module worker by the maker's worker-src; and
# Trusted Types for importScripts.  A loopback server (python3) answers.
# Last line: browser-worker-csp-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-worker-csp-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
work=${1:-$root/build/tmp/browser-worker-csp}
name=browser-worker-csp-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/server.py" <<'PY'
import http.server, json, sys, time, urllib.parse

# The worker's script: what each thing it asks for comes to, said in one message.
CHECK = """
var out=[];function put(s){out.push(s)}
self.addEventListener('securitypolicyviolation',function(e){postMessage('viol '+e.effectiveDirective+' '+e.blockedURI+' '+e.disposition)});
var P='http://127.0.0.1:@PORT@',Q='http://localhost:@PORT@';
['/i.js?s','other','data:text/javascript,self.D=1'].forEach(function(u){var full=u==='other'?Q+'/i.js?o':u[0]==='/'?P+u:u;try{importScripts(full);put('imp '+u.slice(0,8)+' ok')}catch(e){put('imp '+u.slice(0,8)+' '+e.name)}});
try{importScripts(URL.createObjectURL(new Blob(['1'])));put('imp blob ok')}catch(e){put('imp blob '+e.name)}
try{eval('1');put('eval ok')}catch(e){put('eval '+e.name)}
function mod(n,u){return import(u).then(function(){put('import '+n+' ok')},function(e){put('import '+n+' '+e.name)})}
Promise.resolve(fetch(P+'/i.js').then(function(){put('fetch ok')},function(e){put('fetch '+e.name)})).then(function(){return mod('self',P+'/m.js')}).then(function(){return mod('other',Q+'/m.js')}).then(function(){return mod('data','data:text/javascript,1')}).then(function(){
 var w;try{w=new Worker('data:,postMessage(1)')}catch(e){put('nest '+e.name);postMessage(out.join('; '));return}
 w.onmessage=function(){put('nest ok');postMessage(out.join('; '))};w.onerror=function(){put('nest error');postMessage(out.join('; '))}});
"""

# A module's script imports from its own origin, or from another, before anything of it runs.
ROOT = "import '/m.js'; postMessage('module root ok');"
CROSS = "import 'http://localhost:@PORT@/m.js'; postMessage('module cross ok');"
BLOB = "import 'http://127.0.0.1:@PORT@/m.js';postMessage('module blob ok')"

# A page that requires Trusted Types: the worker takes its policy, and asks importScripts for a TrustedScriptURL.
TRUSTED = """<!doctype html><meta http-equiv="Content-Security-Policy" content="require-trusted-types-for 'script'"><script>
var S=`var o=[];try{importScripts('http://127.0.0.1:@PORT@/i.js');o.push('imp ok')}catch(e){o.push('imp '+e.name+' '+e.message)}
try{var p=trustedTypes.createPolicy('x',{createScriptURL:s=>s,createScript:s=>s});importScripts(p.createScriptURL('http://127.0.0.1:@PORT@/i.js'));o.push('timp ok')}catch(e){o.push('timp '+e.name+' '+e.message)}
try{o.push('eval '+eval('1'))}catch(e){o.push('eval '+e.name)}
try{o.push('teval '+eval(p.createScript('1')))}catch(e){o.push('teval '+e.name)}
postMessage(o.join('; '))`;
var u=URL.createObjectURL(new Blob([S]));try{new Worker(u)}catch(e){console.log('THROW '+e.name)}
var q=trustedTypes.createPolicy('y',{createScriptURL:s=>s});var w=new Worker(q.createScriptURL(u));w.onmessage=e=>console.log('M '+e.data);w.onerror=e=>console.log('ERR '+e.message);
</script><link rel=stylesheet href="/slow.css">"""

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def do_GET(self):
        port = self.server.server_address[1]
        check = CHECK.replace('@PORT@', str(port))
        url = urllib.parse.urlparse(self.path)
        query = urllib.parse.parse_qs(url.query, keep_blank_values=True)
        path, kind, status, extra = url.path, 'text/javascript', 200, []
        if path == '/tt':
            kind, body = 'text/html', TRUSTED.replace('@PORT@', str(port))
        elif path == '/page':
            kind = 'text/html'
            how = query['how'][0]
            wc = urllib.parse.quote(query.get('wc', [''])[0])
            source = {
                'blob': 'URL.createObjectURL(new Blob([SRC]))',
                'data': "'data:text/javascript,'+encodeURIComponent(SRC)",
                'http': "'/w.js?csp=" + wc + "'",
                'redir': "'/redir'",
                'mod': "'/mod.js?csp=" + wc + "'",
                'modx': "'/modx.js?csp=" + wc + "'",
                'bmod': 'URL.createObjectURL(new Blob([' + json.dumps(BLOB.replace('@PORT@', str(port))) + "],{type:'text/javascript'}))",
            }[how]
            options = ",{type:'module'}" if 'mod' in how else ''
            body = ("<!doctype html><script nonce=n>var SRC=%s;var n=0;document.addEventListener('securitypolicyviolation',"
                    "function(e){console.log('PV '+e.effectiveDirective+' '+e.blockedURI+' '+e.disposition+' '+(e.target===document))});"
                    "try{var w=new Worker(%s%s);w.onmessage=function(e){console.log('M '+e.data)};"
                    "w.onerror=function(e){console.log('ERR '+e.constructor.name+' '+e.message)}}"
                    "catch(e){console.log('THROW '+e.name+e.message)}</script><link rel=stylesheet href=/slow.css>"
                    % (json.dumps(check), source, options))
        elif path == '/w.js':
            body = check
        elif path == '/mod.js':
            body = ROOT
        elif path == '/modx.js':
            body = CROSS.replace('@PORT@', str(port))
        elif path == '/m.js':
            body = 'export var a=1'
        elif path == '/i.js':
            body = 'self.I=1'
        elif path == '/slow.css':
            time.sleep(2)
            kind, body = 'text/css', ''
        elif path == '/redir':
            status, extra, body = 302, [('Location', '/w.js?csp=')], ''
        else:
            status, body = 404, ''
        data = body.encode()
        try:
            self.send_response(status)
            self.send_header('Content-Type', kind)
            self.send_header('Access-Control-Allow-Origin', '*')
            for policy in query.get('csp', []):
                if policy:
                    self.send_header('Content-Security-Policy', policy)
            for key, value in extra:
                self.send_header(key, value)
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except OSError:
            pass

    def log_message(self, *args):
        pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
server.daemon_threads = True
with open(sys.argv[1], 'w') as out:
    out.write(str(server.server_address[1]))
server.serve_forever()
PY

: > "$work/port"
"$python" -I "$work/server.py" "$work/port" &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT INT TERM
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do sleep 0.1; tries=$((tries + 1)); done
port=$(cat "$work/port")
status=0

# Loads a page that makes a worker: the messages and errors heard (not the worker's violation reports) and the owner's
# reports of worker-src, without the URL blocked, must be the lines given, sorted.  Takes the URL, a name and the lines.
heard() {
	BROWSER_WORKER=1 timeout 60 "$browser" --run --async --threads --settle-ms=2500 "$1" > "$work/out" 2>&1
	got=$(grep -e '^M ' -e '^ERR' -e '^PV worker-src' "$work/out" | grep -v '^M viol' | sed 's/^PV worker-src [^ ]* /PV worker-src /' | sort)
	want=$(printf '%s\n' "$3" | sort)
	if [ "$got" = "$want" ]; then
		echo "PASS $2"
	else
		echo "FAIL $2"
		printf '%s\n' "$got" | head -20
		status=1
	fi
}

# The page that makes a worker: how, the page's policy, the policy of the worker script's response, the lines.
run() {
	url=$("$python" -I -c 'import sys, urllib.parse; print("http://127.0.0.1:" + sys.argv[1] + "/page?" + urllib.parse.urlencode({"how": sys.argv[2], "csp": sys.argv[3], "wc": sys.argv[4]}))' "$port" "$1" "$2" "$3")
	heard "$url" "$1 | $2 | $3" "$4"
}

ALL='M imp /i.js?s ok; imp other ok; imp data:tex ok; imp blob ok; eval ok; fetch ok; import self ok; import other ok; import data ok; nest ok'
N="script-src 'nonce-n'"
R="http://127.0.0.1:$port/redir"

run blob "" "" "$ALL"
run blob "$N blob:" "" \
	'M imp /i.js?s NetworkError; imp other NetworkError; imp data:tex NetworkError; imp blob ok; eval EvalError; fetch ok; import self TypeError; import other TypeError; import data TypeError; nest error'
run blob "$N 'strict-dynamic'" "" \
	'M imp /i.js?s ok; imp other ok; imp data:tex ok; imp blob ok; eval EvalError; fetch ok; import self ok; import other ok; import data ok; nest ok'
run blob "worker-src blob:; script-src 'nonce-n' 'self'; connect-src 'none'" "" \
	'M imp /i.js?s ok; imp other NetworkError; imp data:tex NetworkError; imp blob NetworkError; eval EvalError; fetch TypeError; import self ok; import other TypeError; import data TypeError; nest error'
run http "$N 'self'" "" "$ALL"
run http "" "script-src 'none'" \
	'M imp /i.js?s NetworkError; imp other NetworkError; imp data:tex NetworkError; imp blob NetworkError; eval EvalError; fetch ok; import self TypeError; import other TypeError; import data TypeError; nest error'
run http "" "script-src 'nonce-n' 'strict-dynamic'" \
	'M imp /i.js?s ok; imp other ok; imp data:tex ok; imp blob ok; eval EvalError; fetch ok; import self ok; import other ok; import data ok; nest ok'
run http "" "script-src 'self' blob:; worker-src 'none'" \
	'M imp /i.js?s ok; imp other NetworkError; imp data:tex NetworkError; imp blob ok; eval EvalError; fetch ok; import self ok; import other TypeError; import data TypeError; nest error'
run data "$N data:" "" \
	'M imp /i.js?s NetworkError; imp other NetworkError; imp data:tex ok; imp blob NetworkError; eval EvalError; fetch ok; import self TypeError; import other TypeError; import data ok; nest ok'
run data "worker-src data:; $N 'self'" "" \
	'M imp /i.js?s ok; imp other NetworkError; imp data:tex NetworkError; imp blob NetworkError; eval EvalError; fetch ok; import self ok; import other TypeError; import data TypeError; nest ok'
run redir "$N 'self'" "" "$ALL"
run redir "worker-src /w.js $R; $N" "" "$ALL"
run redir "worker-src $R; $N" "" "$ALL"

# A worker the owner's policy refuses does not start: an error at the Worker and a report at the document.
DENIED='ERR Event undefined
PV worker-src enforce true'
run blob "worker-src 'none'; $N" "" "$DENIED"
run http "worker-src 'none'; $N" "" "$DENIED"
run data "worker-src 'none'; $N" "" "$DENIED"

# A module worker's static imports are asked of the maker's worker-src, then it runs under its own policy.
for how in mod modx bmod; do
	case $how in
	mod) ok='M module root ok' ;;
	modx) ok='M module cross ok' ;;
	bmod) ok='M module blob ok' ;;
	esac
	other=$ok
	if [ "$how" = modx ]; then other='ERR Event undefined'; fi
	run $how "" "" "$ok"
	run $how "$N 'self' blob:" "" "$other"
	run $how "$N 'strict-dynamic'" "script-src 'none'" "$ok"
	run $how "$N; worker-src 'self' blob:" "" "$other"
	run $how "" "worker-src 'none'; script-src 'self'" "$ok"
	run $how "" "worker-src 'self'; script-src 'none'" "$ok"
done

# importScripts takes a TrustedScriptURL under a page that requires Trusted Types.
heard "http://127.0.0.1:$port/tt" trusted-types \
	"M imp TypeError Failed to execute 'importScripts' on 'WorkerGlobalScope': This document requires 'TrustedScriptURL' assignment.; timp ok; eval EvalError; teval 1"

if [ "$status" -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit "$status"
