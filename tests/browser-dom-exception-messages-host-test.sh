#!/bin/sh
# Checks DOM exception messages, required-argument throws, attribute name
# validation, and UTF-8-safe bounded message formatting on the Linux host.
# Last line: browser-dom-exception-messages-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-dom-exception-messages.XXXXXX")}
[ -x "$browser" ] || { echo "browser-dom-exception-messages-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=box></div>
<script>
function E(k, f) {
  var v = 'NO';
  try { f(); } catch (e) { v = e.name + ': ' + e.message; }
  console.log('@@ ' + k + ' = ' + JSON.stringify(v));
}

E('createElement', function () { document.createElement('1bad'); });
E('createAttribute', function () { document.createAttribute('1 '); });
E('setAttribute bad', function () { document.body.setAttribute('1 ', ''); });
E('getAttribute 0', function () { document.body.getAttribute(); });
E('hasAttribute 0', function () { document.body.hasAttribute(); });
E('insertBefore 1', function () { document.body.insertBefore(document.createElement('p')); });
E('createComment 0', function () { document.createComment(); });
E('appendChild 0', function () { document.body.appendChild(); });
E('appendChild null', function () { document.body.appendChild(null); });
E('removeChild', function () { document.body.removeChild(document.createElement('p')); });
E('replaceChild', function () { document.body.replaceChild(document.createElement('p'), document.createElement('i')); });
E('insertBefore cycle', function () { document.body.insertBefore(document.documentElement, document.body.firstChild); });
E('ns2', function () { document.createElementNS(null, 'a:b'); });
E('setAttributeNS ns', function () { document.body.setAttributeNS(null, 'a:b', '1'); });
E('createDocument ns', function () { document.implementation.createDocument(null, 'a:b'); });
E('adj', function () { document.body.insertAdjacentHTML('zz', ''); });
E('adjEl', function () { document.body.insertAdjacentElement('zz', document.createElement('p')); });
E('adjTxt', function () { document.body.insertAdjacentText('zz', 'x'); });
E('outer', function () { document.documentElement.outerHTML = ''; });
E('split', function () { document.createTextNode('a').splitText(3); });
E('sub', function () { document.createTextNode('a').substringData(3, 1); });
E('insData', function () { document.createTextNode('a').insertData(3, 'x'); });
E('delData', function () { document.createTextNode('a').deleteData(3, 1); });
E('repData', function () { document.createTextNode('a').replaceData(3, 1, 'x'); });
E('importNode 0', function () { document.importNode(); });
E('importNode', function () { document.importNode(document); });
E('adoptNode 0', function () { document.adoptNode(); });
E('cdata', function () { document.createCDATASection(''); });
E('removeAttributeNode', function () { document.body.removeAttributeNode(document.createAttribute('x')); });
E('range', function () { document.createRange().setStart(document.body, 999); });
E('range text', function () { document.createRange().setStart(document.createTextNode('abc'), 99); });

(function () {
  var longName = '1' + '\u3042'.repeat(80);
  var ok = false;
  try { document.createElement(longName); } catch (e) {
    ok = e.name === 'InvalidCharacterError' && e.message.indexOf('\ufffd') === -1 && e.message.indexOf(longName) !== -1;
  }
  console.log('@@ long utf8 = ' + JSON.stringify(ok));
})();

(function () {
  var b = document.getElementById('box');
  b.setAttribute('data-ok', 'v1');
  console.log('@@ control = ' + JSON.stringify(b.getAttribute('data-ok')));
})();

onload = function () {
  E('post-render setAttribute bad', function () {
    document.getElementById('box').setAttribute('a b', '1');
  });
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ createElement = "InvalidCharacterError: Failed to execute 'createElement' on 'Document': The tag name provided ('1bad') is not a valid name."
@@ createAttribute = "InvalidCharacterError: Failed to execute 'createAttribute' on 'Document': The localName provided ('1 ') contains an invalid character."
@@ setAttribute bad = "InvalidCharacterError: Failed to execute 'setAttribute' on 'Element': '1 ' is not a valid attribute name."
@@ getAttribute 0 = "TypeError: Failed to execute 'getAttribute' on 'Element': 1 argument required, but only 0 present."
@@ hasAttribute 0 = "TypeError: Failed to execute 'hasAttribute' on 'Element': 1 argument required, but only 0 present."
@@ insertBefore 1 = "TypeError: Failed to execute 'insertBefore' on 'Node': 2 arguments required, but only 1 present."
@@ createComment 0 = "TypeError: Failed to execute 'createComment' on 'Document': 1 argument required, but only 0 present."
@@ appendChild 0 = "TypeError: Failed to execute 'appendChild' on 'Node': 1 argument required, but only 0 present."
@@ appendChild null = "TypeError: Failed to execute 'appendChild' on 'Node': parameter 1 is not of type 'Node'."
@@ removeChild = "NotFoundError: Failed to execute 'removeChild' on 'Node': The node to be removed is not a child of this node."
@@ replaceChild = "NotFoundError: Failed to execute 'replaceChild' on 'Node': The node to be replaced is not a child of this node."
@@ insertBefore cycle = "HierarchyRequestError: Failed to execute 'insertBefore' on 'Node': The new child element contains the parent."
@@ ns2 = "NamespaceError: Failed to execute 'createElementNS' on 'Document': The namespace URI provided ('') is not valid for the qualified name provided ('a:b')."
@@ setAttributeNS ns = "NamespaceError: Failed to execute 'setAttributeNS' on 'Element': The namespace URI provided ('') is not valid for the qualified name provided ('a:b')."
@@ createDocument ns = "NamespaceError: Failed to execute 'createDocument' on 'DOMImplementation': The namespace URI provided ('') is not valid for the qualified name provided ('a:b')."
@@ adj = "SyntaxError: Failed to execute 'insertAdjacentHTML' on 'Element': The value provided ('zz') is not one of 'beforeBegin', 'afterBegin', 'beforeEnd', or 'afterEnd'."
@@ adjEl = "SyntaxError: Failed to execute 'insertAdjacentElement' on 'Element': The value provided ('zz') is not one of 'beforeBegin', 'afterBegin', 'beforeEnd', or 'afterEnd'."
@@ adjTxt = "SyntaxError: Failed to execute 'insertAdjacentText' on 'Element': The value provided ('zz') is not one of 'beforeBegin', 'afterBegin', 'beforeEnd', or 'afterEnd'."
@@ outer = "NoModificationAllowedError: Failed to set the 'outerHTML' property on 'Element': This element's parent is a Document, which may not be modified."
@@ split = "IndexSizeError: Failed to execute 'splitText' on 'Text': The offset 3 is larger than the Text node's length."
@@ sub = "IndexSizeError: Failed to execute 'substringData' on 'CharacterData': The offset 3 is greater than the node's length (1)."
@@ insData = "IndexSizeError: Failed to execute 'insertData' on 'CharacterData': The offset 3 is greater than the node's length (1)."
@@ delData = "IndexSizeError: Failed to execute 'deleteData' on 'CharacterData': The offset 3 is greater than the node's length (1)."
@@ repData = "IndexSizeError: Failed to execute 'replaceData' on 'CharacterData': The offset 3 is greater than the node's length (1)."
@@ importNode 0 = "TypeError: Failed to execute 'importNode' on 'Document': 1 argument required, but only 0 present."
@@ importNode = "NotSupportedError: Failed to execute 'importNode' on 'Document': The node provided is a document, which may not be imported."
@@ adoptNode 0 = "TypeError: Failed to execute 'adoptNode' on 'Document': 1 argument required, but only 0 present."
@@ cdata = "NotSupportedError: Failed to execute 'createCDATASection' on 'Document': This operation is not supported for HTML documents."
@@ removeAttributeNode = "NotFoundError: Failed to execute 'removeAttributeNode' on 'Element': The node provided is owned by another element."
@@ range = "IndexSizeError: Failed to execute 'setStart' on 'Range': There is no child at offset 999."
@@ range text = "IndexSizeError: Failed to execute 'setStart' on 'Range': The offset 99 is larger than the node's length (3)."
@@ long utf8 = true
@@ control = "v1"
@@ post-render setAttribute bad = "InvalidCharacterError: Failed to execute 'setAttribute' on 'Element': 'a b' is not a valid attribute name."
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-dom-exception-messages-host-test: PASS"
  exit 0
fi
echo "browser-dom-exception-messages-host-test: FAIL"
exit 1
