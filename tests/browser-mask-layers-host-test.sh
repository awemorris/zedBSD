#!/bin/sh
# Checks, on the Linux host, the computed values of the layers of a CSS mask:
# the images of the layers and each layer's mask-origin, mask-clip,
# mask-composite and mask-mode, written by the shorthand, by the longhands and
# by their -webkit- forms; and the declarations a script reads and writes, where
# the -webkit- longhands with words of their own are kept under the standard
# names and words.
# Last line: browser-mask-layers-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-mask-layers-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-mask-layers}
name=browser-mask-layers-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/computed.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
#a{mask:linear-gradient(#000,#000) content-box exclude,linear-gradient(#000,#000)}
#b{mask:linear-gradient(#000,#000) padding-box content-box subtract,url(a.png) no-clip luminance intersect,none alpha}
#c{mask-image:url(a.png),url(b.png),url(c.png);mask-composite:intersect,subtract;mask-mode:alpha;mask-clip:padding-box,no-clip,content-box,border-box;mask-origin:fill-box,stroke-box}
#d{-webkit-mask-image:url(a.png),url(b.png),url(c.png),url(d.png);-webkit-mask-composite:source-over,source-in,source-out,xor;-webkit-mask-clip:border,padding,content,no-clip;-webkit-mask-origin:padding-box}
#e{mask-composite:subtract;mask-composite:xor;mask-clip:padding-box;mask-clip:border;mask-mode:alpha;mask-mode:alpha luminance}
#f{mask:url(a.png);mask:url(b.png) content-box padding-box border-box}
#g{mask-image:url(a.png),url(b.png);mask-composite:exclude,subtract}
#gs{mask-image:url(c.png),url(d.png);mask-composite:inherit}
#i{mask-clip:content-box}
#i.x{mask-clip:unset}
</style>
<div id=a></div><div id=b></div><div id=c></div><div id=d></div><div id=e></div><div id=f></div><div id=g><span id=gs></span></div><div id=h></div><div id=i></div><div id=j></div>
<script>
function value(id, property) {
  var text = getComputedStyle(document.getElementById(id)).getPropertyValue(property);
  return text.replace(/url\("[^"]*\//g, 'url("');
}
function show(id, properties) {
  properties.forEach(function (property) {
    console.log(id + " " + property + ": " + value(id, property));
  });
}
var all = ["mask-image", "mask-origin", "mask-clip", "mask-composite", "mask-mode"];
show("a", all);
show("b", all);
show("c", all);
show("d", ["mask-origin", "mask-clip", "mask-composite", "-webkit-mask-composite"]);
show("e", ["mask-composite", "mask-clip", "mask-mode"]);
show("f", ["mask-image", "mask-clip"]);
show("gs", ["mask-composite"]);
show("h", all);
show("i", ["mask-clip"]);
document.getElementById("i").className = "x";
show("i", ["mask-clip"]);
var j = document.getElementById("j");
j.style.maskImage = "url(a.png), url(b.png)";
j.style.webkitMaskComposite = "xor";
show("j", ["mask-composite"]);
j.style.webkitMaskComposite = "exclude";
show("j", ["mask-composite"]);
j.style.maskComposite = "subtract, add";
show("j", ["mask-composite"]);
console.log("supports " + [CSS.supports("mask-composite", "exclude"),
  CSS.supports("mask-composite", "xor"),
  CSS.supports("-webkit-mask-composite", "xor"),
  CSS.supports("mask-clip", "no-clip"),
  CSS.supports("mask-origin", "no-clip")].join(" "));
</script>
HTML

cat > "$work/expected" <<'TEXT'
a mask-image: linear-gradient(rgb(0, 0, 0), rgb(0, 0, 0)), linear-gradient(rgb(0, 0, 0), rgb(0, 0, 0))
a mask-origin: content-box, border-box
a mask-clip: content-box, border-box
a mask-composite: exclude, add
a mask-mode: match-source, match-source
b mask-image: linear-gradient(rgb(0, 0, 0), rgb(0, 0, 0)), url("a.png"), none
b mask-origin: padding-box, border-box, border-box
b mask-clip: content-box, no-clip, border-box
b mask-composite: subtract, intersect, add
b mask-mode: match-source, luminance, alpha
c mask-image: url("a.png"), url("b.png"), url("c.png")
c mask-origin: content-box, border-box, content-box
c mask-clip: padding-box, no-clip, content-box
c mask-composite: intersect, subtract, intersect
c mask-mode: alpha, alpha, alpha
d mask-origin: padding-box, padding-box, padding-box, padding-box
d mask-clip: border-box, padding-box, content-box, no-clip
d mask-composite: add, intersect, subtract, exclude
d -webkit-mask-composite: add, intersect, subtract, exclude
e mask-composite: subtract
e mask-clip: padding-box
e mask-mode: alpha
f mask-image: url("a.png")
f mask-clip: border-box
gs mask-composite: exclude, subtract
h mask-image: none
h mask-origin: border-box
h mask-clip: border-box
h mask-composite: add
h mask-mode: match-source
i mask-clip: content-box
i mask-clip: border-box
j mask-composite: exclude, exclude
j mask-composite: exclude, exclude
j mask-composite: subtract, add
supports true false true true false
TEXT

cat > "$work/declarations.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style id=st></style><div id=x></div>
<script>
var x = document.getElementById("x"), st = document.getElementById("st"), s = x.style;
function clean(text) {
  return String(text).replace(/url\("[^"]*\//g, 'url("');
}
function computed(name) {
  return clean(getComputedStyle(x).getPropertyValue(name));
}
function list() {
  var names = [];
  for (var i = 0; i < s.length; i++) names.push(s[i]);
  return s.length + " " + names.join(",") + " [" + clean(s.cssText) + "]";
}
// A shorthand or a longhand set after a -webkit- word takes its place.
s.cssText = "mask:url(a),url(b)"; s.webkitMaskComposite = "xor"; s.mask = "url(c)";
console.log("shorthand " + computed("mask-composite"));
s.cssText = "mask:url(a),url(b)"; s.webkitMaskComposite = "xor"; s.mask = "";
console.log("removed " + computed("mask-composite") + " [" + s.cssText + "]");
s.cssText = ""; s.webkitMaskComposite = "xor"; s.maskComposite = "";
console.log("emptied " + computed("mask-composite"));
s.cssText = "mask-composite:subtract"; s.webkitMaskComposite = "xor"; s.maskComposite = "exclude";
console.log("order " + computed("mask-composite"));
s.maskComposite = "intersect";
console.log("order " + computed("mask-composite"));
s.cssText = ""; s.webkitMaskClip = "content"; s.mask = "none";
console.log("clip " + computed("mask-clip") + " [" + s.cssText + "]");
s.cssText = ""; st.textContent = "#x{mask:none;-webkit-mask-composite:xor}";
st.sheet.cssRules[0].style.mask = "none";
console.log("rule " + computed("mask-composite"));
st.textContent = "";
// The attribute written with the -webkit- names, read and written by the declarations.
x.setAttribute("style", "-webkit-mask-composite:xor, source-in;-webkit-mask-clip:content;-webkit-mask-origin:padding");
console.log("attribute " + computed("mask-composite") + " " + computed("mask-clip") + " " + computed("mask-origin"));
console.log("list " + list());
console.log("get " + [s.getPropertyValue("-webkit-mask-composite"), s.getPropertyValue("-webkit-mask-clip"),
  s.webkitMaskOrigin, s.maskComposite].join(" | "));
console.log("remove [" + s.removeProperty("-webkit-mask-composite") + "] " + list());
s.setProperty("-webkit-mask-composite", "source-out", "important");
console.log("priority " + s.getPropertyPriority("-webkit-mask-composite") + " " + list());
s.setProperty("-webkit-mask-composite", "add");
console.log("standard word " + s.getPropertyValue("-webkit-mask-composite"));
s.cssText = "-webkit-mask-composite:var(--v);--v:xor";
console.log("var " + list() + " " + computed("mask-composite"));
s.cssText = "";
st.textContent = "#x{-webkit-mask-composite:xor;-webkit-mask-clip:content;-webkit-mask-origin:border}";
console.log("sheet " + st.sheet.cssRules[0].cssText);
console.log("computed " + computed("-webkit-mask-composite") + " " + computed("-webkit-mask-clip") + " " +
  computed("-webkit-mask-origin"));
st.textContent = "";
console.log("supports " + [["-webkit-mask-composite", "xor"], ["-webkit-mask-composite", "add"],
  ["-webkit-mask-origin", "content"], ["mask-origin", "content"], ["-webkit-mask-clip", "padding"],
  ["mask", "url(a) margin-box"]].map(function (p) { return CSS.supports(p[0], p[1]); }).join(" "));
// A later layer's image function that is not read here is no image; a wrong gradient is no value.
console.log("image " + ["url(a), -webkit-image-set(url(b) 1x)", "url(a), image-set(linear-gradient(red,blue) 1x)",
  "url(a), -webkit-cross-fade(url(b), url(c), 50%)", "url(a), linear-gradient(bad)", "url(a), -webkit-image-set(bad)",
  "url(a), element(#x)"].map(function (v) { return CSS.supports("mask-image", v) + "/" + CSS.supports("mask", v); }).join(" "));
s.cssText = "mask-image:url(a), -webkit-image-set(url(b) 1x)";
console.log("unread " + computed("mask-image"));
s.cssText = "mask:url(a), paint(foo) exclude";
console.log("unread " + computed("mask-image") + " " + computed("mask-composite"));
</script>
HTML

cat > "$work/declarations.expected" <<'TEXT'
shorthand add
removed add []
emptied add
order exclude
order intersect
clip border-box [mask: none;]
rule add
attribute exclude content-box padding-box
list 3 mask-composite,mask-clip,mask-origin [mask-composite: exclude, intersect; mask-clip: content-box; mask-origin: padding-box;]
get exclude, intersect | content-box | padding-box | exclude, intersect
remove [exclude, intersect] 2 mask-clip,mask-origin [mask-clip: content-box; mask-origin: padding-box;]
priority important 3 mask-clip,mask-origin,mask-composite [mask-clip: content-box; mask-origin: padding-box; mask-composite: subtract !important;]
standard word subtract
var 2 mask-composite,--v [mask-composite: var(--v); --v: xor;] add
sheet #x { mask-composite: exclude; mask-clip: content-box; mask-origin: border-box; }
computed exclude content-box border-box
supports true false true false true false
image true/true true/true true/true false/false false/false false/false
unread url("a"), none
unread url("a"), none add, exclude
TEXT

for page in computed declarations; do
	expected=$work/expected
	[ "$page" = declarations ] && expected=$work/declarations.expected
	timeout 60 "$browser" --run "$work/$page.html" > "$work/$page.log" 2> "$work/$page.err"
	if [ $? -ne 0 ]; then
		echo "FAIL $page (run)"; status=1
	else
		if diff "$expected" "$work/$page.log"; then echo "PASS $page"; else echo "FAIL $page"; status=1; fi
	fi
done

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
