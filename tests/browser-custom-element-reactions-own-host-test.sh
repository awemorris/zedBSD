#!/bin/sh
# Checks that custom elements hear of their connection, move, removal, adoption
# and attributes the same when the page has its own getters on Node, Element,
# MutationRecord and NodeList and its own methods on the collections, and that
# none of those is run for it.  The lines are Chromium 156's.
# Last line: browser-custom-element-reactions-own-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-custom-element-reactions-own-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-custom-element-reactions-own-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-custom-element-reactions-own.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><div id=host></div><div id=place></div><script>
var log = [], runs = [], on = false;
function R(n, v) { console.log("RES " + n + "=" + v); }
var root = host.attachShadow({ mode: "open" });
class A extends HTMLElement {
  static get observedAttributes() { return ["a"]; }
  connectedCallback() { log[log.length] = "in" + this.getAttribute("n"); }
  disconnectedCallback() { log[log.length] = "out" + this.getAttribute("n"); }
  adoptedCallback() { log[log.length] = "doc"; }
  attributeChangedCallback(n, o, v) { log[log.length] = n + o + v; }
}
customElements.define("x-a", A);
function getter(P, k) {
  var d = Object.getOwnPropertyDescriptor(P, k), o = d.get;
  d.get = function () { if (on) runs[runs.length] = k; return o.call(this); };
  Object.defineProperty(P, k, d);
}
function method(P, k) {
  var o = P[k];
  P[k] = function () { if (on) runs[runs.length] = k; return o.apply(this, arguments); };
}
["parentNode", "firstChild", "nextSibling", "childNodes", "isConnected", "ownerDocument", "nodeType"].forEach(k => getter(Node.prototype, k));
["localName", "namespaceURI"].forEach(k => getter(Element.prototype, k));
["type", "target", "addedNodes", "removedNodes", "attributeName", "oldValue", "nextSibling", "previousSibling"].forEach(k => getter(MutationRecord.prototype, k));
getter(NodeList.prototype, "length");
["has", "get", "set"].forEach(k => method(WeakMap.prototype, k));
["has", "add", "delete"].forEach(k => method(WeakSet.prototype, k));
method(Array.prototype, "push");
function step(n, f) {
  log = []; runs = []; on = true;
  f();
  on = false;
  R(n, log.join(",") + " |" + runs.join(",") + ".");
}
var made = document.createElement("x-a"), plain = document.createElement("p"), other = document.implementation.createHTMLDocument("");
made.setAttribute("n", "1");
step("parse", () => { root.innerHTML = "<x-a n=2 a=1><b></b></x-a><i></i>"; });
step("append", () => { root.append(made, plain); });
step("attribute", () => { made.setAttribute("a", "5"); });
step("move", () => { root.prepend(made); });
step("into", () => { plain.append(made); });
step("remove", () => { plain.remove(); });
step("adopt", () => { other.body.append(made); });
step("back", () => { root.append(made); });
step("apart", () => { plain.innerHTML = "<x-a n=3></x-a><u></u>"; });
step("attach", () => { var d = document.createElement("div"); d.attachShadow({ mode: "open" }).innerHTML = "<x-a n=4></x-a>"; place.append(d); });
step("clear", () => { place.textContent = ""; });
</script>
HTML

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=300 "file://$work/page.html" 2>&1 | grep -o 'RES .*' > "$work/got"
cat > "$work/want" <<'WANT'
RES parse=anull1,in2 |.
RES append=in1 |.
RES attribute=anull5 |.
RES move=out1,in1 |.
RES into=out1,in1 |.
RES remove=out1 |.
RES adopt=doc,in1 |.
RES back=out1,doc,in1 |.
RES apart= |.
RES attach=in4 |.
RES clear=out4 |.
WANT
diff -u "$work/want" "$work/got" > "$work/diff"
same=$?
sed -n '1,60p' "$work/diff"
if [ "$same" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$same"
