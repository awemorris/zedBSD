#!/bin/sh
# Checks where selected text is highlighted: with everything selected, the
# rectangles painted are those getClientRects() lists for a span around each
# text, whatever block, line and order the text is laid out in.
# Last line: browser-selection-rects-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-rects-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selection-rects}
python=${PYTHON:-/usr/bin/python3}
name=browser-selection-rects-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, re, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

STYLE = ('body{margin:0;width:400px;font:16px/24px monospace}p,div,pre{margin:0 0 6px}'
         '.chip{display:inline-block;padding:2px;border:1px solid}')

# Lines of several texts, texts of several lines, texts of no line, and blocks inside and beside one another.
CASES = {
    'wrapped': '<p>one <b>two</b> three <i>four <b>five</b></i> six seven eight nine ten eleven twelve thirteen <b>fourteen</b> </p>',
    'letter': '<style>.l::first-letter{font-size:32px}</style><p class=l>First letter larger than the rest of a text that wraps over lines</p>',
    'floated': '<style>.f::first-letter{float:left;font-size:40px}</style><p class=f>Floated letter beside a text that wraps over some lines of the block</p>',
    'pre': '<pre>a line\n\n<b>after a blank</b>\n\n\n\ttab\tand more\nlast </pre>',
    'bidi': '<p>abc <b>&#x5D0;&#x5D1;&#x5D2; &#x5D3;&#x5D4;</b> def 123 <span dir=rtl>one &#x5D0;&#x5D1; two</span> and more words that wrap</p>'
            '<p dir=rtl>&#x5D0;&#x5D1; abc <b>def</b> &#x5D6;&#x5D7; and more words to wrap the line <i>here</i> &#x5D9;</p>',
    'chips': '<p>text <span class=chip>a</span> <span class=chip>b <b>c</b></span> between <span class=chip>d<br>e</span> and a tail that wraps</p>',
    'ruby': '<p>a <ruby>base<rt>note</rt>two<rt>b</rt></ruby> after <ruby>another<rt>annotation</rt></ruby> and words that wrap over</p>',
    'split': '<p>before <b>bold <span style="display:block">a block in it</span> after the block</b> tail</p>',
    'columns': '<div style="columns:3;width:360px">columns cut <b>this text</b> in parts that go on from one to the next <i>and the last</i> ends here</div>',
    'table': '<table><tr><td>cell <b>one</b><td>cell two<tr><td>cell three</table>',
    'hanging': '<div style="white-space:pre-wrap;width:100px">spaces     that hang     at the end     </div>',
    'items': '<div style="display:flex"><span>flex <b>item</b></span><span>another</span></div>'
             '<div style="display:grid;grid-template-columns:1fr 1fr"><span>grid <b>item</b></span><span>another item that wraps over lines</span></div>',
    'placed': '<div style="position:relative;left:5px"><span style="position:absolute;left:200px">placed</span>beside <b>it</b></div>',
    'unseen': '<div>  <b>  </b>  lead <span style="display:none">none</span><b>  </b> and trail  <b>  </b> </div>',
}

# Puts a span around each text, selects all of it and tells the rectangles of the spans.
SCRIPT = '''
var walk = document.createTreeWalker(document.body, 4), texts = [], node, span, out = [], i, k, r;
while ((node = walk.nextNode())) if (!/^(STYLE|SCRIPT)$/.test(node.parentNode.nodeName)) texts.push(node);
for (i = 0; i < texts.length; i++) {
	span = document.createElement('span');
	texts[i].parentNode.insertBefore(span, texts[i]);
	span.appendChild(texts[i]);
	texts[i] = span;
}
getSelection().selectAllChildren(document.body);
for (i = 0; i < texts.length; i++) for (r = texts[i].getClientRects(), k = 0; k < r.length; k++)
	if (r[k].width > 0) out.push([r[k].left.toFixed(2), r[k].top.toFixed(2), r[k].width.toFixed(2), r[k].height.toFixed(2)].join(' '));
console.log('RECTS ' + out.join('|'));
'''

def run(path, *args):
    result = subprocess.run([browser] + list(args) + ['--width=800', '--height=600', path], cwd=work,
                            capture_output=True, text=True, errors='replace', timeout=60)
    if result.returncode != 0:
        print('the browser exits %d: %s' % (result.returncode, result.stderr[-800:]))
    return result.stdout + result.stderr

def numbers(rects):
    return sorted([float(v) for v in r] for r in rects if float(r[2]) > 0)

# The rectangle around two: a line's highlight goes over a first letter and the text after it, which a span lists apart.
def around(a, b):
    left, top = min(a[0], b[0]), min(a[1], b[1])
    return [left, top, max(a[0] + a[2], b[0] + b[2]) - left, max(a[1] + a[3], b[1] + b[3]) - top]

# Whether the rectangles are the same but for the rounding of a sixty-fourth of a pixel.
def same(a, b):
    return len(a) == len(b) and all(abs(x - y) < 0.02 for p, q in zip(a, b) for x, y in zip(p, q))

for case, body in CASES.items():
    path = case + '.html'
    with open(os.path.join(work, path), 'w') as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>%s</style></head><body>%s<script>%s</script></body></html>' % (STYLE, body, SCRIPT))
    told = re.search(r'RECTS (.*)', run(path, '--run', '--settle-ms=50'))
    want = numbers(r.split() for r in told.group(1).split('|')) if told else []
    got = numbers(re.findall(r'^rect (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) #59338fff', run(path, '--dump=paint'), re.M))
    if case == 'letter':
        beside = [r for r in want if r[0] > 0]
        want = sorted([around(want[0], r) for r in beside] + [r for r in want[1:] if r not in beside])
    ok = len(want) > 0 and same(got, want)
    print(('ok: ' if ok else 'FAIL: ') + case + (' %d' % len(got) if ok else ''))
    if not ok:
        failures += 1
        print('  painted: %s\n  listed: %s' % (got, want))

sys.exit(1 if failures else 0)
PY
if [ $? -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; exit 1; fi
