#!/bin/sh
# Checks the scroll bar of a list box under the pointer: a press on an arrow scrolls by a row, one on the
# track by as much as the box shows, the thumb follows a drag (outside the box too), a list that fits does
# not move, and nothing is chosen: scroll is told, input and change are not.
# Last line: browser-list-box-bar-drag-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-box-bar-drag-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-list-box-bar-drag-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-box-bar-drag}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

# A list of rows of 17 pixels in a box 200 tall and 60 wide, its bar at x 45 to 60; the page says where it stands at each release.
for rows in 60 20 3; do
	cat > "$work/rows$rows.html" <<HTML
<!DOCTYPE html><meta charset="utf-8">
<style>body { margin: 0 } select { position: absolute; top: 0; left: 0; box-sizing: border-box; width: 60px; height: 200px; margin: 0; padding: 0; border: 0 }</style>
<select size="3" id="s"></select>
<script>
const list = document.getElementById("s");
list.innerHTML = '<option style="height:17px;min-height:0;padding:0">x</option>'.repeat($rows);
let scrolls = 0, chosen = 0;
list.addEventListener("scroll", () => scrolls++);
list.addEventListener("input", () => chosen++);
list.addEventListener("change", () => chosen++);
onmouseup = () => setTimeout(() => console.log("AT " + list.scrollTop + " chosen=" + chosen + " index=" + list.selectedIndex + " scrolled=" + (scrolls > 0)), 30);
</script>
HTML
done

failed=0
# Carries out the steps on the list of a number of rows and compares the page's last line.
check() {
	rows=$1
	steps=$2
	want=$3
	got=$(timeout 30 "$browser" --run --settle-ms=1000 --width=400 --height=260 --steps="$steps" "file://$work/rows$rows.html" 2>&1 | grep "^AT " | tail -1)
	if [ "$got" != "$want" ]; then
		echo "FAIL rows=$rows $steps: $got, not $want"
		failed=1
	fi
}
check 60 'down:52,194;up:52,194' 'AT 17 chosen=0 index=-1 scrolled=true'
check 60 'down:52,194;up:52,194;down:52,194;up:52,194;down:52,7;up:52,7' 'AT 17 chosen=0 index=-1 scrolled=true'
check 60 'down:52,150;up:52,150' 'AT 200 chosen=0 index=-1 scrolled=true'
check 60 'down:52,150;up:52,150;down:52,19;up:52,19' 'AT 0 chosen=0 index=-1 scrolled=true'
check 60 'down:52,30;move:52,200;up:52,200' 'AT 820 chosen=0 index=-1 scrolled=true'
check 60 'down:52,30;move:300,230;up:300,230' 'AT 820 chosen=0 index=-1 scrolled=true'
check 20 'down:52,50;move:52,190;up:52,190' 'AT 140 chosen=0 index=-1 scrolled=true'
check 20 'down:52,50;move:52,84;up:52,84' 'AT 70 chosen=0 index=-1 scrolled=true'
check 3 'down:52,194;up:52,194;down:52,100;up:52,100' 'AT 0 chosen=0 index=-1 scrolled=false'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
