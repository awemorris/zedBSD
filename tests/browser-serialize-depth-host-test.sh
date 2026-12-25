#!/bin/sh
# Checks on the Linux host that innerHTML, outerHTML and XMLSerializer write a
# tree nested far deeper than a script thread's stack could hold one call per
# level of, whole and in order, and that a shallow tree of every kind of node
# is written as before.  The deep trees are joined from shallower pieces,
# because an insertion costs a walk to the root.
# Last line: browser-serialize-depth-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-serialize-depth-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-serialize-depth}
[ -x "$browser" ] || { echo "browser-serialize-depth-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The shallow page: each kind of node, and each kind of root a walk may start and must stop at.
cat > "$work/shallow.html" <<'PAGE'
<!doctype html><meta charset=utf-8><title>x</title><body><script>
var D = document, V = 'http://www.w3.org/2000/svg', X = new XMLSerializer();
function T(n, f) { var r; try { r = f(); } catch (e) { r = '!' + e.name; } console.log('@@ ' + n + ' = ' + r); }
function H(t) { var e = D.createElement('div'); e.innerHTML = t; return e; }
function B(n, e) { T(n + ' inner', function () { return e.innerHTML; }); T(n + ' outer', function () { return e.outerHTML; }); T(n + ' xml', function () { return X.serializeToString(e); }); }
var mixed = H('<p a="1&amp;&lt;&quot;">a<b>b<i>c</i></b>d<br>e</p><!--k--><ul><li>1<li>2</ul><script>a<b&&c<\/script>&amp;&lt;');
B('mixed', mixed);
var templates = H('<template><i>t</i><template>u<b>v</b></template>w</template><p>after</p>');
B('templates', templates);
B('template root', templates.firstChild);
T('contents xml', function () { return X.serializeToString(templates.firstChild.content); });
var own = H('<template>in</template>z'); own.firstChild.appendChild(D.createElement('u'));
B('template with a child', own);
var hole = H('<br>q'); hole.firstChild.appendChild(D.createElement('u'));
B('void with a child', hole);
T('void root with a child outer', function () { return hole.firstChild.outerHTML; });
T('void root with a child xml', function () { return X.serializeToString(hole.firstChild); });
var host = H('<em>light</em>'); host.attachShadow({mode: 'open'}).innerHTML = '<s>x</s><template>y</template>';
T('shadow inner', function () { return host.shadowRoot.innerHTML; });
T('shadow xml', function () { return X.serializeToString(host.shadowRoot); });
B('shadow host', host);
var other = D.createElement('div'); other.appendChild(D.createElementNS('u:1', 'p:a')).appendChild(D.createElementNS('u:2', 'p:b')).appendChild(D.createElementNS('u:1', 'p:c')); other.firstChild.appendChild(D.createElementNS('u:3', 'd')); other.appendChild(D.createElementNS(V, 'g')).appendChild(D.createElementNS(V, 'path')); other.appendChild(D.createElementNS('u:1', 'p:a'));
B('namespaces', other);
var sibling = H('<p>first</p><p>second</p>');
B('root with a sibling', sibling.firstChild);
T('empty inner', function () { return '[' + D.createElement('div').innerHTML + ']'; });
T('empty outer', function () { return D.createElement('div').outerHTML; });
T('empty xml', function () { return X.serializeToString(D.createElement('div')); });
T('fragment xml', function () { var f = D.createDocumentFragment(); f.append('a', D.createElement('p'), 'b'); return X.serializeToString(f); });
</script></body>
PAGE

# A deep page: joins trees of 5000 levels until the depth is reached, then compares the whole markup.
deep_page() {
	cat <<PAGE
<!doctype html><body><script>
var depth = 100000, step = 5000, name = '$1', how = '$2', root = null, piece, leaf, i, got, inside, want;
function under(node) { return node.content ? node.content : node; }
for (i = 0; i < depth; i += step) {
	piece = document.createElement('div');
	piece.innerHTML = ('<' + name + '>').repeat(step);
	piece = under(piece).firstChild;
	if (root) { leaf = piece; while (under(leaf).firstChild) leaf = under(leaf).firstChild; under(leaf).appendChild(root); }
	root = piece;
}
want = ('<' + name + '>').repeat(depth) + ('</' + name + '>').repeat(depth);
if (how === 'outer') got = root.outerHTML;
if (how === 'inner') { got = root.innerHTML; want = want.slice(name.length + 2, -(name.length + 3)); }
if (how === 'xml') { got = new XMLSerializer().serializeToString(root); want = '<' + name + ' xmlns="http://www.w3.org/1999/xhtml"' + want.slice(name.length + 1); }
console.log('@@ deep $1 $2 = ' + (got === want));
</script></body>
PAGE
}

# What each page logs.
cat > "$work/expected" <<'EXPECTED'
@@ mixed inner = <p a="1&amp;&lt;&quot;">a<b>b<i>c</i></b>d<br>e</p><!--k--><ul><li>1</li><li>2</li></ul><script>a<b&&c</script>&amp;&lt;
@@ mixed outer = <div><p a="1&amp;&lt;&quot;">a<b>b<i>c</i></b>d<br>e</p><!--k--><ul><li>1</li><li>2</li></ul><script>a<b&&c</script>&amp;&lt;</div>
@@ mixed xml = <div xmlns="http://www.w3.org/1999/xhtml"><p a="1&amp;&lt;&quot;">a<b>b<i>c</i></b>d<br />e</p><!--k--><ul><li>1</li><li>2</li></ul><script>a&lt;b&amp;&amp;c</script>&amp;&lt;</div>
@@ templates inner = <template><i>t</i><template>u<b>v</b></template>w</template><p>after</p>
@@ templates outer = <div><template><i>t</i><template>u<b>v</b></template>w</template><p>after</p></div>
@@ templates xml = <div xmlns="http://www.w3.org/1999/xhtml"><template><i>t</i><template>u<b>v</b></template>w</template><p>after</p></div>
@@ template root inner = <i>t</i><template>u<b>v</b></template>w
@@ template root outer = <template><i>t</i><template>u<b>v</b></template>w</template>
@@ template root xml = <template xmlns="http://www.w3.org/1999/xhtml"><i>t</i><template>u<b>v</b></template>w</template>
@@ contents xml = <i xmlns="http://www.w3.org/1999/xhtml">t</i><template xmlns="http://www.w3.org/1999/xhtml">u<b>v</b></template>w
@@ template with a child inner = <template>in</template>z
@@ template with a child outer = <div><template>in</template>z</div>
@@ template with a child xml = <div xmlns="http://www.w3.org/1999/xhtml"><template>in</template>z</div>
@@ void with a child inner = <br>q
@@ void with a child outer = <div><br>q</div>
@@ void with a child xml = <div xmlns="http://www.w3.org/1999/xhtml"><br><u></u></br>q</div>
@@ void root with a child outer = <br>
@@ void root with a child xml = <br xmlns="http://www.w3.org/1999/xhtml"><u></u></br>
@@ shadow inner = <s>x</s><template>y</template>
@@ shadow xml = <s xmlns="http://www.w3.org/1999/xhtml">x</s><template xmlns="http://www.w3.org/1999/xhtml">y</template>
@@ shadow host inner = <em>light</em>
@@ shadow host outer = <div><em>light</em></div>
@@ shadow host xml = <div xmlns="http://www.w3.org/1999/xhtml"><em>light</em></div>
@@ namespaces inner = <p:a><p:b><p:c></p:c></p:b><d></d></p:a><g><path></path></g><p:a></p:a>
@@ namespaces outer = <div><p:a><p:b><p:c></p:c></p:b><d></d></p:a><g><path></path></g><p:a></p:a></div>
@@ namespaces xml = <div xmlns="http://www.w3.org/1999/xhtml"><p:a xmlns:p="u:1"><p:b xmlns:p="u:2"><p:c xmlns:p="u:1"/></p:b><d xmlns="u:3"/></p:a><g xmlns="http://www.w3.org/2000/svg"><path/></g><p:a xmlns:p="u:1"/></div>
@@ root with a sibling inner = first
@@ root with a sibling outer = <p>first</p>
@@ root with a sibling xml = <p xmlns="http://www.w3.org/1999/xhtml">first</p>
@@ empty inner = []
@@ empty outer = <div></div>
@@ empty xml = <div xmlns="http://www.w3.org/1999/xhtml"></div>
@@ fragment xml = a<p xmlns="http://www.w3.org/1999/xhtml"></p>b
@@ deep div inner = true
@@ deep template inner = true
@@ deep div outer = true
@@ deep template outer = true
@@ deep div xml = true
@@ deep template xml = true
EXPECTED

# Runs one page and keeps the lines it logs; a page that ended by a signal or a limit logs none for its check.
run_page() {
	(ulimit -c 0; ulimit -s 8192; ulimit -v 25165824; TMPDIR=$work timeout 120 "$browser" --run "file://$work/$1.html") > "$work/$1.log" 2>&1
	grep '^@@' "$work/$1.log" >> "$work/out"
}

: > "$work/out"
run_page shallow
for how in inner outer xml; do
	for name in div template; do
		deep_page "$name" "$how" > "$work/deep-$name-$how.html"
		run_page "deep-$name-$how"
	done
done

if diff "$work/expected" "$work/out"; then
	echo "browser-serialize-depth-host-test: PASS"
	exit 0
fi
echo "browser-serialize-depth-host-test: FAIL"
exit 1
