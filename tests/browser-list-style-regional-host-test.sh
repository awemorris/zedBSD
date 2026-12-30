#!/bin/sh
# Checks the counter styles that write with tables (Hebrew, Armenian, Georgian,
# the East Asian long forms, the Ethiopic and Hangul styles) on the Linux host,
# as list markers, in counter() and in what getComputedStyle tells of them,
# and that a list-style-type naming no known style numbers in decimals and
# keeps its name (CSS Counter Styles 3 sections 6 and 7; the characters were
# compared with Chromium's).  The Hebrew markers are in their visual order.
# Last line: browser-list-style-regional-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-style-regional-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-style-regional}
name=browser-list-style-regional-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Each style's markers for 0, 1, 15, 16, 115, 999, 1000, 10999 and -3.
cat > "$work/rows" <<'TEXT'
hebrew 0.|א.|וט.|זט.|וטק.|טצקתת.|׳א.|טצקתת׳י.|-3.
armenian 0.|Ա.|ԺԵ.|ԺԶ.|ՃԺԵ.|ՋՂԹ.|Ռ.|10999.|-3.
lower-armenian 0.|ա.|ժե.|ժզ.|ճժե.|ջղթ.|ռ.|10999.|-3.
georgian 0.|ა.|იე.|ივ.|რიე.|შჟთ.|ჩ.|ჵშჟთ.|-3.
cjk-earthly-branch 〇、|子、|一五、|一六、|一一五、|九九九、|一〇〇〇、|一〇九九九、|-3、
cjk-heavenly-stem 〇、|甲、|一五、|一六、|一一五、|九九九、|一〇〇〇、|一〇九九九、|-3、
simp-chinese-informal 零、|一、|十五、|十六、|一百一十五、|九百九十九、|一千、|一万零九百九十九、|负三、
simp-chinese-formal 零、|壹、|壹拾伍、|壹拾陆、|壹佰壹拾伍、|玖佰玖拾玖、|壹仟、|壹万零玖佰玖拾玖、|负叁、
trad-chinese-informal 零、|一、|十五、|十六、|一百一十五、|九百九十九、|一千、|一萬零九百九十九、|負三、
cjk-ideographic 零、|一、|十五、|十六、|一百一十五、|九百九十九、|一千、|一萬零九百九十九、|負三、
trad-chinese-formal 零、|壹、|壹拾伍、|壹拾陸、|壹佰壹拾伍、|玖佰玖拾玖、|壹仟、|壹萬零玖佰玖拾玖、|負參、
japanese-informal 〇、|一、|十五、|十六、|百十五、|九百九十九、|千、|一〇九九九、|マイナス三、
japanese-formal 零、|壱、|壱拾伍、|壱拾六、|壱百壱拾伍、|九百九拾九、|壱阡、|一〇九九九、|マイナス参、
korean-hangul-formal 영,|일,|일십오,|일십육,|일백일십오,|구백구십구,|일천,|일만 구백구십구,|마이너스 삼,
korean-hanja-informal 零,|一,|十五,|十六,|百十五,|九百九十九,|千,|萬 九百九十九,|마이너스 三,
korean-hanja-formal 零,|壹,|壹拾五,|壹拾六,|壹百壹拾五,|九百九拾九,|壹仟,|壹萬 九百九拾九,|마이너스 參,
ethiopic-numeric 0/|፩/|፲፭/|፲፮/|፻፲፭/|፱፻፺፱/|፲፻/|፼፱፻፺፱/|-3/
ethiopic-halehame 0፦|ሀ፦|ወ፦|ዐ፦|መኀ፦|ሀነኀ፦|ሀነነ፦|ዐሰሀ፦|-3፦
ethiopic-halehame-am 0፦|ሀ፦|ኘ፦|አ፦|ሐአ፦|ጸቀ፦|ጸበ፦|በሐበ፦|-3፦
ethiopic-halehame-ti-er 0፦|ሀ፦|አ፦|ከ፦|ሐየ፦|ሀሀሸ፦|ሀሀቀ፦|ተነገ፦|-3፦
ethiopic-halehame-ti-et 0፦|ሀ፦|ነ፦|ኘ፦|ሐቸ፦|ጨቸ፦|ጨኀ፦|ቀአአ፦|-3፦
hangul 0.|가.|가가.|가나.|아다.|마가마.|마가바.|다하가자.|-3.
hangul-consonant 0.|ㄱ.|ㄱㄱ.|ㄱㄴ.|ㅇㄷ.|ㅁㄱㅁ.|ㅁㄱㅂ.|ㄷㅎㄱㅈ.|-3.
TEXT

cat > "$work/page.py" <<'PY'
import sys

styles = [line.split(' ')[0] for line in open(sys.argv[1] + '/rows', encoding='utf-8')]
page = '''<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 0; font: 16px/30px sans-serif; }
ol { margin: 0; padding: 0 0 0 600px; }
li { height: 30px; }
p::before { counter-reset: n 115; content: counter(n, japanese-formal); }
</style>
<body><script>
var styles = STYLES;
styles.concat(['upper-armenian', 'nonsense', 'CamelCase']).forEach(function (type) {
	var list = document.body.appendChild(document.createElement('ol'));
	list.style.listStyleType = type;
	var told = getComputedStyle(list).listStyleType;
	if (told !== type)
		console.log('MARK not told: ' + type + ' ' + told);
	document.body.removeChild(list);
});
styles.concat(['upper-armenian', 'nonsense']).forEach(function (type) {
	var list = document.createElement('ol');
	list.style.listStyleType = type;
	[0, 1, 15, 16, 115, 999, 1000, 10999, -3].forEach(function (value) {
		var item = document.createElement('li');
		item.value = value;
		item.textContent = 'x';
		list.appendChild(item);
	});
	document.body.appendChild(list);
});
</script>
<p style="margin: 0"></p>
'''.replace('STYLES', repr(styles))
open(sys.argv[1] + '/test.html', 'w', encoding='utf-8').write(page)
PY

cat > "$work/check.py" <<'PY'
import re
import sys

failed = 0
rows = {}
for line in open(sys.argv[1] + '/dump.txt', encoding='utf-8', errors='replace'):
	if 'MARK' in line:
		print('FAIL', line.strip())
		failed = 1
	text = re.match(r'text (-?[\d.]+) ([\d.]+) .*? #[0-9a-f]{8} "(.*)"$', line.rstrip('\n'))
	if not text:
		continue
	x = float(text.group(1))
	row = int(float(text.group(2)) // 30)

	# The items' own "x" stands at the padding; the markers are left of it.
	if x >= 600:
		continue
	rows.setdefault(row, []).append((x, text.group(3)))

markers = [''.join(t for _, t in sorted(rows[number])) for number in sorted(rows)]
want = [line.rstrip('\n').split(' ', 1) for line in open(sys.argv[1] + '/rows', encoding='utf-8')]
armenian = [values for style, values in want if style == 'armenian'][0]
want.append(['upper-armenian', armenian])
want.append(['nonsense', '0.|1.|15.|16.|115.|999.|1000.|10999.|-3.'])
for at, (style, values) in enumerate(want):
	got = '|'.join(markers[at * 9:at * 9 + 9])
	if got != values:
		print('FAIL', style, got, 'want', values)
		failed = 1

# The paragraph after the lists has its counter() text alone.
counted = markers[len(want) * 9:]
if counted != ['壱百壱拾伍']:
	print('FAIL counter()', counted)
	failed = 1
sys.exit(failed)
PY

/usr/bin/python3 -I "$work/page.py" "$work" || { echo "$name: FAIL (page)"; exit 1; }
timeout 60 "$browser" --dump=paint --width=800 --height=11000 "$work/test.html" > "$work/dump.txt" 2>&1 || {
	echo "$name: FAIL (dump)"
	exit 1
}
if /usr/bin/python3 -I "$work/check.py" "$work"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
