#!/bin/sh
# Checks the page's style engine that is kept when sheets arrive or change: the
# geometry and computed values of pages that add, remove, move, edit and load
# sheets are the same with a kept engine (BROWSER_LAYOUT_CACHE=on and verify)
# as with a new one for each change (off), and the arrivals of sheets make no
# new engine.  It serves its pages and sheets on 127.0.0.1.
# Last line: browser-sheets-kept-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-sheets-kept-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-sheets-kept.XXXXXX")}
name=browser-sheets-kept-host-test
font=$root/userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
[ -f "$font" ] || { echo "$name: FAIL (font)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/driver.py" <<'PY'
import os
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

browser, work, font_path = sys.argv[1], sys.argv[2], sys.argv[3]
with open(font_path, 'rb') as stream:
    FONT = stream.read()

# Sixty rounds of random changes to the sheets and the classes (the seed is the query), with shadow trees among them; each
# round notes a hash of every element's box and computed values.
RAND = r'''<!doctype html><meta charset=utf-8><title>rand</title><style>body{font:14px sans-serif;margin:0} .c0{margin:1px}</style><div id=w></div><script>
var sd=+(location.search.slice(1)||1);function R(n){sd=(sd*1103515245+12345)&0x7fffffff;return (sd>>8)%n}
var h='';for(var i=0;i<40;i++)h+='<div class="c'+i%5+' d'+i%7+'"><p id=p'+i+' class="z'+i%3+'">t'+i+' <b>b</b><i class=u'+i%4+'>i</i></p></div>';w.innerHTML=h;
for(var i=0;i<4;i++){w.children[i*9].attachShadow({mode:'open'}).innerHTML='<style>b{padding:1px} ::slotted(p){margin:2px}</style><b class=u1>s</b><slot></slot>'}
var P=['width:','margin:','padding:','font-size:'],S=[],out=[];
function sel(){return ['.c'+R(6),'.d'+R(8)+' b','#p'+R(40),'.z'+R(4)+'>i','.c'+R(5)+'+.d'+R(7),'.u'+R(5)+'::before','p:nth-child('+(1+R(3))+')','div:has(.u'+R(4)+')','.z'+R(3)+':not(.q)'][R(9)]}
function rule(){var s=sel();return s+'{'+(s.indexOf('::')>0?'content:"x'+R(3)+'";':'')+P[R(4)]+(10+R(20))+'px;color:rgb('+R(200)+',0,0)}'}
function css(){var t='';for(var k=R(4);k>=0;k--)t+=rule();return R(12)==0?'@layer a{'+t+'}':R(10)==0?'@media (min-width:'+R(2)*4000+'px){'+t+'}':R(15)==0?'':t}
function op(){var r=R(10),s;if(r<4||!S.length){s=document.createElement('style');s.textContent=css();var at=S.length&&R(3)==0?S[R(S.length)]:null;if(at)at.parentNode.insertBefore(s,at);else (R(2)?document.head:w.children[R(40)]).appendChild(s);S.push(s)}
else{var i=R(S.length);s=S[i];if(r<6){s.remove();S.splice(i,1)}else if(r==6)s.textContent=css();else if(r==7)s.disabled=!s.disabled;else if(r==8)document.head.appendChild(s);else{var q=w.children[R(40)];if(q.shadowRoot)q.shadowRoot.firstChild.textContent='b{width:'+R(50)+'px;'+P[R(4)]+R(20)+'px}';else q.className='c'+R(7)+' d'+R(8)}}}
function snap(){var s='';document.querySelectorAll('body *').forEach(function(e){if(e.tagName=='SCRIPT'||e.tagName=='STYLE')return;var r=e.getBoundingClientRect(),c=getComputedStyle(e),b=getComputedStyle(e,'::before');s+=[r.x,r.y,r.width,r.height].map(function(v){return Math.round(v*8)/8})+c.color+c.fontSize+c.margin+c.padding+b.content+b.color+';';if(e.shadowRoot)s+=JSON.stringify(e.shadowRoot.querySelector('b').getBoundingClientRect())});var h=0;for(var i=0;i<s.length;i++)h=(h*31+s.charCodeAt(i))|0;out.push(h)}
onload=function(){for(var i=0;i<60;i++){for(var k=R(3);k>=0;k--)op();snap()}console.log('RAND '+out.join(' '))}
</script>
'''

# Twenty-five kinds of change of the sheets one after another, a snapshot of every element after each.
STEPS = r'''<!doctype html><meta charset=utf-8><title>sh</title>
<style id=s0>body{font:14px sans-serif;margin:0} .x{width:100px;border:1px solid} .y{margin:3px} @layer a,b; @layer b{.z{color:green}}</style>
<div id=w></div>
<script>
var w=document.getElementById('w'),out=[],h='';
for(var i=0;i<150;i++)h+='<div class="x lk"><p class=y>row '+i+' <b class=z>text</b></p><span class=k>k</span></div>';w.innerHTML=h;
function st(t,at){var s=document.createElement('style');s.textContent=t;if(at)document.head.insertBefore(s,document.head.firstChild);else document.head.appendChild(s);return s}
function ln(r,u){var l=document.createElement('link');l.rel=r;l.href=u;document.head.appendChild(l);return l}
function snap(n){var s='';w.querySelectorAll('*').forEach(function(e){var r=e.getBoundingClientRect(),c=getComputedStyle(e);s+=[r.x,r.y,r.width,r.height].map(function(v){return Math.round(v*4)/4}).join(',')+','+c.fontSize+c.color+c.opacity+c.animationName+';'});var h=0;for(var i=0;i<s.length;i++)h=(h*31+s.charCodeAt(i))|0;out.push(n+':'+h)}
var L,S,E,K;
var steps={empty:function(){E=st('')},font:function(){st('@font-face{font-family:Q;src:url(none2.woff2)}')},preload:function(){ln('preload','a.css').as='style'},icon:function(){ln('icon','x.ico')},link:function(){L=ln('stylesheet','a.css')},linkfont:function(){ln('stylesheet','f.css')},
rule:function(){S=st('.y{margin:5px;font-size:15px}')},first:function(){st('.y{color:purple;font-size:20px} .x{padding:1px}',1)},fill:function(){E.textContent='.k{font-weight:bold}'},kf:function(){st('.never{opacity:0}');w.style.animationName='mv';K=st('@keyframes mv{from{opacity:.5}to{opacity:.5}} .k{animation:mv 100s infinite}')},
layer:function(){st('@layer a{.z{color:red}} @layer c{.z{color:orange}}')},media:function(){st('.x{border-width:2px}').media='(min-width:100px)'},attr:function(){L.setAttribute('data-q','1')},both:function(){st('.y{padding:2px}');w.appendChild(w.firstChild);w.children[3].className='x'},
dis:function(){L.disabled=true},en:function(){L.disabled=false},insr:function(){S.sheet.insertRule('.y{letter-spacing:1px}',1)},same:function(){st('.y{margin:5px;font-size:15px}')},rmv:function(){S.remove()},rmE:function(){E.remove()},shadow:function(){var r=w.children[5].attachShadow({mode:'open'});r.innerHTML='<style>p{color:teal;font-size:30px} :host{height:50px}</style><p>sh</p><slot></slot>'},
after:function(){st('p{text-indent:4px}')},prop:function(){st('@property --m{syntax:"<length>";inherits:false;initial-value:7px} .z{margin-left:var(--m)}')},rmK:function(){K.remove()},move:function(){document.head.appendChild(document.getElementById('s0'))}};
var n=Object.keys(steps),k=0;
function step(){if(k<n.length){var m=n[k++];steps[m]();requestAnimationFrame(function(){requestAnimationFrame(function(){setTimeout(function(){snap(m);step()},120)})})}else{console.log('SNAPALL '+out.join(' '))}}
snap('init');setTimeout(step,200);
</script>
'''

# Keyframes and a font that arrive later, classes, ids, attributes and types no sheet named before, a shadow tree, a
# transition, counters, :has(), media, the CSSOM and adopted sheets.
EDGE = r'''<!doctype html><meta charset=utf-8><title>edge</title>
<style id=s0>body{font:16px sans-serif;margin:0} #an,#an2{animation:late 1s infinite;width:50px;height:10px} #fw,#fw2{font-family:LateFace,sans-serif;display:inline-block} #tr{transition:width .2s;width:10px;height:5px} #ct li{list-style:none}</style>
<div id=an></div><div id=an2 style="opacity:1"></div><span id=fw>iiiiiiiiii</span><br><div id=tr></div>
<div id=nw class="neverseen other"></div><div id=neverid></div><section data-neverattr=1></section><neverel></neverel>
<ul id=ct><li>a<li>b<li>c</ul><div id=host class=hc></div><div id=hq><p>q</p></div><p id=pc style="--v:3px">pc</p>
<script>
var E=[];['animationstart','animationend','animationcancel','transitionstart','transitionend'].forEach(function(n){addEventListener(n,function(e){E.push(n+'@'+e.target.id)},true)});
var g=function(i,p,s){return getComputedStyle(document.getElementById(i)||document.querySelector(i),s)[p]};
function st(t,m){var s=document.createElement('style');if(m)s.media=m;s.textContent=t;document.head.appendChild(s);return s}
var W=function(t){return new Promise(function(r){setTimeout(r,t)})};
function L(n,v){console.log('EDGE '+n+' '+v)}
onload=async function(){await W(200);var r=host.attachShadow({mode:'open'});r.innerHTML='<b class="shneverseen">s</b>';host.offsetHeight;await W(50);
var k=st('@keyframes late{from{width:50px}to{width:50px}}');await W(200);L('kf',E.join()+' '+an.getAnimations().length);E=[];
k.remove();await W(100);L('kfgone',E.join()+' '+an.getAnimations().length);E=[];
var w0=fw.offsetWidth;st('@font-face{font-family:LateFace;src:url(m.ttf)}');await W(600);L('font',w0!=fw.offsetWidth);
st('.neverseen{width:77px} #neverid{width:78px} [data-neverattr]{width:79px} neverel{display:block;width:80px}');L('names',[g('nw','width'),g('neverid','width'),g('section','width'),g('neverel','width')]);
var b=r.querySelector('b');var x=document.createElement('style');x.textContent='.shneverseen{color:rgb(1,2,3)}';r.appendChild(x);L('shadowclass',getComputedStyle(b).color);
var T=st('#tr{width:110px}');tr.offsetWidth;await W(400);L('trans',E.join()+' '+tr.offsetWidth);E=[];
var c=st('#ct{counter-reset:q} #ct li{counter-increment:q} #ct li::before{content:counter(q) "-----"}');L('counter',ct.offsetHeight+' '+g('#ct li','content','::before'));
st('#nw::before{content:"zz";display:block;height:33px}');L('before',nw.offsetHeight);
st('#hq:has(p){height:91px}');L('has',hq.offsetHeight);hq.firstChild.remove();L('hasgone',hq.offsetHeight);
st('#pc{width:calc(var(--v)*5);height:12px}');L('var',pc.offsetWidth);
var pr=st('#neverid{height:19px}','print');L('print',neverid.offsetHeight);pr.media='all';L('all',neverid.offsetHeight);
var l=document.createElement('link');l.rel='stylesheet';l.href='/d/80/rule?9';var got=0;l.onload=function(){got=1};document.head.appendChild(l);document.body.className='never9';for(var i=0;i<40&&!got;i++){await W(10)}
L('late',g('body','marginLeft')+' '+hq.getBoundingClientRect().left);
var u=st('');u.textContent='#hq{height:5px !important}';L('edit',hq.offsetHeight);u.textContent='#hq{height:6px !important}';L('edit2',hq.offsetHeight);u.disabled=true;L('dis',hq.offsetHeight);u.sheet&&(u.disabled=false);u.sheet.insertRule('#hq{height:8px !important}',1);L('ins',hq.offsetHeight);
var cs=new CSSStyleSheet();cs.replaceSync('#hq{width:123px}');document.adoptedStyleSheets=[cs];L('adopt',hq.offsetWidth);cs.replaceSync('#hq{width:124px}');L('adopt2',hq.offsetWidth);document.adoptedStyleSheets=[];L('adopt0',hq.offsetWidth>124);
L('done',1)}
</script>
'''

# One thing that only a late sheet brings, on a page where nothing else moves: a font, keyframes for a pseudo-element,
# for a class and for the same height.
SOLO = r'''<!doctype html><meta charset=utf-8><style>body{font:16px sans-serif;margin:0} #fw{font-family:LateFace,sans-serif;height:20px} .an{animation:late 1s infinite;width:50px;height:20px} #ps::before{content:"";display:block;width:5px;height:20px;animation:late 1s infinite} p{height:30px}</style>
<div><div><div id=ps><i>i</i></div></div><div><div id=fw>iiiiiiiiii</div></div><p>x</p><div><div id=an>q</div></div></div>
<script>var E=[];addEventListener('animationstart',function(e){E.push(e.target.id+(e.pseudoElement||""))},true);
var W=function(t){return new Promise(function(r){setTimeout(r,t)})},q=location.search.slice(1);
function ln(u){var l=document.createElement('link');l.rel='stylesheet';l.href=u;document.head.appendChild(l)}
var tw=function(){var r=document.createRange();r.selectNodeContents(fw);return r.getBoundingClientRect().width};
onload=async function(){if(q!='ps')ps.id='none';if(q=='an'||q=='same')an.className='an';fw.offsetWidth;await W(200);var a=tw();ln(q=='font'?'lf.css?slow':q=='same'?'kfs.css?slow':'kf3.css?slow');fw.offsetWidth;await W(900);console.log('EDGE solo '+q+' '+E.join()+' font='+(a!=tw())+' ps='+(q=='ps'?document.getElementById('ps').offsetHeight:0)+' an='+an.offsetHeight+' '+document.getAnimations().length)}
</script>
'''

# A <style> moved in its tree: the root of its implicit @scope is where it is.
SCOPE = r'''<!doctype html><meta charset=utf-8><style>body{margin:0}</style><div id=a class=n><i>a</i></div><div id=b class=n><i>b</i></div><script>
var g=function(){return a.offsetHeight+' '+b.offsetHeight};
onload=function(){g();var s=document.createElement('style');s.textContent='@scope{:scope{height:50px}}';a.appendChild(s);console.log('EDGE sc1 '+g());
b.insertBefore(s,b.firstChild);console.log('EDGE sc2 '+g());
var e=document.createElement('style');e.textContent='#a{height:9px}';document.head.appendChild(e);console.log('EDGE sc3 '+g());document.body.appendChild(e);console.log('EDGE sc4 '+g())}
</script>
'''

# Ten sheets that arrive one after another on a page of many elements (none: the page alone).
ARRIVE = r'''<!doctype html><meta charset=utf-8><style>body{font:14px sans-serif;margin:0} .card{width:180px;border:1px solid} .t{font-weight:bold} .p::before{content:"x"}</style><div id=w></div><script>
var w=document.getElementById('w'),h='';for(var i=0;i<300;i++)h+='<div class="card c'+(i%5)+'"><p class=t>title</p><span class=k'+(i%10)+'>a</span><span class=p><b>text</b></span></div>';w.innerHTML=h;
var q=location.search.slice(1),W=function(t){return new Promise(function(r){setTimeout(r,t)})};
onload=async function(){await W(300);if(q=='none')return;for(var i=0;i<10;i++){await new Promise(function(r){var l=document.createElement('link');l.rel='stylesheet';l.href='/d/60/rule?'+i;l.onload=r;document.head.appendChild(l);w.offsetHeight});await W(60)}}
</script>
'''

PAGES = {'/rand.html': RAND, '/sh.html': STEPS, '/edge.html': EDGE, '/solo.html': SOLO, '/scope.html': SCOPE,
         '/arrive.html': ARRIVE}
SHEETS = {
    '/a.css': '.lk{color:blue;padding:4px}',
    '/f.css': '@font-face{font-family:Zed;src:url(none.woff2)}',
    '/lf.css': '@font-face{font-family:LateFace;src:url(m.ttf)}',
    '/kf3.css': '@keyframes late{from{height:35px}to{height:35px}}',
    '/kfs.css': '@keyframes late{from{height:20px}to{height:20px}}',
}


class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def answer(self, status, mime, body):
        self.send_response(status)
        self.send_header('Content-Type', mime)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path, _, query = self.path.partition('?')
        if query == 'slow':
            time.sleep(0.15)
        if path in PAGES:
            self.answer(200, 'text/html', PAGES[path].encode())
        elif path in SHEETS:
            self.answer(200, 'text/css', SHEETS[path].encode())
        elif path == '/m.ttf':
            self.answer(200, 'font/ttf', FONT)
        elif path.startswith('/d/'):
            # /d/MS/rule?N answers after MS milliseconds with rules of its own.
            time.sleep(int(path.split('/')[2]) / 1000.0)
            self.answer(200, 'text/css', ('.k%s{color:red} .never%s{margin:1px}' % (query, query)).encode())
        else:
            self.answer(404, 'text/plain', b'')

    def log_message(self, *arguments):
        pass


server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
base = 'http://127.0.0.1:%d' % server.server_address[1]
failures = 0


def fail(text):
    global failures
    failures += 1
    print('FAIL', text)


def run(page, mode, extra=()):
    environment = dict(os.environ)
    environment.pop('BROWSER_SHEETS', None)
    environment['BROWSER_LAYOUT_CACHE'] = mode
    environment['BROWSER_LAYOUT_CACHE_STATS'] = '1'
    command = [browser, '--run', '--threads', '--settle-ms=20000'] + list(extra) + [base + page]
    try:
        done = subprocess.run(command, env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    except subprocess.TimeoutExpired:
        fail('%s %s: timed out' % (page, mode))
        return ''
    text = done.stdout.decode('utf-8', 'replace')
    name = page.lstrip('/').replace('?', '.').replace('=', '-')
    with open(os.path.join(work, '%s.%s.log' % (name, mode)), 'w') as stream:
        stream.write(text)
    if done.returncode != 0:
        fail('%s %s: exit %d' % (page, mode, done.returncode))
    return text


def told(text):
    return [line for line in text.splitlines() if line.split(' ')[0] in ('RAND', 'SNAPALL', 'EDGE')]


def compare(page, last):
    # The new engine of each change (off) is what a kept one (on, and verify, which compares inside too) must give.
    lines = {}
    for mode in ('off', 'on', 'verify'):
        text = run(page, mode)
        lines[mode] = told(text)
        if not lines[mode] or not lines[mode][-1].startswith(last):
            fail('%s %s: the page did not finish' % (page, mode))
        if mode == 'verify' and ' mismatches=0 ' not in text:
            fail('%s verify: mismatches' % page)
    for mode in ('on', 'verify'):
        if lines[mode] != lines['off']:
            differ = [line for line in lines[mode] if line not in lines['off']]
            fail('%s %s differs from off: %s' % (page, mode, ' | '.join(differ)[:400]))
    return lines['on']


def expect(page, lines, wanted):
    for line in wanted:
        if line not in lines:
            fail('%s: no line %r' % (page, line))


# Random changes of the sheets.
for seed in range(1, 17):
    lines = compare('/rand.html?%d' % seed, 'RAND ')
    if lines and len(lines[-1].split()) != 61:
        fail('/rand.html?%d: not sixty rounds' % seed)

# The kinds of change one after another: the start, and one snapshot after each of the twenty-five.
lines = compare('/sh.html', 'SNAPALL ')
if lines and len(lines[-1].split()) != 27:
    fail('/sh.html: not every step')

# The values follow from the sheets: the box heights of the counter list depend on the fonts and are only compared.
lines = compare('/edge.html', 'EDGE done')
expect('/edge.html', lines, [
    'EDGE kf animationstart@an,animationstart@an2 1',
    'EDGE kfgone animationcancel@an,animationcancel@an2 0',
    'EDGE font true',
    'EDGE names 77px,78px,79px,80px',
    'EDGE shadowclass rgb(1, 2, 3)',
    'EDGE trans transitionstart@tr,transitionend@tr 110',
    'EDGE before 33',
    'EDGE has 91',
    'EDGE hasgone 0',
    'EDGE var 15',
    'EDGE print 0',
    'EDGE all 19',
    'EDGE late 1px 1',
    'EDGE edit 5',
    'EDGE edit2 6',
    'EDGE dis 0',
    'EDGE ins 8',
    'EDGE adopt 123',
    'EDGE adopt2 124',
    'EDGE adopt0 true',
])
if lines and not any(line.startswith('EDGE counter ') and line.endswith(' counter(q) "-----"') for line in lines):
    fail('/edge.html: the counter content')

# The late font changes the width; the keyframes give the height of 35px (20px for the same height) and one animation.
# The events of a ::before's animation are the element's, and name the pseudo-element.
for kind in ('font', 'ps', 'an', 'same'):
    page = '/solo.html?%s' % kind
    lines = compare(page, 'EDGE solo ')
    if not lines:
        continue
    words = lines[-1].split(' ')
    values = dict(word.split('=', 1) for word in words if '=' in word)
    seen = (values.get('font'), words[-1], words[3])
    if kind == 'font' and seen != ('true', '0', ''):
        fail('%s: %r' % (page, lines[-1]))
    if kind == 'ps' and (seen != ('false', '1', 'ps::before') or int(values['ps']) - int(values['an']) != 35):
        fail('%s: %r' % (page, lines[-1]))
    if kind == 'an' and (seen != ('false', '1', 'an') or values['an'] != '35'):
        fail('%s: %r' % (page, lines[-1]))
    if kind == 'same' and (seen != ('false', '1', 'an') or values['an'] != '20'):
        fail('%s: %r' % (page, lines[-1]))

# The scope root moves with the <style>: its box is 50px high, the other one line, and the #a rule beats :scope.
lines = compare('/scope.html', 'EDGE sc4 ')
if len(lines) == 4:
    line_height = lines[0].split(' ')[3]
    if line_height in ('50', '9'):
        fail('/scope.html: line height %s' % line_height)
    expect('/scope.html', lines, ['EDGE sc1 50 ' + line_height, 'EDGE sc2 %s 50' % line_height, 'EDGE sc3 9 50',
                                  'EDGE sc4 9 50'])


def counter(text, key):
    for line in text.splitlines():
        if line.startswith('ZBROWSER STATS final '):
            for word in line.split(' '):
                if word.startswith(key + '='):
                    return int(word.split('=', 1)[1])
    return 0


# The sheets that arrive make no engine: ten arrivals leave the count of a page without them, and the engine is kept.
alone = run('/arrive.html?none', 'on', ('--stats',))
arrived = run('/arrive.html?rule', 'on', ('--stats',))
engines = counter(arrived, 'style.page.engines.count')
kept = counter(arrived, 'style.page.sheets.kept.count')
if engines == 0 or engines != counter(alone, 'style.page.engines.count'):
    fail('/arrive.html: %d engines, %d without the sheets' % (engines, counter(alone, 'style.page.engines.count')))
if kept < 10:
    fail('/arrive.html: the engine kept %d times' % kept)

server.shutdown()
print('failures', failures)
sys.exit(1 if failures else 0)
PY

/usr/bin/python3 -I "$work/driver.py" "$browser" "$work" "$font"
status=$?
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
