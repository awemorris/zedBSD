#!/bin/sh
# Checks the natural width of a text field and of a textarea by the average
# character width of their font: the average is rounded to whole pixels only
# when that makes it wider, so a field of 20 characters of 9.23 pixels is not
# as narrow as 20 times 9.  The widths wanted are the ones Chromium gives with
# the same font files.
# Last line: browser-control-character-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-character-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-character-width}
name=browser-control-character-width-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The fonts of the tree, so that the host's own do not matter.
cp userland/desktop/fonts/noto-sans/NotoSans-Regular.ttf "$work/noto.ttf" || exit 1
cp userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf "$work/gothic.ttf" || exit 1
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf "$work/mono.ttf" || exit 1

cat > "$work/page.html" <<'HTML'
<!doctype html><meta charset=utf-8>
<input id=i><input id=s size=10><textarea id=t></textarea><textarea id=c cols=10 rows=3></textarea><input id=n type=number min=0 max=100>
<script>
var cases = [['noto', 11], ['noto', 13], ['noto', 16], ['noto', 20], ['gothic', 14.8], ['gothic', 16], ['mono', 12], ['mono', 13]];
['noto', 'gothic', 'mono'].forEach(function (family) {
	document.fonts.add(new FontFace(family, 'url(' + family + '.ttf)'));
});
Promise.all(Array.from(document.fonts).map(function (font) { return font.load(); })).then(function () {
	cases.forEach(function (one) {
		var widths = ['i', 's', 't', 'c', 'n'].map(function (id) {
			var control = document.getElementById(id);
			control.style.fontFamily = one[0];
			control.style.fontSize = one[1] + 'px';
			return control.offsetWidth;
		});
		console.log('AT ' + one.join(' ') + ' ' + widths.join(' '));
	});
});
</script>
HTML
timeout 60 "$browser" --run --settle-ms=600 --width=800 --height=600 "$work/page.html" 2>&1 | sed -n 's/.*AT /AT /p' > "$work/said"
cat > "$work/wanted" <<'WANTED'
AT noto 11 167 104 148 85 74
AT noto 13 204 124 181 101 83
AT noto 16 239 147 206 114 97
AT noto 20 304 184 261 141 115
AT gothic 14.8 169 95 169 95 58
AT gothic 16 181 101 181 101 60
AT mono 12 175 103 165 93 68
AT mono 13 193 113 181 101 72
WANTED
if diff "$work/wanted" "$work/said"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
