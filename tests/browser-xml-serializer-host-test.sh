#!/bin/sh
# Checks XMLSerializer (dom/serialize-xml.c) on the Linux host: pages
# serialize nodes, and read innerHTML and outerHTML in XML documents, and each
# line they log is compared with what Chromium 156 writes for the same page (a
# page of an HTML document is compared with the HTML serialization).  The cases
# where the XML parser itself differs (no XML declaration or DOCTYPE kept,
# another order of namespace declarations) are not here.
# Last line: browser-xml-serializer-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-xml-serializer-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-xml-serializer}
[ -x "$browser" ] || { echo "browser-xml-serializer-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
cat > "$work/page1.html" <<'PAGE'
<!doctype html><meta charset=utf-8><title>x</title><body><div id=d class="a&quot;b&lt;c&gt;&amp;'&#9;&#10;&#160;">t &lt; &gt; &amp; "&#160;<br><img src=x><script>if(a<b&&c){}</script><style>a>b{}</style><p></p><!--c--><template><i>t</i></template><svg viewBox="0 0 1 1" xlink:href="#q"><path/><g></g><foreignObject><b>x</b></foreignObject></svg><math><mi>x</mi></math><input disabled></div>
<script>
function T(n, f) { var r; try { r = f(); } catch (e) { r = '!' + e.name + ': ' + e.message; } console.log('@@ ' + n + ' = ' + (typeof r === 'string' ? JSON.stringify(r).replace(/\u00a0/g, '\\u00a0') : String(r))); }
function boot() {
if (typeof XMLSerializer === 'undefined') { console.log('@@ missing'); return; }
var S = new XMLSerializer(), s = function (n) { return S.serializeToString(n); }, D = document, P = new DOMParser();
var X = function (t) { return s(P.parseFromString(t, 'application/xml')); };
var H = 'http://www.w3.org/1999/xhtml', V = 'http://www.w3.org/2000/svg', XL = 'http://www.w3.org/1999/xlink', NSX = 'http://www.w3.org/2000/xmlns/';
T('div', function () { return s(D.getElementById('d')); });
T('brs', function () { var d = D.createElement('div'); d.innerHTML = '<br><hr><p></p><a></a><textarea></textarea><script><\/script><iframe></iframe>'; return s(d); });
T('br', function () { return s(D.createElement('br')); });
T('custom', function () { return s(D.createElement('x-y')); });
T('text', function () { return s(D.createTextNode('a<b>&"\'\u00a0\r\n')); });
T('comment', function () { return s(D.createComment('a--b<&')); });
T('cdata', function () { return X('<r><![CDATA[a<b&c]]>x</r>'); });
T('pi', function () { return s(D.createProcessingInstruction('t', 'a?b')); });
T('pi empty', function () { return s(D.createProcessingInstruction('t', '')); });
T('doctype', function () { return s(D.doctype); });
T('doctype pub', function () { return s(D.implementation.createDocumentType('html', '-//W', 'http://s"q')); });
T('doctype sys', function () { return s(D.implementation.createDocumentType('html', '', 'about:legacy-compat')); });
T('doctype pubonly', function () { return s(D.implementation.createDocumentType('html', 'p', '')); });
T('fragment', function () { var f = D.createDocumentFragment(); f.append('a&', D.createElement('br'), D.createComment('c'), D.createElement('b')); return s(f); });
T('empty fragment', function () { return s(D.createDocumentFragment()); });
T('shadow', function () { var h = D.createElement('div'); h.attachShadow({ mode: 'open' }).innerHTML = '<b>s</b>'; return s(h) + '|' + s(h.shadowRoot); });
T('html doc', function () { return s(P.parseFromString('<!doctype html><p>a', 'text/html')); });
T('attr', function () { var a = D.createAttribute('q'); a.value = '<&"'; return s(a); });
T('ns nested', function () { return X('<r xmlns="u1"><b xmlns="u2"><c xmlns="u1"/></b></r>'); });
T('ns none in default', function () { var r = D.createElementNS('u1', 'r'); r.appendChild(D.createElementNS(null, 'c')); return s(r); });
T('ns prefix elem', function () { var r = D.createElementNS('u1', 'p:r'); r.appendChild(D.createElementNS('u1', 'p:c')); r.appendChild(D.createElementNS('u1', 'c')); r.appendChild(D.createElementNS('u2', 'p:c')); return s(r); });
T('attr ns noprefix', function () { var r = D.createElementNS('u1', 'r'); r.setAttributeNS('u2', 'x', '1'); r.setAttributeNS('u3', 'y', '2'); r.setAttributeNS('u2', 'z', '3'); return s(r); });
T('attr ns prefix', function () { var r = D.createElementNS('u1', 'r'); r.setAttributeNS('u2', 'p:x', '1'); r.setAttributeNS('u3', 'p:y', '2'); r.setAttributeNS('u1', 'q:z', '3'); return s(r); });
T('attr ns own', function () { var r = D.createElementNS('u1', 'p:r'); r.setAttributeNS('u1', 'q:x', '1'); r.setAttributeNS('u1', 'y', '1'); return s(r); });
T('gen prefix reuse', function () { var r = D.createElementNS('', 'r'), c = D.createElementNS('', 'c'); r.setAttributeNS('u2', 'x', '1'); c.setAttributeNS('u2', 'x', '1'); c.setAttributeNS('u3', 'y', '1'); r.appendChild(c); return s(r); });
T('xmlns conflict', function () { var r = D.createElementNS('u1', 'r'); r.setAttributeNS(NSX, 'xmlns', 'u9'); return s(r); });
T('xmlns none', function () { var r = D.createElementNS(null, 'r'); r.setAttributeNS(NSX, 'xmlns', 'u9'); return s(r); });
T('xmlns prefix conflict', function () { var r = D.createElementNS('u1', 'p:r'); r.setAttributeNS(NSX, 'xmlns:p', 'u9'); return s(r); });
T('xmlns prefix elsewhere', function () { var r = D.createElementNS('u1', 'r'); r.setAttributeNS(NSX, 'xmlns:p', 'u1'); r.appendChild(D.createElementNS('u1', 'q:c')); return s(r); });
T('plain xmlns attr', function () { var r = D.createElement('r'); r.setAttribute('xmlns', 'zz'); r.setAttribute('xmlns:foo', 'zz'); return s(r); });
T('xml:lang', function () { var r = D.createElementNS(V, 'g'); r.setAttributeNS('http://www.w3.org/XML/1998/namespace', 'xml:lang', 'ja'); r.setAttributeNS('http://www.w3.org/XML/1998/namespace', 'space', 'preserve'); return s(r); });
T('xml elem', function () { return s(D.createElementNS('http://www.w3.org/XML/1998/namespace', 'xml:e')); });
T('xlink', function () { var r = D.createElementNS(V, 'use'); r.setAttributeNS(XL, 'xlink:href', '#a'); r.setAttributeNS(XL, 'href', '#a'); return s(r); });
T('svg', function () { return X('<svg xmlns="' + V + '" xmlns:xlink="' + XL + '"><a xlink:href="#"/><foreignObject><p xmlns="' + H + '">x<br/></p></foreignObject></svg>'); });
T('inner svg', function () { return s(D.querySelector('path')); });
T('attr esc', function () { var r = D.createElementNS('', 'r'); r.setAttribute('a', '<>&"\'\t\n\r\u00a0'); r.textContent = '<>&"\'\t\n\r\u00a0]]>'; return s(r); });
T('lone', function () { return s(D.createTextNode('\ud800\u0001')); });
T('bad attr', function () { return s(); });
T('bad null', function () { return s(null); });
T('bad obj', function () { return s({}); });
T('illegal', function () { return XMLSerializer.prototype.serializeToString.call({}, D.createElement('b')); });
T('shape', function () { return String(S) + ' ' + XMLSerializer.length + ' ' + XMLSerializer.prototype.serializeToString.length + ' ' + Object.keys(XMLSerializer.prototype) + ' ' + Object.keys(Object.getOwnPropertyDescriptor(window, 'XMLSerializer')).join() + Object.getOwnPropertyDescriptor(window, 'XMLSerializer').enumerable; });
T('inner xml', function () { var d = P.parseFromString('<r xmlns="u1"><b/><c a="&lt;"><![CDATA[q]]></c></r>', 'application/xml'); return d.documentElement.innerHTML + '|' + d.documentElement.outerHTML; });
T('raw xhtml', function () { return X('<html xmlns="' + H + '"><script>a&lt;b<\/script><p/><br></br></html>'); });
}
onload = boot;
</script>
PAGE
cat > "$work/page2.html" <<'PAGE'
<!doctype html><script>
onload=function(){ if (typeof XMLSerializer === 'undefined') { console.log('@@ missing'); return; }
var S=new XMLSerializer(),s=function(n){return S.serializeToString(n);},D=document,N='http://www.w3.org/2000/xmlns/',E=function(u,q){return D.createElementNS(u,q);};
function T(n,f){var r;try{r=f();}catch(e){r='!'+e;}console.log('@@ '+n+' = '+r);}
T('shadow prefix',function(){var a=E('u1','p:a'),b=E('u2','p:b'),c=E('u1','c'),d=E('u1','p:d');a.append(b);b.append(c,d);return s(a);});
T('shadow prefix attr',function(){var a=E('u1','p:a'),b=E('u2','p:b');a.append(b);b.setAttributeNS('u1','p:x','1');b.setAttributeNS('u1','y','1');return s(a);});
T('two prefixes',function(){var a=E('','a'),b=E('u1','b'),c=E('u1','q:c');a.setAttributeNS(N,'xmlns:q','u1');a.setAttributeNS(N,'xmlns:r','u1');a.append(b,c);return s(a);});
T('default undeclare',function(){var a=E('u1','a'),b=E('','b'),c=E('u1','c');a.append(b);b.append(c);return s(a);});
T('xmlns empty attr',function(){var a=E('u1','a'),b=E('u1','b');b.setAttributeNS(N,'xmlns','');a.append(b);return s(a);});
T('xmlns redundant',function(){var a=E('u1','a'),b=E('u1','b');a.setAttributeNS(N,'xmlns','u1');b.setAttributeNS(N,'xmlns','u1');a.append(b);return s(a);});
T('xmlns redundant prefix',function(){var a=E('','a'),b=E('','b');a.setAttributeNS(N,'xmlns:p','u1');b.setAttributeNS(N,'xmlns:p','u1');a.append(b);return s(a);});
T('xmlns:p empty',function(){var a=E('','a');a.setAttributeNS(N,'xmlns:p','');return s(a);});
T('prefixed html',function(){return s(E('http://www.w3.org/1999/xhtml','h:br'))+s(E('http://www.w3.org/1999/xhtml','h:p'));});
T('prefix ns1 taken',function(){var a=E('','a');a.setAttributeNS(N,'xmlns:ns1','u5');a.setAttributeNS('u1','x','1');return s(a);});
T('parent scope',function(){var a=E('u1','p:a'),b=E('u1','p:b');a.append(b);return s(b);});
T('subtree html child',function(){var d=D.createElement('div');d.innerHTML='<svg><g/></svg>';return s(d.firstChild.firstChild);});
T('keygen etc',function(){var d=D.createElement('div');d.innerHTML='<area><base><embed><link><meta><param><source><track><wbr><col>';d.append(D.createElement('col'),D.createElement('keygen'),D.createElement('frame'),D.createElement('basefont'),D.createElement('bgsound'));return s(d);});
T('br with child',function(){var b=D.createElement('br');b.append('x');return s(b);});
T('template xml',function(){var t=D.createElement('template');t.append('own');t.content.append('c');return s(t);});
T('inner xml doc html',function(){var d=new DOMParser().parseFromString('<p xmlns="http://www.w3.org/1999/xhtml">a<br/>\u00a0</p>','application/xhtml+xml');return d.documentElement.innerHTML+'|'+d.documentElement.outerHTML;});
T('inner bad comment',function(){var d=D.implementation.createDocument('','r');d.documentElement.append(d.createComment('a--b'));return d.documentElement.innerHTML;});
};</script>
PAGE
cat > "$work/page3.html" <<'PAGE'
<!doctype html><script>
onload=function(){ if (typeof XMLSerializer === 'undefined') { console.log('@@ missing'); return; }
var S=new XMLSerializer(),s=function(n){return S.serializeToString(n);},D=document,N='http://www.w3.org/2000/xmlns/',XM='http://www.w3.org/XML/1998/namespace',XL='http://www.w3.org/1999/xlink',E=function(u,q){return D.createElementNS(u,q);};
function T(n,f){var r;try{r=f();}catch(e){r='!'+e;}console.log('@@ '+n+' = '+r);}
T('outer other binding',function(){var a=E('','a'),b=E('','b');a.setAttributeNS(N,'xmlns:p','u9');b.setAttributeNS('u1','p:x','1');a.append(b);return s(a);});
T('outer other binding elem',function(){var a=E('','a'),b=E('u1','p:b');a.setAttributeNS(N,'xmlns:p','u9');a.append(b);return s(a);});
T('later decl',function(){var a=E('','a');a.setAttributeNS('u1','p:x','1');a.setAttributeNS(N,'xmlns:q','u1');return s(a);});
T('later decl same prefix',function(){var a=E('','a');a.setAttributeNS('u1','p:x','1');a.setAttributeNS(N,'xmlns:p','u2');return s(a);});
T('xlink noprefix',function(){var a=E('','a');a.setAttributeNS(XL,'href','1');return s(a);});
T('xml noprefix elem',function(){return s(E(XM,'e'));});
T('xml other prefix',function(){var a=E('','a');a.setAttributeNS(XM,'q:lang','1');return s(a);});
T('xmlns:xml',function(){var a=E('','a');a.setAttributeNS(N,'xmlns:xml',XM);a.setAttributeNS(XM,'xml:lang','j');return s(a);});
T('elem default is attr ns',function(){var a=E('u1','a');a.setAttributeNS('u1','x','1');return s(a);});
T('ns counter',function(){var a=E('','a'),b=E('','b'),c=E('','c');b.setAttributeNS('u1','x','1');c.setAttributeNS('u2','x','1');a.append(b,c);return s(a);});
T('xmlns prefix with default',function(){var a=E('u1','p:a'),b=E('u2','b');a.setAttributeNS(N,'xmlns','u2');a.append(b);return s(a);});
T('xmlns prefix with empty default',function(){var a=E('u1','p:a'),b=E('','b');a.setAttributeNS(N,'xmlns','');a.append(b);return s(a);});
T('default over prefix',function(){var a=E('u1','a'),b=E('u1','p:b');a.append(b);return s(a);});
T('two candidates later',function(){var a=E('','a'),b=E('u1','q:b');a.setAttributeNS(N,'xmlns:p','u1');a.append(b);return s(a);});
T('ns escape',function(){return s(E('u"<&','a'));});
T('doc fragment order',function(){var d=D.implementation.createDocument('u1','r',D.implementation.createDocumentType('r','p','s'));return s(d);});
T('empty doc',function(){return s(D.implementation.createDocument(null,'',null));});
T('html in xml doc',function(){var d=D.implementation.createDocument('http://www.w3.org/1999/xhtml','html');d.documentElement.append(d.createElement('br'));return s(d)+'|'+d.documentElement.innerHTML;});
T('shadow of xml',function(){var h=D.createElement('div');h.attachShadow({mode:'open',serializable:true}).innerHTML='<p>';return s(h);});
};</script>
PAGE
cat > "$work/page4.html" <<'PAGE'
<!doctype html><script>
onload = function () {
var d = document.createElement('div');
d.innerHTML = '<br><p></p><a x="&lt;&nbsp;">&amp;</a>';
console.log('@@ html stays = ' + d.innerHTML + '|' + d.outerHTML);
};
</script>
PAGE
cat > "$work/page5.html" <<'PAGE'
<!doctype html><body>
<script>
onload=function(){
var S=new XMLSerializer(),s=function(n){return S.serializeToString(n);},D=document,P=new DOMParser(),N='http://www.w3.org/2000/xmlns/',H='http://www.w3.org/1999/xhtml',E=function(u,q){return D.createElementNS(u,q);};
function T(n,f){var r;try{r=f();}catch(e){r='!'+e;}console.log('@@ '+n+' = '+JSON.stringify(r));}
function X(n,attrs,child){return function(){var e=E(n[0],n[1]);attrs.forEach(a=>a.length==2?e.setAttribute(a[0],a[1]):e.setAttributeNS(a[0],a[1],a[2]));if(child){var c=E(child[0],child[1]);(child[2]||[]).forEach(a=>a.length==2?c.setAttribute(a[0],a[1]):c.setAttributeNS(a[0],a[1],a[2]));e.append(c);}return s(e);};}
T('same',X(['u1','a'],[['xmlns','u1']]));
T('diff',X(['u1','a'],[['xmlns','u2']]));
T('empty',X(['u1','a'],[['xmlns','']]));
T('none none',X([null,'a'],[['xmlns','']]));
T('none u1',X([null,'a'],[['xmlns','u1']]));
T('child same',X(['u1','a'],[],['u1','b',[['xmlns','u1']]]));
T('child diff',X(['u1','a'],[],['u1','b',[['xmlns','u2']]]));
T('child other',X(['u1','a'],[],['u2','b',[['xmlns','u2']]]));
T('prefixed same',X(['u1','p:a'],[['xmlns','u1']]));
T('prefixed diff',X(['u1','p:a'],[['xmlns','u2']],['u2','b']));
T('prefixed plain xmlns:p',X(['u1','p:a'],[['xmlns:p','u1']]));
T('prefixed plain xmlns:p diff',X(['u1','p:a'],[['xmlns:p','u2']]));
T('plain xmlns:q then attr',X(['u1','a'],[['xmlns:q','u2'],['u2','q:x','1']]));
T('attr then plain',X(['u1','a'],[['u2','q:x','1'],['xmlns:q','u2']]));
T('plain xmlns:q child',X(['u1','a'],[['xmlns:q','u2']],['u2','q:b']));
T('plain and ns',X(['u1','a'],[['xmlns','u1'],[N,'xmlns','u1']]));
T('plain and ns diff',X(['u1','a'],[['xmlns','u1'],[N,'xmlns','u2']]));
T('plain and ns diff2',X(['u1','a'],[['xmlns','u2'],[N,'xmlns','u1']]));
T('svg in html',function(){var d=D.createElement('div');d.innerHTML='<p xmlns="http://www.w3.org/1999/xhtml"><svg><g xmlns="http://www.w3.org/2000/svg"/></svg></p>';return s(d);});
T('svg xlink set',function(){var r=E('http://www.w3.org/2000/svg','svg');r.setAttribute('xmlns:xlink','http://www.w3.org/1999/xlink');var u=E('http://www.w3.org/2000/svg','use');u.setAttributeNS('http://www.w3.org/1999/xlink','xlink:href','#');r.append(u);return s(r);});
T('svg xlink set own',function(){var r=E('http://www.w3.org/2000/svg','svg');r.setAttribute('xmlns:xlink','http://www.w3.org/1999/xlink');r.setAttributeNS('http://www.w3.org/1999/xlink','xlink:href','#');return s(r);});
T('svg href noprefix',function(){var r=E('http://www.w3.org/2000/svg','svg');r.setAttributeNS('http://www.w3.org/1999/xlink','href','#');return s(r);});
};</script>
PAGE
cat > "$work/page6.html" <<'PAGE'
<!doctype html><script>onload=function(){
function T(n,f){var r;try{r=f();}catch(e){r='!'+e;}console.log('@@ '+n+' = '+r);}
var s=n=>new XMLSerializer().serializeToString(n),V='http://www.w3.org/2000/svg';
var P=(t,m)=>new DOMParser().parseFromString(t,m||'image/svg+xml');
T('inkscape',()=>s(P('<svg xmlns="'+V+'" xmlns:svg="'+V+'"><g/></svg>')));
T('inkscape outer',()=>P('<svg xmlns="'+V+'" xmlns:svg="'+V+'"><g/></svg>').documentElement.outerHTML);
T('export idiom',()=>{var e=document.createElementNS(V,'svg');e.setAttribute('xmlns',V);var t=s(e);return t+' reparse root='+P(t).documentElement.localName;});
var D=document,c=(p,y)=>s(D.implementation.createDocumentType('',p,y));
T('doctype noname',()=>s(new DOMParser().parseFromString('<!doctype>','text/html').childNodes[0])+'|'+c('p','s'));
T('html xmlns parsed',()=>s(P('<html xmlns="http://www.w3.org/1999/xhtml"><p>a','text/html')));
T('null ns control',()=>{var d=P('<a xmlns="u"/>','application/xml');d.documentElement.appendChild(d.createElementNS(null,'c'));return s(d);});
T('adj no crash',()=>{var d=P('<a xmlns="u"/>','application/xml');d.documentElement.insertAdjacentHTML('beforeend','<c/>');var out=s(d);return typeof out==='string'&&out.indexOf('<a xmlns="u"><c')===0&&out.slice(-4)==='</a>';});
};</script>
PAGE
cat > "$work/expected" <<'EXPECTED'
@@ div = "<div xmlns=\"http://www.w3.org/1999/xhtml\" id=\"d\" class=\"a&quot;b&lt;c&gt;&amp;'&#9;&#10;\u00a0\">t &lt; &gt; &amp; \"\u00a0<br /><img src=\"x\" /><script>if(a&lt;b&amp;&amp;c){}</script><style>a&gt;b{}</style><p></p><!--c--><template><i>t</i></template><svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 1 1\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" xlink:href=\"#q\"><path/><g/><foreignObject><b xmlns=\"http://www.w3.org/1999/xhtml\">x</b></foreignObject></svg><math xmlns=\"http://www.w3.org/1998/Math/MathML\"><mi>x</mi></math><input disabled=\"\" /></div>"
@@ brs = "<div xmlns=\"http://www.w3.org/1999/xhtml\"><br /><hr /><p></p><a></a><textarea></textarea><script></script><iframe></iframe></div>"
@@ br = "<br xmlns=\"http://www.w3.org/1999/xhtml\" />"
@@ custom = "<x-y xmlns=\"http://www.w3.org/1999/xhtml\"></x-y>"
@@ text = "a&lt;b&gt;&amp;\"'\u00a0\r\n"
@@ comment = "<!--a--b<&-->"
@@ cdata = "<r><![CDATA[a<b&c]]>x</r>"
@@ pi = "<?t a?b?>"
@@ pi empty = "<?t ?>"
@@ doctype = "<!DOCTYPE html>"
@@ doctype pub = "<!DOCTYPE html PUBLIC \"-//W\" \"http://s\"q\">"
@@ doctype sys = "<!DOCTYPE html SYSTEM \"about:legacy-compat\">"
@@ doctype pubonly = "<!DOCTYPE html PUBLIC \"p\">"
@@ fragment = "a&amp;<br xmlns=\"http://www.w3.org/1999/xhtml\" /><!--c--><b xmlns=\"http://www.w3.org/1999/xhtml\"></b>"
@@ empty fragment = ""
@@ shadow = "<div xmlns=\"http://www.w3.org/1999/xhtml\"></div>|<b xmlns=\"http://www.w3.org/1999/xhtml\">s</b>"
@@ html doc = "<!DOCTYPE html><html xmlns=\"http://www.w3.org/1999/xhtml\"><head></head><body><p>a</p></body></html>"
@@ attr = "&lt;&amp;&quot;"
@@ ns nested = "<r xmlns=\"u1\"><b xmlns=\"u2\"><c xmlns=\"u1\"/></b></r>"
@@ ns none in default = "<r xmlns=\"u1\"><c xmlns=\"\"/></r>"
@@ ns prefix elem = "<p:r xmlns:p=\"u1\"><p:c/><p:c/><p:c xmlns:p=\"u2\"/></p:r>"
@@ attr ns noprefix = "<r xmlns=\"u1\" xmlns:ns1=\"u2\" ns1:x=\"1\" xmlns:ns2=\"u3\" ns2:y=\"2\" ns1:z=\"3\"/>"
@@ attr ns prefix = "<r xmlns=\"u1\" xmlns:p=\"u2\" p:x=\"1\" xmlns:ns1=\"u3\" ns1:y=\"2\" xmlns:q=\"u1\" q:z=\"3\"/>"
@@ attr ns own = "<p:r xmlns:p=\"u1\" p:x=\"1\" p:y=\"1\"/>"
@@ gen prefix reuse = "<r xmlns:ns1=\"u2\" ns1:x=\"1\"><c ns1:x=\"1\" xmlns:ns2=\"u3\" ns2:y=\"1\"/></r>"
@@ xmlns conflict = "<r xmlns=\"u1\"/>"
@@ xmlns none = "<r/>"
@@ xmlns prefix conflict = "<ns1:r xmlns:ns1=\"u1\" xmlns:p=\"u9\"/>"
@@ xmlns prefix elsewhere = "<p:r xmlns:p=\"u1\"><p:c/></p:r>"
@@ plain xmlns attr = "<r xmlns=\"http://www.w3.org/1999/xhtml\" xmlns=\"zz\" xmlns:foo=\"zz\"></r>"
@@ xml:lang = "<g xmlns=\"http://www.w3.org/2000/svg\" xml:lang=\"ja\" xml:space=\"preserve\"/>"
@@ xml elem = "<xml:e/>"
@@ xlink = "<use xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" xlink:href=\"#a\"/>"
@@ svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\"><a xlink:href=\"#\"/><foreignObject><p xmlns=\"http://www.w3.org/1999/xhtml\">x<br /></p></foreignObject></svg>"
@@ inner svg = "<path xmlns=\"http://www.w3.org/2000/svg\"/>"
@@ attr esc = "<r a=\"&lt;&gt;&amp;&quot;'&#9;&#10;&#13;\u00a0\">&lt;&gt;&amp;\"'\t\n\r\u00a0]]&gt;</r>"
@@ lone = "\ud800\u0001"
@@ bad attr = "!TypeError: Failed to execute 'serializeToString' on 'XMLSerializer': parameter 1 is not of type 'Node'."
@@ bad null = "!TypeError: Failed to execute 'serializeToString' on 'XMLSerializer': parameter 1 is not of type 'Node'."
@@ bad obj = "!TypeError: Failed to execute 'serializeToString' on 'XMLSerializer': parameter 1 is not of type 'Node'."
@@ illegal = "!TypeError: Illegal invocation"
@@ shape = "[object XMLSerializer] 0 1 serializeToString value,writable,enumerable,configurablefalse"
@@ inner xml = "<b xmlns=\"u1\"/><c xmlns=\"u1\" a=\"&lt;\"><![CDATA[q]]></c>|<r xmlns=\"u1\"><b/><c a=\"&lt;\"><![CDATA[q]]></c></r>"
@@ raw xhtml = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><script>a&lt;b</script><p></p><br /></html>"
@@ shadow prefix = <p:a xmlns:p="u1"><p:b xmlns:p="u2"><c xmlns="u1"/><p:d xmlns:p="u1"/></p:b></p:a>
@@ shadow prefix attr = <p:a xmlns:p="u1"><p:b xmlns:p="u2" xmlns:ns1="u1" ns1:x="1" ns1:y="1"/></p:a>
@@ two prefixes = <a xmlns:q="u1" xmlns:r="u1"><r:b/><q:c/></a>
@@ default undeclare = <a xmlns="u1"><b xmlns=""><c xmlns="u1"/></b></a>
@@ xmlns empty attr = <a xmlns="u1"><b/></a>
@@ xmlns redundant = <a xmlns="u1"><b xmlns="u1"/></a>
@@ xmlns redundant prefix = <a xmlns:p="u1"><b xmlns:p="u1"/></a>
@@ xmlns:p empty = <a xmlns:p=""/>
@@ prefixed html = <h:br xmlns:h="http://www.w3.org/1999/xhtml" /><h:p xmlns:h="http://www.w3.org/1999/xhtml"></h:p>
@@ prefix ns1 taken = <a xmlns:ns1="u5" xmlns:ns2="u1" ns2:x="1"/>
@@ parent scope = <p:b xmlns:p="u1"/>
@@ subtree html child = <g xmlns="http://www.w3.org/2000/svg"/>
@@ keygen etc = <div xmlns="http://www.w3.org/1999/xhtml"><area /><base /><embed /><link /><meta /><param /><source /><track /><wbr /><col /><keygen /><frame /><basefont /><bgsound /></div>
@@ br with child = <br xmlns="http://www.w3.org/1999/xhtml">x</br>
@@ template xml = <template xmlns="http://www.w3.org/1999/xhtml">c</template>
@@ inner xml doc html = a<br xmlns="http://www.w3.org/1999/xhtml" /> |<p xmlns="http://www.w3.org/1999/xhtml">a<br /> </p>
@@ inner bad comment = <!--a--b-->
@@ outer other binding = <a xmlns:p="u9"><b xmlns:ns1="u1" ns1:x="1"/></a>
@@ outer other binding elem = <a xmlns:p="u9"><p:b xmlns:p="u1"/></a>
@@ later decl = <a q:x="1" xmlns:q="u1"/>
@@ later decl same prefix = <a xmlns:ns1="u1" ns1:x="1" xmlns:p="u2"/>
@@ xlink noprefix = <a xmlns:ns1="http://www.w3.org/1999/xlink" ns1:href="1"/>
@@ xml noprefix elem = <xml:e/>
@@ xml other prefix = <a xml:lang="1"/>
@@ xmlns:xml = <a xmlns:xml="http://www.w3.org/XML/1998/namespace" xml:lang="j"/>
@@ elem default is attr ns = <a xmlns="u1" xmlns:ns1="u1" ns1:x="1"/>
@@ ns counter = <a><b xmlns:ns1="u1" ns1:x="1"/><c xmlns:ns2="u2" ns2:x="1"/></a>
@@ xmlns prefix with default = <p:a xmlns:p="u1" xmlns="u2"><b/></p:a>
@@ xmlns prefix with empty default = <p:a xmlns:p="u1" xmlns=""><b/></p:a>
@@ default over prefix = <a xmlns="u1"><b/></a>
@@ two candidates later = <a xmlns:p="u1"><p:b/></a>
@@ ns escape = <a xmlns="u&quot;&lt;&amp;"/>
@@ doc fragment order = <!DOCTYPE r PUBLIC "p" "s"><r xmlns="u1"/>
@@ empty doc = 
@@ html in xml doc = <html xmlns="http://www.w3.org/1999/xhtml"><br /></html>|<br xmlns="http://www.w3.org/1999/xhtml" />
@@ shadow of xml = <div xmlns="http://www.w3.org/1999/xhtml"></div>
@@ html stays = <br><p></p><a x="&lt;&nbsp;">&amp;</a>|<div><br><p></p><a x="&lt;&nbsp;">&amp;</a></div>
@@ same = "<a xmlns=\"u1\"/>"
@@ diff = "<a xmlns=\"u1\" xmlns=\"u2\"/>"
@@ empty = "<a xmlns=\"u1\" xmlns=\"\"/>"
@@ none none = "<a xmlns=\"\"/>"
@@ none u1 = "<a xmlns=\"u1\"/>"
@@ child same = "<a xmlns=\"u1\"><b xmlns=\"u1\"/></a>"
@@ child diff = "<a xmlns=\"u1\"><b xmlns=\"u2\"/></a>"
@@ child other = "<a xmlns=\"u1\"><b xmlns=\"u2\"/></a>"
@@ prefixed same = "<p:a xmlns:p=\"u1\" xmlns=\"u1\"/>"
@@ prefixed diff = "<p:a xmlns:p=\"u1\" xmlns=\"u2\"><b/></p:a>"
@@ prefixed plain xmlns:p = "<ns1:a xmlns:ns1=\"u1\" xmlns:p=\"u1\"/>"
@@ prefixed plain xmlns:p diff = "<ns1:a xmlns:ns1=\"u1\" xmlns:p=\"u2\"/>"
@@ plain xmlns:q then attr = "<a xmlns=\"u1\" xmlns:q=\"u2\" xmlns:q=\"u2\" q:x=\"1\"/>"
@@ attr then plain = "<a xmlns=\"u1\" xmlns:q=\"u2\" q:x=\"1\" xmlns:q=\"u2\"/>"
@@ plain xmlns:q child = "<a xmlns=\"u1\" xmlns:q=\"u2\"><q:b xmlns:q=\"u2\"/></a>"
@@ plain and ns = "<a xmlns=\"u1\" xmlns=\"u1\"/>"
@@ plain and ns diff = "<a xmlns=\"u1\" xmlns=\"u1\"/>"
@@ plain and ns diff2 = "<a xmlns=\"u2\" xmlns=\"u1\"/>"
@@ svg in html = "<div xmlns=\"http://www.w3.org/1999/xhtml\"><p xmlns=\"http://www.w3.org/1999/xhtml\"><svg xmlns=\"http://www.w3.org/2000/svg\"><g xmlns=\"http://www.w3.org/2000/svg\"/></svg></p></div>"
@@ svg xlink set = "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\"><use xmlns:xlink=\"http://www.w3.org/1999/xlink\" xlink:href=\"#\"/></svg>"
@@ svg xlink set own = "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" xlink:href=\"#\"/>"
@@ svg href noprefix = "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:ns1=\"http://www.w3.org/1999/xlink\" ns1:href=\"#\"/>"
@@ inkscape = <svg xmlns="http://www.w3.org/2000/svg" xmlns:svg="http://www.w3.org/2000/svg"><g/></svg>
@@ inkscape outer = <svg xmlns="http://www.w3.org/2000/svg" xmlns:svg="http://www.w3.org/2000/svg"><g/></svg>
@@ export idiom = <svg xmlns="http://www.w3.org/2000/svg"/> reparse root=svg
@@ doctype noname = |
@@ html xmlns parsed = <html xmlns="http://www.w3.org/1999/xhtml"><head></head><body><p>a</p></body></html>
@@ null ns control = <a xmlns="u"><c xmlns=""/></a>
@@ adj no crash = true
EXPECTED

# The lines the pages log.
: > "$work/out"
for page in 1 2 3 4 5 6; do
	timeout 100 "$browser" --run "file://$work/page$page.html" > "$work/page$page.log" 2>&1
	grep '^@@' "$work/page$page.log" >> "$work/out"
done

if diff "$work/expected" "$work/out"; then
	echo "browser-xml-serializer-host-test: PASS"
	exit 0
fi
echo "browser-xml-serializer-host-test: FAIL"
exit 1
