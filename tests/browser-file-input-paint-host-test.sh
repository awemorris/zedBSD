#!/bin/sh
# Checks how a file input is drawn: its button and label, the chosen file's name
# beside it, its natural size, cutting a long name, and the colors, directions
# and languages.
# Last line: browser-file-input-paint-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-file-input-paint-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-file-input-paint}
name=browser-file-input-paint-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$browser" "$work" <<'PY'
import json
import math
import os
import re
import subprocess
import sys

browser, work = sys.argv[1], sys.argv[2]
failed = []

# The page parts every page shares: files(id, names) chooses them, box(id) reports an element's box, width(text, css)
# the width of a text set as the controls set theirs.
HEAD = '''<!DOCTYPE html><meta charset="utf-8"><title>file input paint</title>
<style>body{margin:0;font:13.333333px sans-serif}</style>
<script>
function choose(id, names) {
	var d = new DataTransfer(), i;
	for (i = 0; i < names.length; i++) d.items.add(new File(['x'], names[i]));
	document.getElementById(id).files = d.files;
}
function box(id) {
	var r = document.getElementById(id).getBoundingClientRect();
	return [r.left, r.top, r.width, r.height];
}
function width(text, css) {
	var s = document.createElement('span'), w;
	s.style.cssText = 'white-space:pre;' + (css || '');
	s.textContent = text;
	document.body.appendChild(s);
	w = s.getBoundingClientRect().width;
	s.remove();
	return w;
}
function computed(id, property) {
	return getComputedStyle(document.getElementById(id)).getPropertyValue(property);
}
function report(o) { console.log('J ' + JSON.stringify(o)); }
</script>
'''


def check(label, condition, detail=''):
    if condition:
        print('PASS ' + label)
    else:
        failed.append(label)
        print('FAIL ' + label + ((': ' + str(detail)) if detail != '' else ''))


class Page:
    def __init__(self, stem, body, language='en_US.UTF-8'):
        path = os.path.join(work, stem + '.html')
        with open(path, 'w', encoding='utf-8') as stream:
            stream.write(HEAD + body)
        env = dict(os.environ)
        for key in ('LC_ALL', 'LC_MESSAGES', 'LANGUAGE'):
            env.pop(key, None)
        env['LANG'] = language
        done = subprocess.run([browser, '--dump=paint', '--width=800', '--height=900', path], env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
        self.output = done.stdout.decode('utf-8', 'replace')
        self.values = {}
        self.rects = []
        self.texts = []
        for line in self.output.split('\n'):
            found = re.match(r'^console: J (.*)$', line)
            if found:
                self.values = json.loads(found.group(1))
            found = re.match(r'^rect (\S+) (\S+) (\S+) (\S+) (#[0-9a-f]{8})$', line)
            if found:
                self.rects.append(tuple(float(found.group(i)) for i in range(1, 5)) + (found.group(5),))
            found = re.match(r'^text (\S+) (\S+) \S+ face \d+ bold \d+ (#[0-9a-f]{8}) "(.*)"$', line)
            if found:
                self.texts.append((float(found.group(1)), float(found.group(2)), found.group(3), found.group(4)))

    # The text items whose baseline is in a box [left, top, width, height].
    def texts_in(self, box):
        return [t for t in self.texts if box[1] - 0.5 <= t[1] <= box[1] + box[3] + 0.5]

    def rects_in(self, box):
        return [r for r in self.rects if box[1] - 0.5 <= r[1] and r[1] + r[3] <= box[1] + box[3] + 0.5]

    # Splits a box's texts into the label's first item, and the items and the string after it.
    def parts(self, box, label):
        items = self.texts_in(box)
        joined = ''
        for index, item in enumerate(items):
            joined += item[3]
            if joined == label:
                rest = items[index + 1:]
                return items[0], rest, ''.join(t[3] for t in rest)
        return None, [], ''


def near(a, b, limit=1.0):
    return abs(a - b) <= limit


def ground(page, box, color):
    return [r for r in page.rects_in(box) if r[4] == color and r[2] > 20 and r[3] > 10]


def frame(page, box, button, color, thickness):
    x, y, w, h = button[0], button[1], button[2], button[3]
    want = [(x, y, w, thickness), (x, y + h - thickness, w, thickness),
            (x, y + thickness, thickness, h - 2 * thickness), (x + w - thickness, y + thickness, thickness, h - 2 * thickness)]
    have = [r[:4] for r in page.rects_in(box) if r[4] == color]
    return all(any(all(near(a, b, 0.05) for a, b in zip(one, other)) for other in have) for one in want)


# The natural width the drawing is to have: the wider of 34 zeros and the button with the text "nothing chosen" beside it,
# rounded up to a whole pixel.
def natural(zeros, label, none, zoom=1.0):
    return math.ceil(max(zeros, label + 16 * zoom + 4 * zoom + none) - 0.001)


# T1: nothing chosen.
page = Page('empty', '''
<input type=file id=a><br><input type=file id=m multiple><br><input type=button id=b value=x>
<script>
report({a: box('a'), m: box('m'), b: box('b'), file: width('Choose File'), files: width('Choose Files'),
	none: width('No file chosen'), zeros: width(new Array(35).join('0')),
	padding: computed('a', 'padding-left'), border: computed('a', 'border-top-style'),
	background: computed('a', 'background-color'), cursor: computed('a', 'cursor')});
</script>''')
v = page.values
check('style-padding', v.get('padding') == '0px', v.get('padding'))
check('style-border', v.get('border') == 'none', v.get('border'))
check('style-background', v.get('background') == 'rgba(0, 0, 0, 0)', v.get('background'))
check('style-cursor', v.get('cursor') == 'default', v.get('cursor'))
for key, label, count in (('a', 'Choose File', 'file'), ('m', 'Choose Files', 'files')):
    box = v.get(key, [0, 0, 0, 0])
    button_width = v.get(count, 0) + 16
    button_height = v.get('b', [0, 0, 0, 0])[3]
    button = ground(page, box, '#ffefefef')
    check(key + '-button', len(button) == 1 and near(button[0][0], box[0]) and near(button[0][1], box[1]) and
          near(button[0][2], button_width) and near(button[0][3], button_height), (button, button_width, button_height))
    check(key + '-frame', len(button) == 1 and frame(page, box, button[0], '#ff767676', 1), page.rects_in(box))
    item, rest, shown = page.parts(box, label)
    check(key + '-label', item is not None and near(item[0], box[0] + 8) and item[2] == '#ff000000', (item, page.texts_in(box)))
    check(key + '-none', shown == 'No file chosen' and len(rest) > 0 and near(rest[0][0], box[0] + button_width + 4) and
          item is not None and near(rest[0][1], item[1], 0.01), (shown, rest, button_width))
    check(key + '-width', near(box[2], natural(v.get('zeros', 0), v.get('file' if key == 'a' else 'files', 0), v.get('none', 0))),
          (box[2], v))
    check(key + '-height', near(box[3], button_height), (box[3], button_height))
    check(key + '-no-field', not [r for r in page.rects_in(box) if r[4] == '#ffffffff' or r[2] == 2 or r[3] == 2], page.rects_in(box))

# T2: other sizes.
page = Page('sizes', '''
<input type=file id=big style="font-size:20px"><br><input type=file id=wide style="width:200px"><br>
<input type=file id=padded style="padding:5px;border:3px solid red"><br><input type=file id=zoomed style="zoom:2"><br>
<input type=button id=b20 value=x style="font-size:20px"><input type=button id=b2 value=x style="zoom:2">
<script>
var big = 'font-size:20px', two = 'zoom:2', zeros = new Array(35).join('0');
report({big: box('big'), wide: box('wide'), padded: box('padded'), zoomed: box('zoomed'), b20: box('b20'), b2: box('b2'),
	file: width('Choose File'), none: width('No file chosen'), zeros: width(zeros),
	file20: width('Choose File', big), none20: width('No file chosen', big), zeros20: width(zeros, big),
	file2: width('Choose File', two), none2: width('No file chosen', two), zeros2: width(zeros, two)});
</script>''')
v = page.values
want = natural(v.get('zeros20', 0), v.get('file20', 0), v.get('none20', 0))
check('size-big', near(v.get('big', [0] * 4)[2], want) and near(v.get('big', [0] * 4)[3], v.get('b20', [0] * 4)[3]), (v.get('big'), want))
line = v.get('b20', [0] * 4)[3] - 6
check('size-big-height', near(v.get('big', [0] * 4)[3], line + 6), v.get('big'))
normal = natural(v.get('zeros', 0), v.get('file', 0), v.get('none', 0))
height = v.get('wide', [0] * 4)[3]
check('size-wide', near(v.get('wide', [0] * 4)[2], 200), v.get('wide'))
check('size-padded', near(v.get('padded', [0] * 4)[2], normal + 16) and near(v.get('padded', [0] * 4)[3], height + 16), (v.get('padded'), normal))
want = natural(v.get('zeros2', 0), v.get('file2', 0), v.get('none2', 0), 2.0)
check('size-zoomed', near(v.get('zoomed', [0] * 4)[2], want) and near(v.get('zoomed', [0] * 4)[3], v.get('b2', [0] * 4)[3]),
      (v.get('zoomed'), want, v.get('b2')))
box = v.get('padded', [0] * 4)
check('size-padded-border', frame(page, box, box, '#ffff0000', 3) or
      len([r for r in page.rects_in(box) if r[4] == '#ffff0000']) == 4, page.rects_in(box))
box = v.get('zoomed', [0] * 4)
button = ground(page, box, '#ffefefef')
check('size-zoomed-button', len(button) == 1 and near(button[0][2], v.get('file2', 0) + 32) and frame(page, box, button[0], '#ff767676', 2),
      (button, page.rects_in(box)))

# T3: chosen names, a long one cut in its middle, and the box's size unchanged.
LONG = 'とても長い名前の書類をここに置いてあります これは試験のためのものです 最後まで長い.txt'
EMOJI = '\U0001f600' * 60 + '.txt'
page = Page('chosen', '''
<input type=file id=one><br><input type=file id=three multiple><br><input type=file id=long><br>
<input type=file id=narrow style="width:120px"><br><input type=file id=emoji><br><input type=file id=none>
<script>
var LONG = %s, EMOJI = %s;
choose('one', ['x.txt']);
choose('three', ['a', 'b', 'c']);
choose('long', [LONG]);
choose('narrow', [LONG]);
choose('emoji', [EMOJI]);
report({one: box('one'), three: box('three'), long: box('long'), narrow: box('narrow'), emoji: box('emoji'), none: box('none'),
	file: width('Choose File'), files: width('Choose Files')});
</script>''' % (json.dumps(LONG), json.dumps(EMOJI)))
v = page.values
empty_width = v.get('none', [0] * 4)[2]
item, rest, shown = page.parts(v.get('one', [0] * 4), 'Choose File')
check('name-one', shown == 'x.txt' and near(v.get('one', [0] * 4)[2], empty_width), (shown, v.get('one')))
item, rest, shown = page.parts(v.get('three', [0] * 4), 'Choose Files')
check('name-three', shown == '3 files', shown)
cut = {}
for key, full in (('long', LONG), ('narrow', LONG), ('emoji', EMOJI)):
    box = v.get(key, [0] * 4)
    item, rest, shown = page.parts(box, 'Choose File')
    ends = shown.split('…')
    check(key + '-cut', len(ends) == 2 and full.startswith(ends[0]) and full.endswith(ends[1]) and len(shown) < len(full) and
          '�' not in shown, shown)
    check(key + '-start', len(rest) > 0 and near(rest[0][0], box[0] + v.get('file', 0) + 20), rest)
    check(key + '-size', near(box[2], 120 if key == 'narrow' else empty_width), (box, empty_width))
    if len(rest) > 0:
        cut[key] = (rest[0][0], shown, box)
page = Page('cut-widths', '''<body><script>report({widths: %s.map(function (s) { return width(s); })});</script>''' %
            json.dumps([cut[key][1] for key in sorted(cut)]))
widths = page.values.get('widths', [])
for index, key in enumerate(sorted(cut)):
    start, shown, box = cut[key]
    check(key + '-inside', index < len(widths) and start + widths[index] <= box[0] + box[2] + 1,
          (start, widths, box))

# T4: the drawing follows what a script chooses and clears.
page = Page('changed', '''
<input type=file id=a><br><input type=file id=c>
<script>
choose('a', ['later.txt']);
choose('c', ['gone.txt']);
report({a: box('a'), c: box('c')});
document.getElementById('c').value = '';
</script>''')
v = page.values
item, rest, shown = page.parts(v.get('a', [0] * 4), 'Choose File')
check('changed-name', shown == 'later.txt', shown)
item, rest, shown = page.parts(v.get('c', [0] * 4), 'Choose File')
check('changed-cleared', shown == 'No file chosen', shown)

# T5: disabled, the dark scheme and right to left.
page = Page('states', '''
<input type=file id=d disabled><br><input type=file id=dark style="color-scheme:dark"><br>
<input type=file id=dd disabled style="color-scheme:dark"><br><input type=file id=r dir=rtl><br>
<input type=file id=rl dir=rtl><br>
<script>
choose('rl', ['name.txt']);
report({d: box('d'), dark: box('dark'), dd: box('dd'), r: box('r'), rl: box('rl'), color: computed('d', 'color'),
	darkcolor: computed('dd', 'color'), file: width('Choose File'), none: width('No file chosen'), name: width('name.txt')});
</script>''')
v = page.values
check('disabled-color', v.get('color') == 'rgb(84, 84, 84)', v.get('color'))
check('disabled-dark-color', v.get('darkcolor') == 'rgb(170, 170, 170)', v.get('darkcolor'))
for key, fill, edge, label_color, name_color in (
        ('d', '#4defefef', '#4d767676', '#4d101010', '#ff545454'),
        ('dark', '#ff6b6b6b', '#ff6b6b6b', '#ffffffff', None),
        ('dd', '#4d6b6b6b', '#4d6b6b6b', '#4dffffff', '#ffaaaaaa')):
    box = v.get(key, [0] * 4)
    button = ground(page, box, fill)
    check(key + '-ground', len(button) >= 1, page.rects_in(box))
    check(key + '-frame', len(button) >= 1 and frame(page, box, button[0], edge, 1), page.rects_in(box))
    item, rest, shown = page.parts(box, 'Choose File')
    check(key + '-label-color', item is not None and item[2] == label_color, item)
    if name_color is not None:
        check(key + '-name-color', len(rest) > 0 and rest[0][2] == name_color, rest)
for key, text, measured in (('r', 'No file chosen', 'none'), ('rl', 'name.txt', 'name')):
    box = v.get(key, [0] * 4)
    button_width = v.get('file', 0) + 16
    button = ground(page, box, '#ffefefef')
    check(key + '-button-right', len(button) == 1 and near(button[0][0] + button[0][2], box[0] + box[2]), (button, box))
    item, rest, shown = page.parts(box, 'Choose File')
    check(key + '-label', item is not None and near(item[0], box[0] + box[2] - button_width + 8), item)
    check(key + '-name', shown == text and len(rest) > 0 and
          near(rest[0][0] + v.get(measured, 0), box[0] + box[2] - button_width - 4), (shown, rest, box))

# T6: Japanese.
page = Page('japanese', '''
<input type=file id=a><br><input type=file id=m multiple><br><input type=file id=t multiple>
<script>
choose('t', ['a', 'b', 'c']);
report({a: box('a'), m: box('m'), t: box('t'), language: navigator.language, label: width('ファイルを選択'),
	none: width('選択されていません'), zeros: width(new Array(35).join('0'))});
</script>''', 'ja_JP.UTF-8')
v = page.values
check('japanese-language', str(v.get('language', '')).startswith('ja'), v.get('language'))
for key, want in (('a', '選択されていません'), ('m', '選択されていません'), ('t', '3 個のファイル')):
    item, rest, shown = page.parts(v.get(key, [0] * 4), 'ファイルを選択')
    check('japanese-' + key, item is not None and shown == want, (page.texts_in(v.get(key, [0] * 4))))
check('japanese-width', near(v.get('a', [0] * 4)[2], natural(v.get('zeros', 0), v.get('label', 0), v.get('none', 0))),
      (v.get('a'), v))

sys.exit(1 if failed else 0)
PY
status=$?

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
