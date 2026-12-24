#!/bin/sh
# Checks, on the Linux host, the computed values of the layers of a CSS mask:
# the images of the layers and each layer's mask-origin, mask-clip,
# mask-composite and mask-mode, written by the shorthand, by the longhands and
# by their -webkit- forms.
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

timeout 60 "$browser" --run "$work/computed.html" > "$work/computed.log" 2> "$work/computed.err"
if [ $? -ne 0 ]; then
	echo "FAIL computed (run)"; status=1
else
	if diff "$work/expected" "$work/computed.log"; then echo "PASS computed"; else echo "FAIL computed"; status=1; fi
fi

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
