#!/bin/sh
# Checks display: list-item markers on ::before and ::after pseudo-elements,
# parent <li> marker preservation when ::before is list-item, counter-reset and
# counter-increment: list-item, <ol reversed>, list-style-position inside and
# outside, list-style-image fallback, and layout reuse across class toggles.
# Last line: browser-pseudo-list-item-marker-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-pseudo-list-item-marker-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-pseudo-list-item-marker-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-pseudo-list-item-marker.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Pseudo-element list-item marker</title>
<style>
body { font-family: monospace; font-size: 16px; line-height: 22px; margin: 16px 40px; }
ol, ul { margin: 8px 0; padding-left: 40px; }
.pdisc::before { content: "before-disc"; display: list-item; list-style-type: disc; }
.pafter::after { content: "after-sq"; display: list-item; list-style-type: square; }
.pdec::before { content: "before-dec"; display: list-item; list-style-type: decimal; }
.pdec-after::after { content: "after-dec"; display: list-item; list-style-type: decimal; }
.pinc::before { content: "inc-item"; display: list-item; list-style-type: decimal; counter-increment: list-item 5; }
.preset::before { content: "reset-item"; display: list-item; list-style-type: decimal; counter-reset: list-item 10; }
.pinside::before { content: "inside-item"; display: list-item; list-style-type: disc; list-style-position: inside; }
.poutside::before { content: "outside-item"; display: list-item; list-style-type: disc; list-style-position: outside; }
.pimg::before {
	content: "img-item";
	display: list-item;
	list-style-image: url("data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='12' height='12'><rect width='12' height='12' fill='green'/></svg>");
}
</style>
<body>
<div class="pdisc">host-disc</div>
<div class="pafter">host-after</div>
<ol>
  <li class="pdec">li1-host</li>
  <li>li2-next</li>
</ol>
<ol>
  <li class="pdec-after">lia-host</li>
  <li>lib-next</li>
</ol>
<ol>
  <li class="pinc">linc-host</li>
  <li>linc2-next</li>
</ol>
<ol>
  <li class="preset">lres-host</li>
  <li>lres2-next</li>
</ol>
<ol reversed>
  <li class="pdec">lrev1-host</li>
  <li>lrev2-next</li>
</ol>
<div class="pinside">host-inside</div>
<div class="poutside">host-outside</div>
<div class="pimg">host-img</div>
</body>
HTML

cat > "$work/reuse.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Pseudo-element list-item reuse</title>
<style>
body { font-family: monospace; font-size: 16px; line-height: 22px; margin: 16px 40px; }
ol { margin: 8px 0; padding-left: 40px; }
.pdec::before { content: "tog-before"; display: list-item; list-style-type: decimal; }
</style>
<body>
<ol>
  <li id="t1">tog-host</li>
  <li id="t2">tog-next</li>
</ol>
<script>
var params = new URLSearchParams(location.search);
var mode = params.get('mode') || 'add';
document.body.offsetHeight;
var t1 = document.getElementById('t1');
if (mode === 'add') {
	t1.className = 'pdec';
	document.body.offsetHeight;
} else if (mode === 'remove') {
	t1.className = 'pdec';
	document.body.offsetHeight;
	t1.className = '';
	document.body.offsetHeight;
}
</script>
</body>
HTML

"$browser" --dump=layout "$work/test.html" > "$work/test.layout" 2>&1
rc1=$?
"$browser" --dump=layout "$work/reuse.html?mode=add" > "$work/reuse-add.layout" 2>&1
rc2=$?
"$browser" --dump=layout "$work/reuse.html?mode=remove" > "$work/reuse-remove.layout" 2>&1
rc3=$?

/usr/bin/python3 - "$work/test.layout" "$work/reuse-add.layout" "$work/reuse-remove.layout" <<'PY'
import re, sys

def parse_lines(path):
    lines = []
    cur = None
    for raw in open(path, encoding="utf-8"):
        s = raw.strip()
        if s.startswith("line "):
            cur = []
            lines.append(cur)
        elif s.startswith("text ") and cur is not None:
            m = re.match(r'text\s+([-0-9.]+)\s+w\s+([-0-9.]+)\s+\S+\s+"(.*)"$', s)
            if m:
                cur.append((float(m.group(1)), m.group(3)))
    return lines

def find_line(lines, token):
    for items in lines:
        joined = "".join(t for _, t in items)
        if token in joined:
            return items
    return None

def check_marker(lines, token, want, label, inside=None):
    items = find_line(lines, token)
    if items is None:
        print(f"FAIL {label}: line with {token!r} not found")
        return False
    texts = [t for _, t in items]
    if want not in texts:
        print(f"FAIL {label}: want marker {want!r} in {texts}")
        return False
    if inside is not None:
        mx = [x for x, t in items if t == want][0]
        tx = [x for x, t in items if token.split("-")[0] in t][0]
        if inside and not (mx < tx and tx - mx < 25.0):
            print(f"FAIL {label}: expected inside marker x={mx} near text x={tx}")
            return False
        if not inside and not (mx < tx and tx - mx >= 10.0):
            print(f"FAIL {label}: expected outside marker x={mx} left of text x={tx}")
            return False
    print(f"PASS {label}")
    return True

ok = True
L = parse_lines(sys.argv[1])
ok &= check_marker(L, "before-disc", "\u2022", "before-disc")
ok &= check_marker(L, "after-sq", "\u25aa", "after-sq")
ok &= check_marker(L, "before-dec", "2.", "ol-before-dec")
ok &= check_marker(L, "li1-host", "1.", "ol-parent-li1-kept")
ok &= check_marker(L, "li2-next", "3.", "ol-li2-number")
ok &= check_marker(L, "lia-host", "1.", "ol-after-parent-lia")
ok &= check_marker(L, "after-dec", "2.", "ol-after-dec")
ok &= check_marker(L, "lib-next", "3.", "ol-after-lib")
ok &= check_marker(L, "inc-item", "6.", "counter-increment-pseudo")
ok &= check_marker(L, "linc-host", "1.", "counter-increment-parent")
ok &= check_marker(L, "linc2-next", "7.", "counter-increment-next")
ok &= check_marker(L, "reset-item", "11.", "counter-reset-pseudo")
ok &= check_marker(L, "lres-host", "1.", "counter-reset-parent")
ok &= check_marker(L, "lres2-next", "2.", "counter-reset-next")
ok &= check_marker(L, "lrev1-host", "2.", "reversed-parent")
ok &= check_marker(L, "lrev2-next", "0.", "reversed-next")
ok &= check_marker(L, "inside-item", "\u2022", "list-style-position-inside", inside=True)
ok &= check_marker(L, "outside-item", "\u2022", "list-style-position-outside", inside=False)
ok &= check_marker(L, "img-item", "\u2022", "list-style-image-fallback")

LA = parse_lines(sys.argv[2])
ok &= check_marker(LA, "tog-before", "2.", "reuse-add-before")
ok &= check_marker(LA, "tog-host", "1.", "reuse-add-host")
ok &= check_marker(LA, "tog-next", "3.", "reuse-add-next")

LR = parse_lines(sys.argv[3])
ok &= check_marker(LR, "tog-host", "1.", "reuse-remove-host")
ok &= check_marker(LR, "tog-next", "2.", "reuse-remove-next")

sys.exit(0 if ok else 1)
PY
rc4=$?

if [ "$rc1" -eq 0 ] && [ "$rc2" -eq 0 ] && [ "$rc3" -eq 0 ] && [ "$rc4" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
