#!/bin/sh
# Checks the order in which modules with a top-level await are evaluated: an
# importer waits for the end of what it imports (static imports, cycles and
# import()), a rejection reaches the importers and is reported, a worker's
# modules behave the same, and a graph whose frame was removed runs nothing.
# Each page's lines are compared with the order the language gives.  The worker
# pages run with --threads only (a view of one thread has no Worker).  A
# loopback server (python3) serves the pages.
# Last line: browser-module-await-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-module-await-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-module-await-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-module-await}
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import functools, http.server, os, re, subprocess, sys, threading

# What each page starts with: R() writes a line, E() the name of what a read throws, and errors and unhandled rejections are written too.
PRE = '''<!DOCTYPE html><meta charset=utf-8><script>
function R(){console.log('@R '+[].map.call(arguments,function(x){return typeof x=='string'?x:x===undefined?'undefined':JSON.stringify(x)}).join(' | '))}
function E(f){try{var v=f();return v===undefined?'undefined':v}catch(e){return e.name}}
window.addEventListener('error',function(e){console.log('@ERR '+e.message)});window.addEventListener('unhandledrejection',function(e){console.log('@REJ '+e.reason)});
</script>
'''

# Every case: its number, the settle time, whether it needs a Worker, the page, the other files and the lines expected.
CASES = []

def case(number, ms, page, files, lines, worker=False):
    CASES.append((number, ms, worker, page, files, lines))

# An importer waits for a module that awaits.
case('1', 1200, "<script type=module>import './a.js';R('after-import')</script>",
    {'a.js': "R('1a');await new Promise(r=>setTimeout(r,300));R('1b');"},
    ['1a', '1b', 'after-import'])

# The importer reads the value set after the await; a sibling without await runs in between.
case('2', 1200, "<script type=module>import {v} from './a.js';import './b.js';import './c.js';R('main',v)</script>",
    {'a.js': "R('a1');export let v='early';await new Promise(r=>setTimeout(r,400));v='late';R('a2');",
     'b.js': "R('b');",
     'c.js': "R('c1');await new Promise(r=>setTimeout(r,100));R('c2');"},
    ['a1', 'b', 'c1', 'c2', 'a2', 'main | late'])

# Several importers of one module that awaits, one of which awaits itself.
case('3', 1200, "<script type=module>import './p.js';import './q.js';import './r.js';R('main')</script>",
    {'a.js': "R('a1');await new Promise(r=>setTimeout(r,200));R('a2');",
     'p.js': "import './a.js';R('p');",
     'q.js': "import './a.js';R('q1');await 0;R('q2');",
     'r.js': "import './a.js';import './q.js';R('r');"},
    ['a1', 'a2', 'p', 'q1', 'q2', 'r', 'main'])

# A cycle of two modules that await.
case('4', 1200, "<script type=module>import {x} from './a.js';import {y} from './b.js';R('main',x,y)</script>",
    {'a.js': "import {y,fb} from './b.js';R('a1',fb());export let x=1;await new Promise(r=>setTimeout(r,200));R('a2',y);x=2;",
     'b.js': "import {x} from './a.js';export let y=5;export function fb(){return 'fb'};R('b1',E(()=>x));await new Promise(r=>setTimeout(r,100));R('b2',E(()=>x));y=6;"},
    ['b1 | ReferenceError', 'b2 | ReferenceError', 'a1 | fb', 'a2 | 6', 'main | 2 | 6'])

# A module that throws after its await: the importer does not run, and each later import() rejects with the same reason.
case('5', 1200, "<script type=module>import './a.js';R('main')</script><script type=module>R('second');import('./a.js').then(()=>R('ok'),e=>R('rej',e.message,e===window.err));setTimeout(()=>import('./a.js').then(()=>R('ok'),e=>R('rej2',e.message,e===window.err)),500)</script>",
    {'a.js': "R('a1');await new Promise(r=>setTimeout(r,200));window.err=new Error('boom');throw err;"},
    ['a1', 'second', '@ERR Uncaught Error: boom', 'rej | boom | true', 'rej2 | boom | true'])

# import() waits for the module and for what it imports.
case('6', 1200, "<script type=module>R('s');import('./m.js').then(n=>R('ns',n.k));setTimeout(()=>import('./a.js').then(n=>R('a-ns',n.v)),50)</script>",
    {'m.js': "import {v} from './a.js';R('m');export let k='k'+v;await new Promise(r=>setTimeout(r,100));k+='!';",
     'a.js': "export let v=1;R('a1');await new Promise(r=>setTimeout(r,200));v=2;R('a2');"},
    ['s', 'a1', 'a2', 'm', 'a-ns | 2', 'ns | k2!'])

# The errors of a root itself, before and after an await.
case('7', 1000, "<script type=module>await new Promise(r=>setTimeout(r,100));throw new Error('late')</script><script type=module>throw new Error('sync')</script><script type=module>await 0;throw new Error('micro')</script>",
    {}, ['@ERR Uncaught Error: sync', '@ERR Uncaught Error: micro', '@ERR Uncaught Error: late'])

# A second script waits for the module too.
case('8', 1200, "<script type=module>import './a.js';R('main1')</script><script type=module>import './a.js';R('main2')</script><script type=module>R('main3')</script>",
    {'a.js': "R('a1');await new Promise(r=>setTimeout(r,200));R('a2');"},
    ['a1', 'main3', 'a2', 'main1', 'main2'])

# A sibling that throws while a module awaits: the other importer of that module still runs.
case('9', 1200, "<script type=module>import './a.js';import './b.js';import './c.js';R('main')</script><script type=module>import './a.js';R('two')</script>",
    {'a.js': "R('a1');await new Promise(r=>setTimeout(r,200));R('a2');",
     'b.js': "R('b');throw new Error('b-throws');",
     'c.js': "R('c');"},
    ['a1', 'b', '@ERR Uncaught Error: b-throws', 'a2', 'two'])

# The load of the script and of the page does not wait for an await.
case('10', 1200, "<script>addEventListener('load',()=>R('load'));addEventListener('DOMContentLoaded',()=>R('dcl'))</script><script type=module src=m.js onload=\"R('script-load')\" onerror=\"R('script-error')\"></script>",
    {'m.js': "import './a.js';R('main');",
     'a.js': "R('a1');await new Promise(r=>setTimeout(r,300));R('a2');"},
    ['a1', 'script-load', 'dcl', 'load', 'a2', 'main'])

# A module worker waits.
case('11', 1500, "<script>var w=new Worker('w.js',{type:'module'});w.onmessage=e=>R('w',e.data);w.onerror=e=>{R('werr',e.message);e.preventDefault()}</script>",
    {'w.js': "import './a.js';postMessage('main');",
     'a.js': "postMessage('a1');await new Promise(r=>setTimeout(r,200));postMessage('a2');"},
    ['w | a1', 'w | a2', 'w | main'], worker=True)

# A module with an await that is never reached is still asynchronous.
case('12', 1200, "<script type=module>import './a.js';R('main');Promise.resolve().then(()=>R('m-main'))</script><script type=module>R('next')</script>",
    {'a.js': "R('a');queueMicrotask(()=>R('micro1'));if(0)await 0;queueMicrotask(()=>R('micro2'));"},
    ['a', 'micro1', 'micro2', 'main', 'm-main', 'next'])

# A cycle of three with an await at its end, imported by two scripts.
case('13', 1500, "<script type=module>import './a.js';R('main')</script><script type=module>import './c.js';R('other')</script>",
    {'a.js': "import './c.js';R('a');",
     'c.js': "import './d.js';R('c');",
     'd.js': "import './a.js';R('d1');await new Promise(r=>setTimeout(r,200));R('d2');"},
    ['d1', 'd2', 'c', 'a', 'main', 'other'])

# One of two awaited modules throws: the importer of both fails at once, the other one's importer waits on.
case('14', 1200, "<script type=module>import './a.js';import './b.js';R('main')</script><script type=module>import './b.js';R('two')</script>",
    {'a.js': "R('a1');await new Promise(r=>setTimeout(r,100));throw new Error('a-late');",
     'b.js': "R('b1');await new Promise(r=>setTimeout(r,300));R('b2');"},
    ['a1', 'b1', '@ERR Uncaught Error: a-late', 'b2', 'two'])

# import() of a graph that fails after an await rejects; a namespace is live after the await.
case('15', 1200, "<script type=module>try{await import('./x.js');R('x ok')}catch(e){R('x',e.name)}var p=import('./a.js');R('called');R('ns',(await p).v)</script>",
    {'a.js': "export let v=1;await new Promise(r=>setTimeout(r,100));v=2;",
     'x.js': "import './y.js';R('x body');",
     'y.js': "await new Promise(r=>setTimeout(r,100));null.f();"},
    ['x | TypeError', 'called', 'ns | 2'])

# A worker's module that throws after an await reports an error at the Worker.
case('16', 1500, "<script>var w=new Worker('w.js',{type:'module'});w.onmessage=e=>R('w',e.data);w.onerror=e=>{R('werr',e.message);e.preventDefault()};w.postMessage('hi')</script>",
    {'w.js': "import './a.js';onmessage=e=>postMessage('got '+e.data);postMessage('main');",
     'a.js': "postMessage('a1');await new Promise(r=>setTimeout(r,100));throw new Error('w-late');"},
    ['w | a1', 'werr | Uncaught Error: w-late'], worker=True)

# import() in a worker's module.
case('17', 1500, "<script>var w=new Worker('w.js',{type:'module'});w.onmessage=e=>R('w',e.data)</script>",
    {'w.js': "postMessage('s');import('./a.js').then(n=>postMessage('ns '+n.v));",
     'a.js': "export let v=1;await new Promise(r=>setTimeout(r,100));v=2;"},
    ['w | s', 'w | ns 2'], worker=True)

# A frame removed while its module waits runs nothing more.  The module asks for the removal itself, so the order does
# not depend on how fast the frame loads; it keeps the parent in a global, as a removed frame has no parent.
case('18', 1500, "<script>function go(){document.querySelector('iframe').remove();R('removed')}</script><iframe src=f.html></iframe>",
    {'f.html': "<script type=module src=m.js></script>",
     'm.js': "import './a.js';up.R('main-ran');",
     'a.js': "window.up=parent;up.R('a1');up.setTimeout(up.go,50);await new Promise(r=>setTimeout(r,300));up.R('a2');"},
    ['a1', 'removed'])

# The same, the awaited promise settled by the parent's timer after the frame's modules are let go.
case('19', 1500, "<script>function go(){document.querySelector('iframe').remove();R('removed')}</script><iframe src=f.html></iframe>",
    {'f.html': "<script type=module src=m.js></script>",
     'm.js': "import './a.js';up.R('main-ran');",
     'a.js': "window.up=parent;up.R('a1');up.setTimeout(up.go,50);await new Promise(r=>up.setTimeout(r,400));up.R('a2');"},
    ['a1', 'removed', 'a2'])

# One module imported by several statements of one importer is waited for once.
case('20', 1200, "<script type=module>import {v} from './a.js';import w from './a.js';import {v as u,default as d} from './a.js';R('main',v,w,u,d)</script>",
    {'a.js': "export let v=1;export default 2;R('a1');await new Promise(r=>setTimeout(r,100));R('a2');"},
    ['a1', 'a2', 'main | 1 | 2 | 1 | 2'])

# A module that awaits an import() of itself never ends; the page loads all the same.
case('21', 1200, "<script>addEventListener('load',()=>R('load'))</script><script type=module src=s.js onload=\"R('script-load')\"></script>",
    {'s.js': "R('s1');await import('./s.js');R('never')"},
    ['s1', 'script-load', 'load'])

# The same in a worker.
case('22', 1200, "<script>var w=new Worker('w.js',{type:'module'});w.onmessage=e=>R('w',e.data)</script>",
    {'w.js': "postMessage('s1');await import('./w.js');postMessage('never');"},
    ['w | s1'], worker=True)

top = os.path.join(sys.argv[2], 'www')
for number, ms, worker, page, files, lines in CASES:
    directory = os.path.join(top, number)
    os.makedirs(directory, exist_ok=True)
    with open(os.path.join(directory, 'i.html'), 'w') as out:
        out.write(PRE + page)
    for file_name, text in files.items():
        with open(os.path.join(directory, file_name), 'w') as out:
            out.write(text)

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass
    def end_headers(self):
        self.send_header('Cache-Control', 'no-store')
        super().end_headers()

# A browser that ends while a request is on its way (a favicon) is no failure of the test.
http.server.ThreadingHTTPServer.handle_error = lambda *a: None
server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=top))
threading.Thread(target=server.serve_forever, daemon=True).start()
base = 'http://127.0.0.1:%d' % server.server_port
browser = sys.argv[1]
wanted = sys.argv[3:]
bad = 0

for number, ms, worker, page, files, lines in CASES:
    if wanted and number not in wanted:
        continue
    for label, extra in (('1t', []), ('mt', ['--threads'])):
        if worker and label == '1t':
            continue
        command = [browser, '--run', '--async'] + extra + ['--width=800', '--height=600', '--settle-ms=%d' % ms, base + '/' + number + '/i.html']
        try:
            done = subprocess.run(command, capture_output=True, text=True, errors='replace', timeout=60)
            status = done.returncode
            got = [m.group(1).rstrip() for m in re.finditer(r'(@(?:R|ERR|REJ) .*)', done.stdout + done.stderr)]
        except subprocess.TimeoutExpired:
            status = 'timeout'
            got = []
        got = [line[3:] if line.startswith('@R ') else line for line in got]
        if status != 0 or got != lines:
            print('FAIL %s-%s status=%s' % (number, label, status))
            print('  got: ', ' || '.join(got))
            print('  want:', ' || '.join(lines))
            bad += 1
        else:
            print('PASS %s-%s' % (number, label))

server.shutdown()
sys.exit(1 if bad else 0)
PY

if "$python" -I "$work/run.py" "$browser" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
