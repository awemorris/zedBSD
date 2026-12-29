#!/bin/sh
# Checks getHTML() of elements and shadow roots: the light children alone by default, serializable shadow roots and the
# shadow roots named written as declarative templates (nested ones too), and that the parser makes them again.
# Last line: browser-get-html-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-get-html-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-get-html-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-get-html.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=sl></div><div id=host></div><br id=v><template id=tp><b>in</b></template>
<script>
function T(k, f) {
  var v;
  try { v = f(); } catch (e) { v = 'THROW ' + e.name; }
  console.log('@ ' + k + ' = ' + v);
}
var sl = document.getElementById('sl'), host = document.getElementById('host');
var sh = sl.attachShadow({ mode: 'open', slotAssignment: 'manual', serializable: true });
sh.innerHTML = '<slot id=s1></slot><slot id=s2></slot><em part="a b">x</em>';
sl.innerHTML = '<u id=u1></u><u id=u2></u>';
var light = '<u id="u1"></u><u id="u2"></u>';
var inner = '<slot id="s1"></slot><slot id="s2"></slot><em part="a b">x</em>';
var written = '<template shadowrootmode="open" shadowrootserializable="" shadowrootslotassignment="manual">' + inner + '</template>' + light;
T('plain', function () { return sl.getHTML() === light; });
T('serializable', function () { return sl.getHTML({ serializableShadowRoots: true }) === written; });
T('named', function () { return sl.getHTML({ shadowRoots: [sh] }) === written; });
T('root', function () { return sh.getHTML() === inner; });
T('innerHTML', function () { return sl.innerHTML === light; });
T('outer', function () { return document.body.getHTML({ serializableShadowRoots: true }).indexOf('<div id="sl">' + written + '</div>') >= 0; });

var shut = host.attachShadow({ mode: 'closed', delegatesFocus: true, clonable: true });
shut.innerHTML = '<span></span>';
var nested = shut.firstChild.attachShadow({ mode: 'open' });
nested.innerHTML = '<i>n</i>';
T('closed hidden', function () { return host.getHTML({ serializableShadowRoots: true }) === ''; });
T('closed named', function () { return host.getHTML({ shadowRoots: new Set([shut]) }); });
T('nested', function () { return host.getHTML({ shadowRoots: [shut, nested] }); });
T('nested only', function () { return host.getHTML({ shadowRoots: [nested] }) + '|'; });
T('root nested', function () { return shut.getHTML({ shadowRoots: [nested] }); });
T('void', function () { return '[' + document.getElementById('v').getHTML() + ']'; });
T('template', function () { return document.getElementById('tp').getHTML(); });
T('empty shadow', function () {
  var d = document.createElement('div');
  d.attachShadow({ mode: 'open', serializable: true });
  d.textContent = 't';
  return d.getHTML({ serializableShadowRoots: true });
});
T('bad root', function () { return sl.getHTML({ shadowRoots: [sl] }); });
T('bad options', function () { return sl.getHTML(1); });
T('round trip', function () {
  var doc = Document.parseHTMLUnsafe('<div id=r>' + sl.getHTML({ serializableShadowRoots: true }) + '</div>');
  var r = doc.getElementById('r').shadowRoot;
  return r.slotAssignment + ' ' + r.serializable + ' ' + (r.getHTML() === inner) + ' ' + (doc.getElementById('r').getHTML() === light);
});
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@ plain = true
@ serializable = true
@ named = true
@ root = true
@ innerHTML = true
@ outer = true
@ closed hidden = true
@ closed named = <template shadowrootmode="closed" shadowrootdelegatesfocus="" shadowrootclonable=""><span></span></template>
@ nested = <template shadowrootmode="closed" shadowrootdelegatesfocus="" shadowrootclonable=""><span><template shadowrootmode="open"><i>n</i></template></span></template>
@ nested only = |
@ root nested = <span><template shadowrootmode="open"><i>n</i></template></span>
@ void = []
@ template = <b>in</b>
@ empty shadow = <template shadowrootmode="open" shadowrootserializable=""></template>t
@ bad root = THROW TypeError
@ bad options = THROW TypeError
@ round trip = manual true true true
EXPECTED

timeout 60 "$browser" --run --settle-ms=300 "$work/page.html" 2>&1 | grep '^@ ' > "$work/out"
if diff "$work/expected" "$work/out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
