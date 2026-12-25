#!/bin/sh
# Checks, on the Linux host, how the page's custom elements keep shadow
# roots (bind/prelude/custom-elements.js): a page that defines no custom
# element makes and drops 2000 and 8000 hosts with a shadow root, and the
# script's live bytes must not grow with their number (the bytes are those
# after the last collection, so both pages must be large enough that the
# collector runs); and a shadow root
# attached before the first definition, wherever it was then, has its custom
# elements upgraded, connected and disconnected as the standard says.
# Last line: browser-shadow-root-release-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-shadow-root-release-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-shadow-root-release}
[ -x "$browser" ] || { echo "browser-shadow-root-release-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# Prints the script's live bytes after a page made and dropped $1 hosts, each with a shadow root of 20 paragraphs.
live() {
	cat > "$work/drop-$1.html" <<PAGE
<!DOCTYPE html><meta charset="utf-8"><title>drop</title><div id="host"></div>
<script>
var made = 0;
function one() {
	var d = document.createElement('main'), s = d.attachShadow({ mode: 'open' }), i, p;
	for (i = 0; i < 20; i++) {
		p = document.createElement('p');
		p.textContent = made + '-' + i;
		s.appendChild(p);
	}
	host.appendChild(d);
	d.remove();
	made++;
}
function batch() {
	for (var i = 0; i < 100; i++) one();
	if (made < $1) setTimeout(batch, 0);
	else console.log('made ' + made);
}
batch();
</script>
PAGE
	timeout 100 "$browser" --run --stats "$work/drop-$1.html" > "$work/drop-$1.out" 2> "$work/drop-$1.err"
	grep -q "^made $1\$" "$work/drop-$1.out" || return 1
	tr ' ' '\n' < "$work/drop-$1.err" | sed -n 's/^js\.live\.bytes=//p' | tail -1
}

few=$(live 2000) || few=
many=$(live 8000) || many=
echo "live bytes: 2000 hosts ${few:-none}, 8000 hosts ${many:-none}"
if [ -z "$few" ] || [ -z "$many" ]; then
	echo "FAIL: a page did not finish, or the collector did not run in it"
	failed=1
elif [ "$many" -gt $((few + few / 2 + 4194304)) ]; then
	echo "FAIL: the live bytes grow with the shadow roots dropped"
	failed=1
fi

# The callbacks of the elements in roots attached before the definition: in the document, nested, outside it, in another document.
cat > "$work/early.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>early</title><body><div id="place"></div>
<script>
var L = [];
function told(name) { console.log(name + ':' + L.map(function (s) { return ' ' + s; }).join('')); L = []; }
function make(mode, html) {
	var d = document.createElement('main'), s = d.attachShadow({ mode: mode });
	s.innerHTML = html;
	d.inside = s;
	return d;
}
var out = make('open', '<x-a id=a1></x-a>'), shut = make('closed', '<x-a id=b1></x-a>'), asked = make('open', '<x-a id=e1></x-a>');
var outer = make('open', '<section></section>'), inner = outer.inside.firstChild.attachShadow({ mode: 'closed' });
inner.innerHTML = '<x-a id=n1></x-a>';
place.appendChild(shut);
place.appendChild(outer);
var other = document.implementation.createHTMLDocument('other');
var first = other.createElement('main'), firstRoot = first.attachShadow({ mode: 'open' });
var second = other.createElement('main'), secondRoot = second.attachShadow({ mode: 'open' });
other.body.appendChild(first);
firstRoot.appendChild(second);
customElements.define('x-a', class extends HTMLElement {
	constructor() { super(); L.push('new'); }
	connectedCallback() { L.push('connected ' + this.id); }
	disconnectedCallback() { L.push('disconnected ' + this.id); }
	adoptedCallback() { L.push('adopted ' + this.id); }
});
told('define');
document.body.appendChild(out);
told('host in');
out.inside.firstChild.remove();
told('element out');
out.remove();
customElements.upgrade(asked);
told('upgrade');
var y = document.createElement('x-a');
y.id = 'y';
document.body.appendChild(y);
told('made');
firstRoot.appendChild(y);
told('other document');
y.remove();
told('out of its root');
secondRoot.appendChild(y);
told('into its nested root');
second.remove();
told('nested host out');
console.log('end');
</script>
PAGE
cat > "$work/early.expected" <<'LINES'
define: new connected b1 new connected n1
host in: new connected a1
element out: disconnected a1
upgrade: new
made: new connected y
other document: disconnected y adopted y connected y
out of its root: disconnected y
into its nested root: connected y
nested host out: disconnected y
end
LINES
timeout 100 "$browser" --run "$work/early.html" > "$work/early.out" 2> "$work/early.err"
diff "$work/early.expected" "$work/early.out" || { echo "FAIL: the callbacks differ"; failed=1; }

if [ "$failed" -ne 0 ]; then
	echo "browser-shadow-root-release-host-test: FAIL"
	exit 1
fi
echo "browser-shadow-root-release-host-test: PASS"
