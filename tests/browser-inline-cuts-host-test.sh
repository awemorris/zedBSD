#!/bin/sh
# Checks that the words a block's text was cut into are used again by the later
# layouts of the block, and that this changes no layout:
#   1. In a column of 50 paragraphs in a row (measured at several widths), the
#      text is cut no more than 1.2 times a paragraph (layout.cuts.made.count),
#      and the words cut are used again (layout.cuts.used.count).
#   2. The layout dumps and the sizes a script reads are the same with the kept
#      words off (BROWSER_LAYOUT_CUTS=off), as they are by default, and checked
#      against words cut again (BROWSER_LAYOUT_CUTS=verify), which stops the
#      program at a difference.  The pages have the text and the box shapes that
#      are and are not kept.
#   3. The same with the items laid out on several threads
#      (BROWSER_LAYOUT_PARALLEL=verify and shuffle).
# Last line: browser-inline-cuts-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-cuts-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-inline-cuts-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-inline-cuts.XXXXXX") || exit 1
fi
failed=0

fail() {
	echo "browser-inline-cuts-host-test: $1"
	failed=1
}

font_mono="$root/build/browser-linux/share/fonts/keiland-mono.ttf"
[ -f "$font_mono" ] || { echo "browser-inline-cuts-host-test: FAIL (missing $font_mono)"; exit 1; }
cp "$font_mono" "$work/mono.ttf" || exit 1

# Page 1: a row, in it a column, in it 50 paragraphs, each cut once when it can be.
{
	echo '<!DOCTYPE html><meta charset="utf-8"><title>inline-cuts-count</title>'
	echo '<body style="margin:0;font:16px/20px monospace"><div style="display:flex"><div style="display:flex;flex-direction:column">'
	n=0
	while [ "$n" -lt 50 ]; do
		echo "<p>Paragraph $n: the quick brown fox jumps over the lazy dog and <b>keeps</b> running until the line wraps.</p>"
		n=$((n + 1))
	done
	echo '</div></div>'
} > "$work/count.html"

# Page 2: text of many scripts and styles, each block in an item of a row in a
# column in a row, so that it is laid out at a wide, a narrow and its own width.
cat > "$work/head" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>inline-cuts-text</title>
<style>
body { margin: 0; font: 16px/20px monospace; }
.row { display: flex; gap: 4px; }
.col { display: flex; flex-direction: column; flex: auto; }
.col > div { border: 1px solid #888; }
.deco { border: 2px solid red; padding: 0 3px; background: #eee; }
.clone { box-decoration-break: clone; -webkit-box-decoration-break: clone; }
.tall { border: 1px solid blue; padding: 5% 4px; }
.pct { border: 1px solid green; padding: 0 5%; }
</style>
PAGE
{
	cat "$work/head"
	cat <<'PAGE'
<div class="row"><div class="col">
<div>日本語の文章は、空白がなくてもどこでも折り返せる。句読点「、」や「。」は行の始めに来ない。長い長い長い長い長い長い長い長い長い文。</div>
<div dir="rtl">مرحبا بالعالم، هذا نص عربي طويل يلتف على عدة أسطر مع الأرقام 12345 وبعض English words في الوسط.</div>
<div>Left to right with עברית מעורבת (in brackets) and العربية 42% then more English text afterwards.</div>
<div>Emoji 👨‍👩‍👧‍👦👨‍👩‍👧‍👦 🇯🇵🇺🇸🇬🇧 👍🏽👍🏽👍🏽👍🏽 wrapping around the narrow box here.</div>
<div>ภาษาไทยไม่มีช่องว่างระหว่างคำดังนั้นการตัดบรรทัดต้องใช้พจนานุกรมหรือกฎของอักขระ</div>
</div><div class="col">
<div style="word-break:break-all">Supercalifragilisticexpialidocious_and_another_very_long_token_that_is_cut_into_three_or_more_lines_0123456789</div>
<div style="overflow-wrap:anywhere">anotherextremelylongwordthatcannotbreakanywhereelse_butmustbecutsomewhere_abcdefghijklmnopqrstuvwxyz short words</div>
<div style="overflow-wrap:break-word;text-align:justify">justify me: hyphen&shy;ation and dis&shy;established&shy;ment arian&shy;ism, with enough words to fill several lines of text.</div>
<div style="letter-spacing:2px;word-spacing:5px">Spaced letters and words, a b c d e f g h i j k l m n o p.</div>
<div>Forced<br>break and op<wbr>portu<wbr>nity and <br><br>two breaks.<br></div>
</div></div>
<div class="row"><div class="col">
<div style="white-space:pre">a	b	c
ab	cd	ef
abcdefg	h</div>
<div style="white-space:pre-wrap">leading   spaces   kept   and	tabs	wrap when the line is too long for the box to hold them     </div>
<div style="white-space:break-spaces">break   spaces   mode   with      many      spaces      here      to      wrap      </div>
<div style="white-space:pre-line">pre line
with   collapsed     spaces and a feed
here</div>
</div><div class="col">
<div>Nested <span class="deco">span with <em class="deco">an em inside that wraps over lines</em> and more text after</span> the end.</div>
<div>Cloned <span class="deco clone">decorated inline that repeats its borders on every line it is broken into here</span> tail.</div>
<div>Tall <span class="tall">padding in percent of the height only</span> with left and right in pixels.</div>
<div>Isolated <span dir="rtl">שלום עולם 123</span> inside <bdi>مرحبا</bdi> the line.</div>
<div style="list-style-position:inside;display:list-item;margin-left:20px">A list item with its marker inside and text that goes to a second line.</div>
</div></div>
PAGE
} > "$work/text.html"

# Page 3: the shapes the cut is not kept for, mixed with text.
{
	cat "$work/head"
	cat <<'PAGE'
<div class="row"><div class="col">
<div>Percent <span class="pct">padding of the block's width</span> in an inline box, and text to wrap after it.</div>
<div>An <span style="display:inline-block;padding:2px;border:1px solid">inline block with its own words</span> in a line of text that goes on.</div>
<div>A picture <img alt="" src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='30' height='20'/%3E"> in the text of the line that goes on and on.</div>
<div><span style="float:left;width:40px;height:30px;background:#ccc"></span>Text beside a float, long enough to go below it and take a few lines.</div>
<div>Ruby <ruby>漢字<rt>かんじ</rt></ruby> and <ruby>東京<rt>とうきょう</rt></ruby> in a line that wraps around.</div>
<div style="writing-mode:vertical-rl;height:120px">Vertical text that goes down the page and wraps into columns here.</div>
</div><div class="col">
<div style="width:50%">A block of a percentage width with <span style="margin:0 4px">a margin in pixels</span> and words.</div>
<div style="text-overflow:ellipsis;overflow:hidden;white-space:nowrap">A single line that is far too long for its box and ends in an ellipsis marker.</div>
<div style="display:-webkit-box;-webkit-line-clamp:2;-webkit-box-orient:vertical;overflow:hidden">A clamped block of text that should stop after its second line however long it may be.</div>
</div></div>
PAGE
} > "$work/shapes.html"

# Page 4: a web font that comes while the widths change.
cat > "$work/font.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>inline-cuts-font</title>
<style>
@font-face { font-family: Declared; src: url(mono.ttf); }
body { margin: 0; font: 16px/20px sans-serif; }
.row { display: flex; }
.col { display: flex; flex-direction: column; flex: auto; }
#a { font-family: Declared, serif; }
</style>
<div class="row"><div class="col" id="col">
<div id="a">iiiiiiiiii iiiiiiiiii iiiiiiiiii iiiiiiiiii wwwwwwwwww mmmmmmmmmm</div>
<div id="b">Fallback then loaded: <span>a span</span> and more words to wrap across the lines.</div>
</div></div>
<script>
onload = function () {
	const face = new FontFace('Late', 'url(mono.ttf)');
	document.fonts.add(face);
	const col = document.getElementById('col');
	const read = () => [a, b].map(e => Math.round(e.getBoundingClientRect().height)).join(',');
	const first = read();
	face.load().then(function () {
		b.style.fontFamily = 'Late, serif';
		col.style.width = '150px';
		const second = read();
		col.style.width = '';
		console.log('FONT ' + first + ' ' + second + ' ' + read());
	});
};
</script>
PAGE

# Page 5: a script changes the text, a class and the width, and reads the rectangles three times.
cat > "$work/script.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>inline-cuts-script</title>
<style>
body { margin: 0; font: 16px/20px monospace; }
.row { display: flex; }
.col { display: flex; flex-direction: column; flex: auto; }
.tall { border: 1px solid blue; padding: 5% 4px; }
.wide { letter-spacing: 3px; }
</style>
<div class="row" id="row"><div class="col">
<div id="d1">Alpha <span id="s1" class="tall">beta gamma</span> delta epsilon zeta eta theta iota kappa lambda mu nu xi.</div>
<div id="d2" style="word-break:break-all">omicronpirhosigmatauupsilonphichipsiomega_omicronpirhosigmatauupsilonphichipsiomega</div>
<div id="d3" style="white-space:pre-wrap">tab	and	spaces   here   and   more   to   make   it   wrap</div>
</div></div>
<script>
const rects = () => [d1, s1, d2, d3].map(e => {
	const r = e.getBoundingClientRect();
	return [r.x, r.y, r.width, r.height].map(v => v.toFixed(2)).join('/');
}).join(' ');
onload = function () {
	console.log('R1 ' + rects());
	d1.firstChild.data = 'Alpha changed text that is longer than before ';
	s1.textContent = 'gamma beta and some more words that wrap';
	console.log('R2 ' + rects());
	d2.className = 'wide';
	row.style.width = '333px';
	console.log('R3 ' + rects());
};
</script>
PAGE

# The browser's run of one page: $1 the mode, $2 the page, the rest options.
run() {
	mode=$1
	page=$2
	shift 2
	BROWSER_LAYOUT_CUTS=$mode timeout 60 "$browser" --settle-ms=350 --width=420 --height=600 "$@" "$work/$page.html"
}

# 1. How often the text is cut in the column of paragraphs, and whether the words are used again.
run "" count --run --stats > "$work/count.out" 2>&1 || fail "count page exit"
made=$(grep -o 'layout\.cuts\.made\.count=[0-9]*' "$work/count.out" | tail -n 1 | cut -d= -f2)
used=$(grep -o 'layout\.cuts\.used\.count=[0-9]*' "$work/count.out" | tail -n 1 | cut -d= -f2)
made=${made:-0}
used=${used:-0}
echo "cuts: $made made, $used used, for 50 paragraphs"
[ "$made" -gt 0 ] && [ "$made" -le 60 ] || fail "count: $made cuts for 50 paragraphs (more than 60)"
[ "$used" -gt 0 ] || fail "count: no words used again"
run off count --run --stats > "$work/count.off" 2>&1 || fail "count page exit (off)"
off_used=$(grep -o 'layout\.cuts\.used\.count=[0-9]*' "$work/count.off" | tail -n 1 | cut -d= -f2)
[ "${off_used:-0}" -eq 0 ] || fail "count: words used again with the kept words off"

# 2. The pages lay out the same with the kept words off, on, and checked.
for page in count text shapes font script; do
	for mode in off "" verify; do
		name=${mode:-on}
		run "$mode" "$page" --dump=layout > "$work/$page.dump.$name" 2> "$work/$page.err.$name" || fail "$page dump $name exit $?"
		run "$mode" "$page" --run > "$work/$page.run.$name" 2>&1 || fail "$page run $name exit $?"
		grep -h -E '^(R[123]|FONT) |layout-cuts:' "$work/$page.run.$name" > "$work/$page.said.$name"
		grep -q 'layout-cuts:' "$work/$page.err.$name" "$work/$page.run.$name" && fail "$page: $name stopped at a difference"
	done
	for name in on verify; do
		diff -u "$work/$page.dump.off" "$work/$page.dump.$name" > "$work/$page.diff.$name" || fail "$page dump differs ($name)"
		diff -u "$work/$page.said.off" "$work/$page.said.$name" > "$work/$page.said.diff.$name" || fail "$page script output differs ($name)"
	done
done
grep -q '^R3 ' "$work/script.said.off" || fail "script page did not run to its end"
grep -q '^FONT ' "$work/font.said.off" || fail "font page did not run to its end"

# The text page really has words used again.
run "" text --run --stats > "$work/text.stats" 2>&1 || fail "text page stats exit"
text_used=$(grep -o 'layout\.cuts\.used\.count=[0-9]*' "$work/text.stats" | tail -n 1 | cut -d= -f2)
[ "${text_used:-0}" -gt 0 ] || fail "text page: no words used again"

# 3. The same with the items laid out on several threads, every group forked.
for page in count text shapes script; do
	for parallel in verify shuffle; do
		for mode in "" verify; do
			name=$parallel-${mode:-on}
			BROWSER_LAYOUT_PARALLEL=$parallel BROWSER_LAYOUT_GRAIN=0 run "$mode" "$page" --threads --dump=layout \
			    > "$work/$page.dump.$name" 2> "$work/$page.err.$name" || fail "$page dump $name exit $?"
			grep -q -E 'layout-cuts:|layout-fork:' "$work/$page.err.$name" && fail "$page: $name stopped at a difference"

			# With threads the dump goes on with the details of the tree, which the plain one has not.
			sed -i '/^deep memo_on/,$d' "$work/$page.dump.$name"
			diff -u "$work/$page.dump.off" "$work/$page.dump.$name" > "$work/$page.diff.$name" || fail "$page dump differs ($name)"
		done
	done
done

if [ "$failed" -ne 0 ]; then
	echo "browser-inline-cuts-host-test: FAIL"
	exit 1
fi
echo "browser-inline-cuts-host-test: PASS"
