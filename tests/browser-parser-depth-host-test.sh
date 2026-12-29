#!/bin/sh
# Checks that deeply nested HTML markup caps the DOM tree depth at 512 open
# elements matching Chromium's boundary rules (for elements, comments, void
# elements, text, templates, foreign content, foster parenting, adoption agency,
# detached targets and document-root targets), and that parsing time grows
# linearly rather than quadratically with nesting depth.
# Last line: browser-parser-depth-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-parser-depth}
[ -x "$browser" ] || { echo "browser-parser-depth-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# Boundary cases at 509, 510 and 511 open divs for DOMParser and innerHTML.
cat > "$work/depth.html" <<'PAGE'
<!doctype html><meta charset=utf-8><script>
function ser(root) {
  var o = [], st = [[root, 0]];
  while (st.length) {
    var q = st.pop(), n = q[0], d = q[1];
    if (d >= 511)
      o.push(d + ':' + n.nodeName + (n.id || ''));
    var k = [...n.childNodes];
    if (n.content)
      k = [...n.content.childNodes, ...k];
    for (var i = k.length - 1; i >= 0; i--)
      st.push([k[i], d + 1]);
  }
  return o;
}
var X = {
  c: '<!--c-->',
  span: '<span>',
  br: '<br>',
  ebr: '</br>',
  div: '<div>',
  b: '<b>',
  bc: '<b><!--c-->',
  buttonebr: '<button></br>',
  buttonbr: '<button><br>',
  sc: '<span><!--c--><!--d--><i>',
  cc: '<!--c--><!--d--><!--e-->',
  ss: '<span><i><u>',
  sis: '<span></span><span></span><u>',
  tx: 'x<i>y<u>z',
  tpl: '<template><i><u>',
  svg: '<svg><g><path/><a>',
  ta: '<table><tr><td>a<b>',
  scr: '<script>1<\/script><style>2</style>'
};
for (var k in X) {
  for (var m of [509, 510, 511]) {
    var h = ('<div>'.repeat(m)) + X[k];
    console.log('@@ ' + k + ' ' + m + ' DP ' + ser(new DOMParser().parseFromString(h, 'text/html')).join(' ') + ' ;');
    var e = document.createElement('div');
    e.innerHTML = h;
    console.log('@@ ' + k + ' ' + m + ' IH ' + ser(e).join(' ') + ' ;');
  }
}
</script>
PAGE

# Expected boundary depths from Chromium 156.
cat > "$work/expected-depth" <<'EXPECTED'
@@ c 509 DP 511:DIV 512:#comment ;
@@ c 509 IH  ;
@@ c 510 DP 511:DIV 512:DIV 513:#comment ;
@@ c 510 IH 511:#comment ;
@@ c 511 DP 511:DIV 512:DIV 513:DIV 514:#comment ;
@@ c 511 IH 511:DIV 512:#comment ;
@@ span 509 DP 511:DIV 512:SPAN ;
@@ span 509 IH  ;
@@ span 510 DP 511:DIV 512:DIV 513:SPAN ;
@@ span 510 IH 511:SPAN ;
@@ span 511 DP 511:DIV 512:DIV 513:DIV 513:SPAN ;
@@ span 511 IH 511:DIV 512:SPAN ;
@@ br 509 DP 511:DIV 512:BR ;
@@ br 509 IH  ;
@@ br 510 DP 511:DIV 512:DIV 513:BR ;
@@ br 510 IH 511:BR ;
@@ br 511 DP 511:DIV 512:DIV 513:DIV 514:BR ;
@@ br 511 IH 511:DIV 512:BR ;
@@ ebr 509 DP 511:DIV 512:BR ;
@@ ebr 509 IH  ;
@@ ebr 510 DP 511:DIV 512:DIV 513:BR ;
@@ ebr 510 IH 511:BR ;
@@ ebr 511 DP 511:DIV 512:DIV 513:DIV 514:BR ;
@@ ebr 511 IH 511:DIV 512:BR ;
@@ div 509 DP 511:DIV 512:DIV ;
@@ div 509 IH  ;
@@ div 510 DP 511:DIV 512:DIV 513:DIV ;
@@ div 510 IH 511:DIV ;
@@ div 511 DP 511:DIV 512:DIV 513:DIV 513:DIV ;
@@ div 511 IH 511:DIV 512:DIV ;
@@ b 509 DP 511:DIV 512:B ;
@@ b 509 IH  ;
@@ b 510 DP 511:DIV 512:DIV 513:B ;
@@ b 510 IH 511:B ;
@@ b 511 DP 511:DIV 512:DIV 513:DIV 513:B ;
@@ b 511 IH 511:DIV 512:B ;
@@ bc 509 DP 511:DIV 512:B 513:#comment ;
@@ bc 509 IH 511:#comment ;
@@ bc 510 DP 511:DIV 512:DIV 513:B 514:#comment ;
@@ bc 510 IH 511:B 512:#comment ;
@@ bc 511 DP 511:DIV 512:DIV 513:DIV 513:B 513:#comment ;
@@ bc 511 IH 511:DIV 512:B 513:#comment ;
@@ buttonebr 509 DP 511:DIV 512:BUTTON 513:BR ;
@@ buttonebr 509 IH 511:BR ;
@@ buttonebr 510 DP 511:DIV 512:DIV 513:BUTTON 514:BR ;
@@ buttonebr 510 IH 511:BUTTON 512:BR ;
@@ buttonebr 511 DP 511:DIV 512:DIV 513:DIV 513:BUTTON 513:BR ;
@@ buttonebr 511 IH 511:DIV 512:BUTTON 513:BR ;
@@ buttonbr 509 DP 511:DIV 512:BUTTON 513:BR ;
@@ buttonbr 509 IH 511:BR ;
@@ buttonbr 510 DP 511:DIV 512:DIV 513:BUTTON 514:BR ;
@@ buttonbr 510 IH 511:BUTTON 512:BR ;
@@ buttonbr 511 DP 511:DIV 512:DIV 513:DIV 513:BUTTON 513:BR ;
@@ buttonbr 511 IH 511:DIV 512:BUTTON 513:BR ;
@@ sc 509 DP 511:DIV 512:SPAN 513:#comment 513:#comment 513:I ;
@@ sc 509 IH 511:#comment 511:#comment 511:I ;
@@ sc 510 DP 511:DIV 512:DIV 513:SPAN 514:#comment 514:#comment 513:I ;
@@ sc 510 IH 511:SPAN 512:#comment 512:#comment 512:I ;
@@ sc 511 DP 511:DIV 512:DIV 513:DIV 513:SPAN 513:#comment 513:#comment 513:I ;
@@ sc 511 IH 511:DIV 512:SPAN 513:#comment 513:#comment 512:I ;
@@ cc 509 DP 511:DIV 512:#comment 512:#comment 512:#comment ;
@@ cc 509 IH  ;
@@ cc 510 DP 511:DIV 512:DIV 513:#comment 513:#comment 513:#comment ;
@@ cc 510 IH 511:#comment 511:#comment 511:#comment ;
@@ cc 511 DP 511:DIV 512:DIV 513:DIV 514:#comment 514:#comment 514:#comment ;
@@ cc 511 IH 511:DIV 512:#comment 512:#comment 512:#comment ;
@@ ss 509 DP 511:DIV 512:SPAN 513:I 513:U ;
@@ ss 509 IH 511:I 512:U ;
@@ ss 510 DP 511:DIV 512:DIV 513:SPAN 513:I 513:U ;
@@ ss 510 IH 511:SPAN 512:I 512:U ;
@@ ss 511 DP 511:DIV 512:DIV 513:DIV 513:SPAN 513:I 513:U ;
@@ ss 511 IH 511:DIV 512:SPAN 512:I 512:U ;
@@ sis 509 DP 511:DIV 512:SPAN 512:SPAN 512:U ;
@@ sis 509 IH  ;
@@ sis 510 DP 511:DIV 512:DIV 513:SPAN 513:SPAN 513:U ;
@@ sis 510 IH 511:SPAN 511:SPAN 511:U ;
@@ sis 511 DP 511:DIV 512:DIV 513:DIV 513:SPAN 513:SPAN 513:U ;
@@ sis 511 IH 511:DIV 512:SPAN 512:SPAN 512:U ;
@@ tx 509 DP 511:DIV 512:#text 512:I 513:#text 513:U 514:#text ;
@@ tx 509 IH 511:#text 511:U 512:#text ;
@@ tx 510 DP 511:DIV 512:DIV 513:#text 513:I 514:#text 513:U 514:#text ;
@@ tx 510 IH 511:#text 511:I 512:#text 512:U 513:#text ;
@@ tx 511 DP 511:DIV 512:DIV 513:DIV 514:#text 513:I 514:#text 513:U 514:#text ;
@@ tx 511 IH 511:DIV 512:#text 512:I 513:#text 512:U 513:#text ;
@@ tpl 509 DP 511:DIV 512:TEMPLATE 513:I 513:U ;
@@ tpl 509 IH 511:I 512:U ;
@@ tpl 510 DP 511:DIV 512:DIV 513:TEMPLATE 513:I 513:U ;
@@ tpl 510 IH 511:TEMPLATE 512:I 512:U ;
@@ tpl 511 DP 511:DIV 512:DIV 513:DIV 513:TEMPLATE 513:I 513:U ;
@@ tpl 511 IH 511:DIV 512:TEMPLATE 512:I 512:U ;
@@ svg 509 DP 511:DIV 512:svg 513:g 514:path 513:a ;
@@ svg 509 IH 511:g 512:path 512:a ;
@@ svg 510 DP 511:DIV 512:DIV 513:svg 513:g 513:path 513:a ;
@@ svg 510 IH 511:svg 512:g 513:path 512:a ;
@@ svg 511 DP 511:DIV 512:DIV 513:DIV 513:svg 513:g 513:path 513:a ;
@@ svg 511 IH 511:DIV 512:svg 512:g 512:path 512:a ;
@@ ta 509 DP 511:DIV 512:TABLE 513:TBODY 513:TR 513:TD 514:#text 513:B ;
@@ ta 509 IH 511:TBODY 512:TR 512:TD 513:#text 512:B ;
@@ ta 510 DP 511:DIV 512:DIV 513:TABLE 513:TBODY 513:TR 513:TD 514:#text 513:B ;
@@ ta 510 IH 511:TABLE 512:TBODY 512:TR 512:TD 513:#text 512:B ;
@@ ta 511 DP 511:DIV 512:DIV 513:DIV 513:TABLE 513:TBODY 513:TR 513:TD 514:#text 513:B ;
@@ ta 511 IH 511:DIV 512:TABLE 512:TBODY 512:TR 512:TD 513:#text 512:B ;
@@ scr 509 DP 511:DIV 512:SCRIPT 513:#text 512:STYLE 513:#text ;
@@ scr 509 IH 511:#text 511:#text ;
@@ scr 510 DP 511:DIV 512:DIV 513:SCRIPT 514:#text 513:STYLE 514:#text ;
@@ scr 510 IH 511:SCRIPT 512:#text 511:STYLE 512:#text ;
@@ scr 511 DP 511:DIV 512:DIV 513:DIV 513:SCRIPT 514:#text 513:STYLE 514:#text ;
@@ scr 511 IH 511:DIV 512:SCRIPT 513:#text 512:STYLE 513:#text ;
EXPECTED

TMPDIR="$work" timeout 60 "$browser" --run --settle-ms=300 "file://$work/depth.html" > "$work/depth.log" 2>&1
grep '^@@' "$work/depth.log" > "$work/depth.out"
diff "$work/expected-depth" "$work/depth.out" || failed=1

# Edge cases: <image>, foster parenting, adoption agency, detached current node,
# declarative shadow root at the limit, and current node whose parent is Document.
cat > "$work/edge.html" <<'PAGE'
<!doctype html><meta charset=utf-8><body><script>
function T(k, v) { console.log('@@ ' + k + ' = ' + v); }
function depthOf(n) { var d = 0; while (n && n.parentNode) { d++; n = n.parentNode; } return d; }

// <image> maps to void <img>: depth 514 at 511 divs, depth 513 after <b> at 511 divs.
var d1 = new DOMParser().parseFromString('<div>'.repeat(511) + '<image id=i1>', 'text/html');
T('image-511', depthOf(d1.getElementById('i1')));
var d2 = new DOMParser().parseFromString('<div>'.repeat(511) + '<b><image id=i2>', 'text/html');
T('b-image-511', depthOf(d2.getElementById('i2')));

// Foster parenting at depth > 512 inserts before <table> without extra lifting.
var d3 = new DOMParser().parseFromString('<div>'.repeat(511) + '<table id=t><span id=f>x</span><tr><td>y</td></tr></table>', 'text/html');
var f = d3.getElementById('f'), t = d3.getElementById('t');
T('foster', (f.nextSibling === t) + ' ' + depthOf(f) + ' ' + f.textContent);

// Adoption agency at depth > 512 moves the adopted subtree into common_ancestor (override), not its parent.
var d4 = new DOMParser().parseFromString('<div>'.repeat(510) + '<div id=ca><b><i><div id=fb>z</b>', 'text/html');
var ca = d4.getElementById('ca'), fb = d4.getElementById('fb');
T('adoption', (fb.parentNode && fb.parentNode.nodeName === 'I' && fb.parentNode.parentNode === ca) + ' ' + depthOf(ca) + ' ' + depthOf(fb));

// Declarative shadow root template at 510 divs has parent == NULL, so children enter its shadowRoot and stay bounded.
var fdsd = document.createElement('iframe');
document.body.appendChild(fdsd);
fdsd.contentDocument.open();
fdsd.contentDocument.write('<div>'.repeat(509) + '<div id=h><template shadowrootmode=open><i id=a><u id=b></u></i></template></div>');
fdsd.contentDocument.close();
var host = fdsd.contentDocument.getElementById('h');
var sr = host && host.shadowRoot;
var srNames = sr ? Array.from(sr.childNodes).map(function (n) { return n.nodeName; }).join(',') : 'NONE';
T('dsd', srNames);

// Current node detached during parse (parent == NULL): stays in detached node, subsequent siblings lift to it.
var fdet = document.createElement('iframe');
document.body.appendChild(fdet);
fdet.contentDocument.open();
fdet.contentDocument.write('<div>'.repeat(510) + '<div id=last><script>window.kept=document.getElementById("last");window.kept.remove();<\/script><span id=s><i id=i>');
fdet.contentDocument.close();
var kept = fdet.contentWindow.kept;
var keptKids = kept ? Array.from(kept.childNodes).map(function (n) { return n.nodeName; }).join(',') : 'NONE';
T('detached', keptKids);

// Current node moved directly under Document (parent == Document): must not attach a second element to Document.
var fdoc = document.createElement('iframe');
document.body.appendChild(fdoc);
fdoc.contentDocument.open();
fdoc.contentDocument.write('<div>'.repeat(510) + '<div id=last><script>var el=document.getElementById("last");document.documentElement.remove();document.appendChild(el);<\/script><span id=s><i id=i><u id=u>');
fdoc.contentDocument.close();
var docElCount = Array.from(fdoc.contentDocument.childNodes).filter(function (n) { return n.nodeType === 1; }).length;
var lastEl = fdoc.contentDocument.documentElement;
var lastKids = lastEl ? Array.from(lastEl.childNodes).map(function (n) { return n.nodeName; }).join(',') : 'NONE';
T('doc-parent', docElCount + ' ' + lastKids);
</script></body>
PAGE

cat > "$work/expected-edge" <<'EXPECTED'
@@ image-511 = 514
@@ b-image-511 = 513
@@ foster = true 513 x
@@ adoption = true 513 515
@@ dsd = I,U
@@ detached = SPAN,I
@@ doc-parent = 1 SPAN,I,U
EXPECTED

TMPDIR="$work" timeout 60 "$browser" --run --settle-ms=300 "file://$work/edge.html" > "$work/edge.log" 2>&1
grep '^@@' "$work/edge.log" > "$work/edge.out"
diff "$work/expected-edge" "$work/edge.out" || failed=1

# Processor time growth from 5000 to 20000 nested elements.
cat > "$work/growth.html" <<'PAGE'
<!doctype html><meta charset=utf-8><script>
var part = location.hash.slice(1).split(','), tag = part[0], n = +part[1];
var s = ('<' + tag + '>').repeat(n);
var dp = new DOMParser().parseFromString(s, 'text/html');
var ih = document.createElement('div');
ih.innerHTML = s;
console.log('@@ ' + dp.getElementsByTagName(tag).length + ' ' + ih.getElementsByTagName(tag).length);
</script>
PAGE

cat > "$work/growth.py" <<'PROGRAM'
import os
import resource
import subprocess
import sys

browser, page, work, tag, count = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4], int(sys.argv[5])
env = os.environ.copy()
env["TMPDIR"] = work


def used(n):
    """The seconds of the processor the page takes."""
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    run = subprocess.run([browser, "--run", "--settle-ms=300", "file://%s#%s,%d" % (page, tag, n)],
                         env=env, capture_output=True, text=True, timeout=300, check=False)
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    if "@@ %d %d" % (n, n) not in run.stdout + run.stderr:
        sys.exit("%s %d: not parsed" % (tag, n))
    return after.ru_utime - before.ru_utime


base = used(0)
some = max(used(count) - base, 0.0)
many = used(4 * count) - base
print("%s: %d nested %.2f s, %d nested %.2f s (%.2f s without)" % (tag, count, some, 4 * count, many, base))
# A square makes 16 times as much of four times the depth; the second is for what the machine does besides.
sys.exit(many > 7.0 * some + 1.0)
PROGRAM

for kind in div,5000 span,5000; do
	/usr/bin/python3 -I "$work/growth.py" "$browser" "$work/growth.html" "$work" "${kind%,*}" "${kind#*,}" || failed=1
done

if [ "$failed" -eq 0 ]; then
	echo "browser-parser-depth-host-test: PASS"
	exit 0
fi
echo "browser-parser-depth-host-test: FAIL"
exit 1
