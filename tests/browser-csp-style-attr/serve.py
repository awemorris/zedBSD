# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""The server of browser-csp-style-attr-host-test.sh: pages under one
Content-Security-Policy each, on 127.0.0.1 only.

  serve.py PORT_FILE   writes the port into PORT_FILE and serves until it is stopped
"""

import base64
import http.server
import os
import sys

RED = 'color:rgb(255, 0, 0)'
HASH = "'sha256-pqV47A2VGKndXcwx2pJ8C4Hw3VMiWwU++N7DKUEITsw='"

# The page of one policy, given by a meta element: the ways a style is set, and which of them took.
POLICIES = {
    'p1': "style-src 'none'",
    'p2': "style-src 'self'",
    'p3': "style-src 'unsafe-inline'",
    'p4': "style-src-attr 'none'",
    'p5': "style-src 'unsafe-inline'; style-src-attr 'none'",
    'p6': 'style-src ' + HASH,
    'p7': "style-src 'unsafe-hashes' " + HASH,
    'p8': "style-src-elem 'none'",
    'p9': "default-src 'none'; script-src 'unsafe-inline'",
}

WAYS = '''<!DOCTYPE html><meta http-equiv="Content-Security-Policy" content="@POLICY@"><body><p id=a style="@RED@">a</p><p id=b>b</p><p id=c>c</p><p id=d>d</p><p id=e>e</p><div id=f></div>
<script>
var v=[];document.addEventListener('securitypolicyviolation',function(e){if(e.effectiveDirective.indexOf('style')===0)v.push(e.effectiveDirective+'/'+e.blockedURI)});
function g(i){return getComputedStyle(document.getElementById(i)).color==='rgb(255, 0, 0)'?1:0}
var $=function(i){return document.getElementById(i)};
$('b').setAttribute('style','@RED@');$('c').style.color='rgb(255, 0, 0)';$('d').style.cssText='@RED@';$('e').style.setProperty('color','rgb(255, 0, 0)');
$('f').innerHTML='<p id=h style="@RED@">h</p>';
var k=$('a').cloneNode(true);k.id='k';document.body.appendChild(k);
setTimeout(function(){console.log('OUT parser='+g('a')+' setAttribute='+g('b')+' style.color='+g('c')+' cssText='+g('d')+' setProperty='+g('e')+' innerHTML='+g('h')+' clone='+g('k')+' attr='+$('a').getAttribute('style')+' viol='+v.join(','))},300)
</script>'''

# The frames the paths reach for: a document under no policy, and the srcdoc frame of the page under it.
EXTRA = '''T('81',function(){var f=document.createElement('iframe');f.src='/open.html';w.appendChild(f);f.onload=function(){var d=f.contentDocument,e=d.getElementById('o1');st('81 in open frame',e);w.appendChild(e);st('81 moved here, not reset',e);e=d.createElement('p');e.setAttribute('style','color:rgb(81, 0, 2)');w.appendChild(e);st('81b made there',e);
 var z=mk('a82');z.setAttribute('style','color:rgb(82, 0, 1)');d.body.appendChild(z);st('82 refused here, moved to open frame',z);var y=d.importNode(z,true);st('82b import there',y)}});
T('83',function(){var f=document.createElement('iframe');f.srcdoc='<p id=o3 style="color:rgb(83, 0, 1)">s</p>';w.appendChild(f);f.onload=function(){st('83 srcdoc',f.contentDocument.getElementById('o3'))}});'''

# A policy that a meta element brings after elements were parsed and styles were accepted.
LATE = '''<body><p id=a style="color:rgb(1, 0, 1)">x</p><script>var a=document.getElementById('a'),v=[];document.addEventListener('securitypolicyviolation',function(e){v.push(e.blockedURI)});
var m=document.createElement('meta');m.httpEquiv='Content-Security-Policy';m.content="style-src 'none'";document.head.appendChild(m);var o=[getComputedStyle(a).color];
var c=a.cloneNode(true);c.id='c';document.body.appendChild(c);o.push('clone '+getComputedStyle(c).color);a.setAttribute('style','color:rgb(2, 0, 1)');o.push('refused after accepted '+a.style.cssText+' '+getComputedStyle(a).color);
a.setAttribute('style','color:rgb(1, 0, 1)');o.push(a.style.cssText);
setTimeout(function(){o.forEach(function(l){console.log('OUT '+l)});console.log('OUT viol '+v.length)},300)</script>'''

# 'unsafe-hashes' lets one value in.
HASHED = '''<body><p id=a>x</p><script>var a=document.getElementById('a'),v=[],o=[];document.addEventListener('securitypolicyviolation',function(e){v.push(e.sample)});
a.setAttribute('style','color:red');o.push('hashed '+a.style.cssText);a.setAttribute('style','color:blue');o.push('then refused '+a.style.cssText+' attr '+a.getAttribute('style'));a.setAttribute('style','');o.push('empty '+a.style.cssText+' viol soon');a.setAttribute('style','color:red');o.push('hashed again '+a.style.cssText);
setTimeout(function(){o.forEach(function(l){console.log('OUT '+l)});console.log('OUT viol '+v.join(';')+' n='+v.length)},300)</script>'''

XHTML_NS = 'http://www.w3.org/1999/xhtml'

# An XML document under a header's policy: its own elements, and a fragment the XML parser makes later.
XHTML = '''<html xmlns="''' + XHTML_NS + '''"><head><title>x</title></head><body><p id="a" style="color:rgb(1, 0, 1)">x</p><script>var v=[];document.addEventListener('securitypolicyviolation',function(e){v.push(e.sample)});
var d=document.createElementNS("''' + XHTML_NS + '''","div");document.body.appendChild(d);d.innerHTML='&lt;p style="color:rgb(3, 0, 1)"&gt;y&lt;/p&gt;';
setTimeout(function(){var a=document.getElementById('a');console.log('OUT '+a.style.length+' '+getComputedStyle(a).color+' '+a.getAttribute('style')+' fragment '+d.firstChild.style.length+' viol '+v.join(';'))},300)</script></body></html>'''

# An XML document whose meta element brings the policy: what is before it is not asked, what is after it is.
XMLMETA = '''<html xmlns="''' + XHTML_NS + '''"><head><title id="t" style="color:rgb(1, 0, 1)">x</title><meta http-equiv="Content-Security-Policy" content="style-src 'none' 'report-sample'"/></head><body><p id="a" style="color:rgb(2, 0, 1)">x</p><script>var v=[];document.addEventListener('securitypolicyviolation',function(e){v.push(e.sample)});
setTimeout(function(){console.log('OUT meta title='+document.getElementById('t').style.length+' p='+document.getElementById('a').style.length+' viol '+v.join(';'))},300)</script></body></html>'''

# An XML document with no script at all.
XMLPLAIN = '''<html xmlns="''' + XHTML_NS + '''"><head><title>x</title></head><body style="background:rgb(255, 0, 0)"><p>x</p></body></html>'''

# The pictures an SVG's drawing reads style attributes for: gradient stops, a fill, a filter primitive and a nested viewport's overflow.
SVG = '''<!DOCTYPE html><body><svg width="200" height="60">
<defs><linearGradient id="g"><stop offset="0" stop-color="#ff0000" style="stop-color:#00ff00"/><stop offset="1" stop-color="#ff0000" style="stop-color:#00ff00"/></linearGradient>
<filter id="f" x="0" y="0" width="1" height="1"><feComponentTransfer style="color-interpolation-filters:sRGB"><feFuncR type="linear" slope="0.5"/><feFuncG type="linear" slope="0.5"/><feFuncB type="linear" slope="0.5"/></feComponentTransfer></filter></defs>
<rect x="0" y="0" width="20" height="20" fill="url(#g)"/>
<rect x="30" y="0" width="20" height="20" fill="#ff0000" style="fill:#0000ff"/>
<rect x="60" y="0" width="20" height="20" fill="#ffffff" filter="url(#f)"/>
<svg x="90" y="0" width="10" height="10" style="overflow:visible"><rect width="20" height="20" fill="#000000"/></svg>
</svg>'''

# A text document inside a page: the browser's own markup takes its style under the policy, and so does a script's change there.
FRAMED_TEXT = '''<iframe id=t src=/txt></iframe><script>onload=function(){var d=document.getElementById('t').contentDocument,p=d.querySelector('pre');
console.log('OUT text pre: declared='+(p.style.length>0)+' ws='+d.defaultView.getComputedStyle(p).whiteSpace);p.setAttribute('style','color:red');console.log('OUT script on text pre: '+p.style.cssText)}</script>'''

# A refused attribute whose own text the CSSOM then writes: the declarations change though the text does not.
SAME = '''<body><div id=w></div><script>
var w=document.getElementById('w');function mk(){var e=document.createElement('p');e.textContent='x';w.appendChild(e);return e}
function C(e){return getComputedStyle(e).color}function H(e){return e.offsetHeight>0}
var a=mk();a.setAttribute('style','color: red;');var s=C(a);a.style.color='red';console.log('OUT color again '+s+' -> '+C(a));
var b=mk();b.setAttribute('style','display: none;');s=H(b);b.style.display='none';console.log('OUT display again '+s+' -> '+H(b));
w.insertAdjacentHTML('beforeend','<p id=p style="display: none;">y</p>');var p=document.getElementById('p');s=H(p);p.style.display='none';console.log('OUT parsed display again '+s+' -> '+H(p));
var c=mk();c.setAttribute('style','color: red;');s=C(c);c.style.cssText='color: red;';console.log('OUT cssText again '+s+' -> '+C(c));
var d=mk();d.style.color='red';d.setAttribute('style','');s=C(d);d.style.color='';console.log('OUT emptied again '+s+' -> '+C(d));
</script>'''

# The same for a picture an SVG draws: a refused fill whose text the CSSOM writes after a frame drew it.
SVG_SAME = '''<!DOCTYPE html><body><svg width="100" height="100"><rect id=r width="100" height="100" style="fill: red;"/></svg>
<script>var r=document.getElementById('r');requestAnimationFrame(function(){setTimeout(function(){r.style.fill='red'},200)})</script>'''

# Styles inside template contents and shadow trees of a parsed document, however deep.
TEMPLATES = '''<body><script>
var d=new DOMParser().parseFromString('<template><p style="color:rgb(1, 1, 1)">t</p><template><p style="color:rgb(1, 1, 2)">u</p></template></template>','text/html');
var t=d.querySelector('template').content,p=t.firstElementChild,q=t.lastElementChild.content.firstElementChild;
document.body.appendChild(p);console.log('OUT template '+getComputedStyle(p).color+' len='+p.style.length);console.log('OUT nested template len='+q.style.length);
var s='';for(var i=0;i<600;i++)s+='<div><template shadowrootmode=open>';s+='<p style="color:rgb(1, 1, 3)">v</p>';
var e=Document.parseHTMLUnsafe(s).body.firstElementChild,n=0;while(e&&e.shadowRoot){e=e.shadowRoot.firstElementChild;n++}
console.log('OUT deep shadow levels='+n+' len='+(e?e.style.length:-1))</script>'''

# A picture inside a frame: the browser's own markup keeps its style, and a script's later styles are refused.
FRAMED_PNG = '''<iframe id=t src=/png></iframe><script>onload=function(){var d=document.getElementById('t').contentDocument,w=d.defaultView,b=d.body,m=d.images[0];
console.log('OUT picture body: declared='+(b.style.length>0)+' margin='+w.getComputedStyle(b).marginTop+' img='+m.offsetWidth);
var kept=b.style.cssText;b.setAttribute('style','margin:9px');var n=d.createElement('p');n.setAttribute('style','color:red');b.appendChild(n);b.insertAdjacentHTML('beforeend','<i style="color:red">i</i>');
console.log('OUT script on picture: body kept='+(b.style.cssText===kept)+' new='+n.style.length+' inserted='+b.lastElementChild.style.length)}</script>'''

PNG = base64.b64decode('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==')
DOCUMENT_SVG = '<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" style="fill:rgb(0, 255, 0)"/></svg>'

NONE = "style-src 'report-sample'"
INLINE = "style-src 'unsafe-inline' 'report-sample'"


def paths_page():
    """The page of every way a style attribute comes to be."""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'paths.html')) as source:
        text = source.read()
    return text.replace('@META@', '').replace('@EXTRA@', EXTRA)


def page(path):
    """The content type, body, policy and report-only flag of a path, or None."""
    html = 'text/html; charset=utf-8'
    xml = 'application/xhtml+xml'
    if path == '/none':
        return html, paths_page(), NONE, False
    if path == '/ro':
        return html, paths_page(), NONE, True
    if path == '/inline':
        return html, paths_page(), INLINE, False
    if path == '/open.html':
        return html, '<p id=o1 style="color:rgb(81, 0, 1)">o</p>', None, False
    name = path[1:]
    if name in POLICIES:
        return html, WAYS.replace('@POLICY@', POLICIES[name]).replace('@RED@', RED), None, False
    if path == '/late':
        return html, LATE, None, False
    if path == '/hash':
        return html, HASHED, "style-src 'unsafe-hashes' 'sha256-8f935d27GvUutRyY9yWScUMiFUk4WTdZURISiYfPOeQ=' 'report-sample'", False
    if path == '/xhtml':
        return xml, XHTML, NONE, False
    if path == '/xmlmeta':
        return xml, XMLMETA, None, False
    if path == '/xmlplain-none':
        return xml, XMLPLAIN, NONE, False
    if path == '/xmlplain-inline':
        return xml, XMLPLAIN, INLINE, False
    if path == '/svg-none':
        return html, SVG, NONE, False
    if path == '/svg-inline':
        return html, SVG, INLINE, False
    if path == '/framed-text':
        return html, FRAMED_TEXT, None, False
    if path == '/framed-png':
        return html, FRAMED_PNG, None, False
    if path == '/same':
        return html, SAME, NONE, False
    if path == '/svg-same':
        return html, SVG_SAME, NONE, False
    if path == '/templates':
        return html, TEMPLATES, NONE, False
    if path == '/txt':
        return 'text/plain', 'word ' * 200, "default-src 'none'", False
    if path == '/png':
        return 'image/png', PNG, "default-src 'none'", False
    if path == '/img':
        return 'image/svg+xml', DOCUMENT_SVG, "default-src 'none'", False
    return None


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *arguments):
        pass

    def do_GET(self):
        found = page(self.path.split('?')[0])
        if found is None:
            self.send_response(404)
            self.end_headers()
            return
        content_type, body, policy, report_only = found
        if isinstance(body, str):
            body = body.encode('utf-8')
        self.send_response(200)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(body)))
        if policy is not None:
            header = 'Content-Security-Policy-Report-Only' if report_only else 'Content-Security-Policy'
            self.send_header(header, policy)
        self.end_headers()
        self.wfile.write(body)


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
with open(sys.argv[1], 'w') as port_file:
    port_file.write(str(server.server_address[1]))
server.serve_forever()
