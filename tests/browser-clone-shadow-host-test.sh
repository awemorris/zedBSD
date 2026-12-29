#!/bin/sh
# Checks that cloneNode, importNode and Range copies carry the clonable shadow
# trees of elements (nested ones and those in templates too), and that classList
# and the other DOMTokenList members give the same object each time.
# Last line: browser-clone-shadow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clone-shadow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-clone-shadow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-clone-shadow.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><div id=h class="a b"><i>l</i></div><output id=ou for="a b"></output><a id=an rel="x y"></a><iframe id=if sandbox="a b"></iframe><link id=li rel=stylesheet sizes="1x1"><pre id=o></pre><script>
window.onerror=function(){return true};var L=[];function P(n,v){v=n+' = '+v;L.push(v);console.log(v);o.textContent=L.join('\n')}
function T(n,f){try{P(n,f())}catch(e){P(n,'THROW '+e.name+': '+e.message)}}
var h=document.getElementById('h'),s=h.attachShadow({mode:'open',clonable:true,delegatesFocus:true,serializable:true,slotAssignment:'manual'});s.innerHTML='<b id=q>1</b><p><slot></slot></p>';
T('shallow',function(){var c=h.cloneNode(),r=c.shadowRoot;return [r!==null&&r!==s,r&&r.mode,r&&r.innerHTML,r&&r.delegatesFocus,r&&r.serializable,r&&r.clonable,r&&r.slotAssignment,c.innerHTML]});
T('deep',function(){var c=h.cloneNode(true),r=c.shadowRoot;return [r&&r.innerHTML,c.innerHTML]});
T('nested',function(){var d=document.createElement('div');d.append(h.cloneNode(true));var u=document.createElement('span');u.attachShadow({mode:'closed',clonable:true}).innerHTML='z';d.firstChild.shadowRoot.append(u);var c=d.cloneNode(true),r=c.firstChild.shadowRoot;return [r&&r.innerHTML,r&&r.lastChild.shadowRoot]});
T('nested open',function(){var d=document.createElement('div');d.attachShadow({mode:'open',clonable:true}).innerHTML='<span></span><template>t<em>u</em></template>';d.shadowRoot.firstChild.attachShadow({mode:'open',clonable:true}).innerHTML='z';var c=d.cloneNode(true);return [c.shadowRoot.firstChild.shadowRoot.innerHTML,c.shadowRoot.lastChild.content.childNodes.length]});
T('nested inner',function(){var d=document.createElement('div');d.attachShadow({mode:'open',clonable:true}).innerHTML='<span></span>';d.shadowRoot.firstChild.attachShadow({mode:'open'}).innerHTML='z';return d.cloneNode(true).shadowRoot.firstChild.shadowRoot});
T('template',function(){var t=document.createElement('template');t.setHTMLUnsafe('<p><template shadowrootmode=open shadowrootclonable>k</template></p>');var c=t.cloneNode(true),e=t.cloneNode();return [c.content.firstChild.shadowRoot.innerHTML,c.content.firstChild.shadowRoot.ownerDocument===c.content.ownerDocument,e.content.childNodes.length]});
T('from template',function(){var t=document.createElement('template');t.setHTMLUnsafe('<p><template shadowrootmode=open shadowrootclonable><style>b{color:rgb(1, 2, 3)}</style><b>k</b></template></p>');var c=document.importNode(t.content,true);document.body.append(c);var p=document.body.lastChild,v=getComputedStyle(p.shadowRoot.lastChild).color;p.remove();return v});
T('take again',function(){var d=document.createElement('div');d.setHTMLUnsafe('<p><template shadowrootmode=open shadowrootclonable>k</template></p>');var c=d.firstChild.cloneNode(true),r=c.shadowRoot,x=c.attachShadow({mode:'open'});return [x===r,x.innerHTML]});
T('attach again',function(){h.cloneNode().attachShadow({mode:'open'})});
T('independent',function(){var c=h.cloneNode();c.shadowRoot.firstChild.textContent='2';return [s.firstChild.textContent,c.shadowRoot.host===c]});
T('slots',function(){var d=document.createElement('div');d.innerHTML='<i>l</i>';d.attachShadow({mode:'open',clonable:true}).innerHTML='<slot></slot>';var c=d.cloneNode(true);return c.shadowRoot.firstChild.assignedNodes()[0]===c.firstChild});
T('not clonable',function(){var d=document.createElement('div');d.attachShadow({mode:'open'}).innerHTML='x';return d.cloneNode(true).shadowRoot});
T('import',function(){var c=document.importNode(h,true);return c.shadowRoot&&c.shadowRoot.innerHTML});
T('import other',function(){var x=document.implementation.createHTMLDocument('');var c=x.importNode(h,true);return [c.shadowRoot&&c.shadowRoot.innerHTML,c.shadowRoot&&c.shadowRoot.ownerDocument===x,c.shadowRoot&&c.shadowRoot.firstChild.ownerDocument===x]});
T('range',function(){var r=document.createRange();r.selectNode(h);var c=r.cloneContents().firstChild;return c.shadowRoot&&c.shadowRoot.innerHTML});
T('shadow root',function(){s.cloneNode()});
T('declarative',function(){var d=document.createElement('div');d.setHTMLUnsafe('<p><template shadowrootmode=open shadowrootclonable>k</template></p>');return [d.firstChild.shadowRoot.clonable,d.cloneNode(true).firstChild.shadowRoot&&d.cloneNode(true).firstChild.shadowRoot.innerHTML]});
T('event',function(){var n=0;s.addEventListener('x',function(){n++});var c=h.cloneNode();if(c.shadowRoot)c.shadowRoot.dispatchEvent(new Event('x'));return n});
T('adopted',function(){var x=new CSSStyleSheet();s.adoptedStyleSheets=[x];var r=h.cloneNode().shadowRoot;return r&&r.adoptedStyleSheets.length});
customElements.define('x-c',class extends HTMLElement{constructor(){super();var r=this.attachShadow({mode:'open',clonable:true});r.innerHTML='made'}});
T('custom',function(){var e=document.createElement('x-c');e.shadowRoot.innerHTML='changed';return e.cloneNode(true).shadowRoot.innerHTML});
T('same',function(){return [h.classList===h.classList,h.part===h.part,ou.htmlFor===ou.htmlFor,an.relList===an.relList,document.getElementById('if').sandbox===document.getElementById('if').sandbox,li.sizes===li.sizes,li.relList===li.relList]});
T('custom upgrade',function(){var e=document.createElement('x-c'),c=e.cloneNode(true);document.body.append(c);var v=[c.shadowRoot.innerHTML,c.shadowRoot!==e.shadowRoot];c.remove();return v});
T('same clone',function(){var c=h.cloneNode();return [c.classList!==h.classList,c.classList===c.classList]});
T('same adopt',function(){var l=h.classList,x=document.implementation.createHTMLDocument('');var p=h.parentNode,n=h.nextSibling;x.adoptNode(h);var v=h.classList===l;p.insertBefore(document.adoptNode(h),n);return [v,h.classList===l]});
T('same other',function(){var c=document.createElement('script');return [c.blocking===c.blocking,c.blocking!==c.classList,li.blocking===li.blocking,li.blocking!==li.relList]});
T('put forwards',function(){var l=h.part;h.part='m n';var v=h.classList;h.classList='a b';return [l.length,h.className,v===h.classList]});
T('expando',function(){h.classList.foo=3;return h.classList.foo});
T('live',function(){var c=h.classList;h.className='q r s';return [c.length,c[2],(c.add('t'),h.className)]});
P('DONE',1);
</script>
HTML

cat > "$work/want.txt" <<'WANT'
shallow = true,open,<b id="q">1</b><p><slot></slot></p>,true,true,true,manual,
deep = <b id="q">1</b><p><slot></slot></p>,<i>l</i>
nested = <b id="q">1</b><p><slot></slot></p><span></span>,
nested open = z,2
nested inner = null
template = k,true,0
from template = rgb(1, 2, 3)
take again = true,
attach again = THROW NotSupportedError: Failed to execute 'attachShadow' on 'Element': Shadow root cannot be created on a host which already hosts a shadow tree.
independent = 1,true
slots = true
not clonable = null
import = <b id="q">1</b><p><slot></slot></p>
import other = <b id="q">1</b><p><slot></slot></p>,true,true
range = <b id="q">1</b><p><slot></slot></p>
shadow root = THROW NotSupportedError: Failed to execute 'cloneNode' on 'Node': ShadowRoot nodes are not clonable.
declarative = true,k
event = 0
adopted = 0
custom = changed
same = true,true,true,true,true,true,true
custom upgrade = made,true
same clone = true,true
same adopt = true,true
same other = true,true,true,true
put forwards = 2,a b,true
expando = 3
live = 3,s,q r s t
DONE = 1
WANT

timeout 60 "$browser" --run --settle-ms=1000 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^[a-zD][a-zONE ]* = ' "$work/test.out" > "$work/got.txt"
if diff "$work/want.txt" "$work/got.txt" > "$work/diff.txt"; then
	echo "$name: PASS"
	exit 0
fi
cat "$work/diff.txt"
echo "$name: FAIL"
exit 1
