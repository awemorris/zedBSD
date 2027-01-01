#!/bin/sh
# Checks that an element as deep as the HTML parser makes one (512 levels) is
# laid out, painted, hit and scrolled as a shallow one, for the kinds of boxes
# that nest, and that a tree deeper than any the parser makes does not stop
# the browser.
# Last line: browser-deep-boxes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-deep-boxes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-deep-boxes}
name=browser-deep-boxes-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A box of 30 by 20 pixels in 508 levels of each kind: its size and what is found at its middle.
cat > "$work/kinds.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>body{margin:0}table{border-spacing:0}td{padding:0}</style>
<div id=host></div>
<script>
var kinds = {
	block: ['<div>', '</div>', 508],
	inline: ['<span>', '</span>', 508],
	inlineBlock: ['<div style="display:inline-block">', '</div>', 508],
	float: ['<div style="float:left">', '</div>', 508],
	flex: ['<div style="display:flex">', '</div>', 508],
	grid: ['<div style="display:grid">', '</div>', 508],
	table: ['<table><tr><td>', '</td></tr></table>', 125],
	position: ['<div style="position:relative;z-index:1">', '</div>', 508],
	scroll: ['<div style="overflow:auto">', '</div>', 508],
	transform: ['<div style="transform:translate(0)">', '</div>', 508]
};
Object.keys(kinds).forEach(function (kind) {
	var one = kinds[kind];
	document.getElementById('host').innerHTML = one[0].repeat(one[2]) +
	    '<b id=x style="display:inline-block;width:30px;height:20px">x</b>' + one[1].repeat(one[2]);
	var box = document.getElementById('x');
	var place = box.getBoundingClientRect();
	var hit = document.elementFromPoint(place.x + 15, place.y + 10);
	console.log('AT ' + kind + ' ' + place.width + ' ' + place.height + ' ' + (hit ? hit.id : 'none'));
});
</script>
HTML

# A scroll container, a sticky box and a relatively placed block 400 levels down; then trees made by script past the limit.
cat > "$work/parts.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>body{margin:0}p{margin:0}</style>
<div id=host></div>
<script>
function deep(levels) {
	var host = document.getElementById('host');
	host.textContent = '';
	for (var index = 0; index < levels; index++)
		host = host.appendChild(document.createElement('div'));
	return host;
}
function edge(id) { return Math.round(document.getElementById(id).getBoundingClientRect().top); }
onload = function () {
	deep(400).innerHTML = '<div id=s style="height:50px;width:100px;overflow:auto"><div id=k style="position:sticky;top:0;height:10px">k</div>' +
	    '<div id=l style="height:300px">l</div></div><div style="position:relative;top:7px"><div><p id=q>q</p></div></div>';
	document.getElementById('s').scrollTop = 100;
	requestAnimationFrame(function () { requestAnimationFrame(function () {
		console.log('AT scroll ' + document.getElementById('s').scrollTop + ' ' + edge('k') + ' ' + edge('l') + ' ' + edge('q'));
		[500, 1000, 3000].forEach(function (levels) {
			deep(levels).textContent = 'x';
			var high = document.getElementById('host').offsetHeight;
			console.log('AT made ' + levels + ' ' + (levels > 512 || high > 0));
		});
		document.getElementById('host').textContent = 'end';
		console.log('AT end ' + (document.getElementById('host').offsetHeight > 0));
	}); });
};
</script>
HTML

: > "$work/said"
for page in kinds parts; do
	timeout 90 "$browser" --run --async --settle-ms=2000 --width=800 --height=600 "$work/$page.html" > "$work/$page.log" 2>&1
	echo "$page rc $?" >> "$work/said"
	sed -n 's/.*AT /AT /p' "$work/$page.log" >> "$work/said"
done
cat > "$work/wanted" <<'WANTED'
kinds rc 0
AT block 30 20 x
AT inline 30 20 x
AT inlineBlock 30 20 x
AT float 30 20 x
AT flex 30 20 x
AT grid 30 20 x
AT table 30 20 x
AT position 30 20 x
AT scroll 30 20 x
AT transform 30 20 x
parts rc 0
AT scroll 100 0 -90 57
AT made 500 true
AT made 1000 true
AT made 3000 true
AT end true
WANTED
if diff "$work/wanted" "$work/said"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
