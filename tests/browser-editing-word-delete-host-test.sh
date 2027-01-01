#!/bin/sh
# Checks Control+Backspace and Control+Delete in a contenteditable: a word
# goes, at the same word bounds as in a text control (the white space first,
# an apostrophe, a decimal point and a joiner inside a word, each script of
# Japanese a word of its own), a line's join alone at a line's edge, the selection when
# there is one, and nothing with Shift or past the host's ends, where only an
# empty item or a host's one empty block goes.  A word stops
# at what is no text (a picture, a field, what is not edited, a br) and at a
# block's edge; white space alone that runs into a picture, a field or what is
# not edited takes it, and before a kept line break it stops.  A word that
# touches a thing not edited takes it too, in both directions; a picture or a
# field it does not.  The page hears input with its inputType.
# Last line: browser-editing-word-delete-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-word-delete-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-editing-word-delete}
name=browser-editing-word-delete-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The host's lines, joined by "|" and with a no-break space read as a space (for a begin whose name starts with
# "markup-", the host's markup as it is), then the inputType the key made.
cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>editing word delete</title>
<div id="h" contenteditable></div>
<script>
var h = document.getElementById('h'), sel = getSelection(), type = 'none';
var contents = {
	'end': ['<div>alpha beta, gamma.</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'lines': ['<div>one two</div><div>three four</div>', function () { sel.collapse(h.lastChild.firstChild, 0); }],
	'joined': ['<div>one two</div><div>three four</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'inline': ['<div>al<b>pha</b> beta</div>', function () { var t = h.firstChild.lastChild; sel.collapse(t, t.length); }],
	'japanese': ['<div>&#x65E5;&#x672C;&#x8A9E;&#x306E;&#x30C6;&#x30AD;&#x30B9;&#x30C8;&#x3067;&#x3059;</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'number': ['<div>x 3.14 don\'t</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'joiner': ['<div>baz foo&#x200C;bar&#x200D;foo</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'joiner-forward': ['<div>foo&#x200C;bar&#x200D;foo baz</div>', at(0, 0, 0)],
	'selection': ['<div>alpha beta</div>', function () { var t = h.firstChild.firstChild; sel.setBaseAndExtent(t, 1, t, 4); }],
	'start': ['<div>alpha</div>', function () { sel.collapse(h.firstChild.firstChild, 0); }],
	'finish': ['<div>alpha</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'shift': ['<div>alpha beta</div>', function () { var t = h.firstChild.firstChild; sel.collapse(t, t.length); }],
	'markup-empty': ['<h1>one two</h1>', at(0, 0, 7)],
	'markup-item': ['<ul><li>a</li><li><br></li></ul>', function () { sel.collapse(h.firstChild.lastChild, 0); }],
	'markup-img': ['<div>foo<img width="9" height="9">bar</div>', at(0, 2, 3)],
	'markup-input': ['<div>foo<input size="3">bar</div>', at(0, 2, 3)],
	'markup-img-forward': ['<div>foo<img width="9" height="9">bar</div>', at(0, 0, 0)],
	'markup-img-space': ['<div>hello <img width="9" height="9">&nbsp;</div>', at(0, 2, 1)],
	'markup-chip-space': ['<div>hello <span contenteditable="false">@john</span>&nbsp;</div>', at(0, 2, 1)],
	'markup-chip-word': ['<div>hello <span contenteditable="false">@john</span> bar</div>', at(0, 2, 4)],
	'markup-chip-forward': ['<div>foo <span contenteditable="false">@john</span> bar baz</div>', at(0, 0, 3)],
	'markup-rule': ['<div>foo</div><hr><div>&nbsp;bar</div>', at(2, 0, 1)],
	'markup-fixed-block': ['<div>foo</div><div contenteditable="false">RO</div><div>&nbsp;bar</div>', at(2, 0, 1)],
	'markup-block-forward': ['<div>foo&nbsp;</div><div>bar</div>', at(0, 0, 3)],
	'markup-br-forward': ['<div>foo&nbsp;<br>bar baz</div>', at(0, 0, 3)],
	'markup-br-backward': ['<div>foo bar<br>&nbsp;baz</div>', at(0, 2, 1)],
	'markup-pre-forward': ['<pre>foo   \nbar baz</pre>', at(0, 0, 3)],
	'markup-pre-blank': ['<pre>foo  \n\n\nbar</pre>', at(0, 0, 3)],
	'markup-prewrap': ['<div style="white-space:pre-wrap">foo   \nbar baz</div>', at(0, 0, 3)],
	'markup-chip-touch': ['<div>hello<span contenteditable="false">@john</span>bar</div>', at(0, 2, 3)],
	'markup-chip-touch-forward': ['<div>bar<span contenteditable="false">@john</span>hello</div>', at(0, 0, 0)],
	'markup-chip-next-forward': ['<div>hello<span contenteditable="false">@john</span>bar</div>', at(0, 0, 5)],
	'markup-chip-touch-middle': ['<div>bar<span contenteditable="false">@john</span>hello</div>', at(0, 0, 1)],
	'markup-chip-touch-inline': ['<div>hello<span contenteditable="false">@john</span><b>ba</b>r</div>', at(0, 3, 1)],
	'markup-chip-apart': ['<div>hello<span contenteditable="false">@john</span>foo bar</div>', at(0, 2, 7)],
	'markup-chip-punctuation': ['<div>hello<span contenteditable="false">@john</span>...</div>', at(0, 2, 3)],
	'markup-img-next-forward': ['<div>hello<img width="9" height="9">bar</div>', at(0, 0, 5)],
	'markup-input-next-forward': ['<div>hello<input size="3">bar</div>', at(0, 0, 5)],
	'markup-input-forward': ['<div>bar<input size="3">hello</div>', at(0, 0, 0)]
};
// The caret at an offset of a child of a child of the host.
function at(block, child, offset) {
	return function () { sel.collapse(h.childNodes[block].childNodes[child], offset); };
}
var begin = contents[location.search.slice(1)];
h.innerHTML = begin[0];
h.focus();
begin[1]();
function text() {
	if (location.search.indexOf('markup-') === 1)
		return h.innerHTML.replace(/\n/g, '\\n');
	return Array.prototype.map.call(h.childNodes, function (n) { return n.textContent; }).join('|').replace(/\u00a0/g, ' ');
}
h.addEventListener('input', function (e) { type = e.inputType; });
addEventListener('keydown', function (e) {
	type = 'none';
	setTimeout(function () {
		console.log((e.ctrlKey ? 'ctrl+' : '') + (e.shiftKey ? 'shift+' : '') + e.key + ' [' + text() + '] ' + type);
	}, 0);
});
</script>
HTML

cat > "$work/end.expected" <<'TEXT'
ctrl+Backspace [alpha beta, gamma] deleteWordBackward
ctrl+Backspace [alpha beta, ] deleteWordBackward
ctrl+Backspace [alpha beta] deleteWordBackward
ctrl+Home [alpha beta] none
ctrl+Delete [ beta] deleteWordForward
ctrl+Delete [] deleteWordForward
TEXT
cat > "$work/lines.expected" <<'TEXT'
ctrl+Backspace [one twothree four] deleteWordBackward
ctrl+Backspace [one three four] deleteWordBackward
TEXT
cat > "$work/joined.expected" <<'TEXT'
ctrl+Delete [one twothree four] deleteWordForward
ctrl+Delete [one two four] deleteWordForward
TEXT
cat > "$work/inline.expected" <<'TEXT'
ctrl+Backspace [alpha ] deleteWordBackward
ctrl+Backspace [] deleteWordBackward
TEXT
cat > "$work/japanese.expected" <<'TEXT'
ctrl+Backspace [日本語のテキスト] deleteWordBackward
ctrl+Backspace [日本語の] deleteWordBackward
ctrl+Backspace [日本語] deleteWordBackward
ctrl+Backspace [] deleteWordBackward
TEXT
cat > "$work/number.expected" <<'TEXT'
ctrl+Backspace [x 3.14 ] deleteWordBackward
ctrl+Backspace [x ] deleteWordBackward
TEXT
cat > "$work/joiner.expected" <<'TEXT'
ctrl+Backspace [baz ] deleteWordBackward
ctrl+Backspace [] deleteWordBackward
TEXT
cat > "$work/joiner-forward.expected" <<'TEXT'
ctrl+Delete [ baz] deleteWordForward
ctrl+Delete [] deleteWordForward
TEXT
cat > "$work/selection.expected" <<'TEXT'
ctrl+Backspace [aa beta] deleteWordBackward
TEXT
cat > "$work/start.expected" <<'TEXT'
ctrl+Backspace [alpha] none
TEXT
cat > "$work/finish.expected" <<'TEXT'
ctrl+Delete [alpha] none
TEXT
cat > "$work/shift.expected" <<'TEXT'
ctrl+shift+Backspace [alpha beta] none
ctrl+shift+Delete [alpha beta] none
TEXT

cat > "$work/markup-empty.expected" <<'TEXT'
ctrl+Backspace [<h1>one&nbsp;</h1>] deleteWordBackward
ctrl+Backspace [<h1><br></h1>] deleteWordBackward
ctrl+Backspace [] deleteWordBackward
TEXT
cat > "$work/markup-item.expected" <<'TEXT'
ctrl+Backspace [<ul><li>a</li></ul>] deleteWordBackward
TEXT
cat > "$work/markup-img.expected" <<'TEXT'
ctrl+Backspace [<div>foo<img width="9" height="9"></div>] deleteWordBackward
TEXT
cat > "$work/markup-input.expected" <<'TEXT'
ctrl+Backspace [<div>foo<input size="3"></div>] deleteWordBackward
TEXT
cat > "$work/markup-img-forward.expected" <<'TEXT'
ctrl+Delete [<div><img width="9" height="9">bar</div>] deleteWordForward
TEXT
cat > "$work/markup-img-space.expected" <<'TEXT'
ctrl+Backspace [<div>hello&nbsp;</div>] deleteWordBackward
TEXT
cat > "$work/markup-chip-space.expected" <<'TEXT'
ctrl+Backspace [<div>hello&nbsp;</div>] deleteWordBackward
TEXT
cat > "$work/markup-chip-word.expected" <<'TEXT'
ctrl+Backspace [<div>hello <span contenteditable="false">@john</span>&nbsp;</div>] deleteWordBackward
TEXT
cat > "$work/markup-chip-forward.expected" <<'TEXT'
ctrl+Delete [<div>foo bar baz</div>] deleteWordForward
TEXT
cat > "$work/markup-rule.expected" <<'TEXT'
ctrl+Backspace [<div>foo</div><hr><div>bar</div>] deleteWordBackward
TEXT
cat > "$work/markup-fixed-block.expected" <<'TEXT'
ctrl+Backspace [<div>foo</div><div contenteditable="false">RO</div><div>bar</div>] deleteWordBackward
TEXT
cat > "$work/markup-block-forward.expected" <<'TEXT'
ctrl+Delete [<div>foo</div><div>bar</div>] deleteWordForward
TEXT
cat > "$work/markup-br-forward.expected" <<'TEXT'
ctrl+Delete [<div>foo<br>bar baz</div>] deleteWordForward
TEXT
cat > "$work/markup-br-backward.expected" <<'TEXT'
ctrl+Backspace [<div>foo barbaz</div>] deleteWordBackward
TEXT
cat > "$work/markup-pre-forward.expected" <<'TEXT'
ctrl+Delete [<pre>foo\nbar baz</pre>] deleteWordForward
TEXT
cat > "$work/markup-pre-blank.expected" <<'TEXT'
ctrl+Delete [<pre>foo\n\n\nbar</pre>] deleteWordForward
TEXT
cat > "$work/markup-prewrap.expected" <<'TEXT'
ctrl+Delete [<div style="white-space:pre-wrap">foo\nbar baz</div>] deleteWordForward
TEXT

cat > "$work/markup-chip-touch.expected" <<'TEXT'
ctrl+Backspace [<div>hello</div>] deleteWordBackward
TEXT
cat > "$work/markup-chip-touch-forward.expected" <<'TEXT'
ctrl+Delete [<div>hello</div>] deleteWordForward
TEXT
cat > "$work/markup-chip-next-forward.expected" <<'TEXT'
ctrl+Delete [<div>hellobar</div>] deleteWordForward
TEXT
cat > "$work/markup-chip-touch-middle.expected" <<'TEXT'
ctrl+Delete [<div>bhello</div>] deleteWordForward
TEXT
cat > "$work/markup-chip-touch-inline.expected" <<'TEXT'
ctrl+Backspace [<div>hello</div>] deleteWordBackward
TEXT
cat > "$work/markup-chip-apart.expected" <<'TEXT'
ctrl+Backspace [<div>hello<span contenteditable="false">@john</span>foo&nbsp;</div>] deleteWordBackward
TEXT
cat > "$work/markup-chip-punctuation.expected" <<'TEXT'
ctrl+Backspace [<div>hello<span contenteditable="false">@john</span></div>] deleteWordBackward
TEXT
cat > "$work/markup-img-next-forward.expected" <<'TEXT'
ctrl+Delete [<div>hellobar</div>] deleteWordForward
TEXT
cat > "$work/markup-input-next-forward.expected" <<'TEXT'
ctrl+Delete [<div>hellobar</div>] deleteWordForward
TEXT
cat > "$work/markup-input-forward.expected" <<'TEXT'
ctrl+Delete [<div><input size="3">hello</div>] deleteWordForward
TEXT

# Runs the page from each of its begins with the keys its expected lines name, and compares.
failed=0
for label in end lines joined inline japanese number joiner joiner-forward selection start finish shift markup-empty markup-item markup-img markup-input markup-img-forward \
	markup-img-space markup-chip-space markup-chip-word markup-chip-forward markup-rule markup-fixed-block markup-block-forward \
	markup-br-forward markup-br-backward markup-pre-forward markup-pre-blank markup-prewrap markup-chip-touch \
	markup-chip-touch-forward markup-chip-next-forward markup-chip-touch-middle markup-chip-touch-inline markup-chip-apart \
	markup-chip-punctuation markup-img-next-forward markup-input-next-forward markup-input-forward; do
	keys=$(sed 's/ .*//' "$work/$label.expected" | paste -sd , -)
	timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=360 --key="$keys" "$work/test.html?$label" > "$work/$label.out" 2>&1 ||
		{ echo "FAIL $label (exit)"; failed=1; }
	if diff "$work/$label.expected" "$work/$label.out"; then echo "PASS $label"; else echo "FAIL $label"; failed=1; fi
done

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
