#!/bin/sh
# Checks how a marquee moves: its speed, way and ends by its attributes, its
# rounds, start() and stop(), and that its motion is no scroll of the page's.
# Last line: browser-marquee-motion-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-marquee-motion-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-marquee-motion}
name=browser-marquee-motion-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { margin: 0; } marquee { display: block; width: 400px; height: 40px; line-height: 20px; } span { display: inline-block; width: 100px; height: 20px; } .long { width: 1000px; }</style>
<body><div id="place"></div><div id="host"></div>
<script>
// The attributes, the speed (pixels a second, positive to the right or down) while it moves, and the places it stays between.
const moving = [
  ["", -70.6, -100, 400], ["direction=right", 70.6, -100, 400], ["direction=RIGHT scrollamount=12", 141.2, -100, 400], ["direction=up", -70.6, -20, 40], ["direction=down", 70.6, -20, 40],
  ["behavior=alternate", -70.6, 0, 300], ["behavior=alternate direction=right", 70.6, 0, 300], ["behavior=alternate class=l", -70.6, -600, 0], ["behavior=slide", -70.6, 0, 400],
  ["scrolldelay=10", -70.6, -100, 400], ["scrolldelay=30 truespeed", -200, -100, 400], ["scrolldelay=170", -35.3, -100, 400], ["scrollamount=x", -70.6, -100, 400], ["loop=2", -70.6, -100, 400]
];
// The attributes, and the place it has come to at the end of its rounds.
const ended = [
  ["scrollamount=200 loop=1", -100], ["scrollamount=200 loop=1 direction=right", 400], ["scrollamount=200 behavior=slide", 0], ["scrollamount=200 behavior=slide direction=right", 300],
  ["scrollamount=200 behavior=alternate loop=1", 0], ["scrollamount=200 behavior=alternate loop=2", 300], ["scrollamount=0", 0], ["scrollamount=200 behavior=slide direction=up", 0]
];
const make = (attributes) => `<marquee ${attributes.replace("class=l", "")}><span ${attributes.includes("class=l") ? "class=long" : ""}></span></marquee>`;
const at = (marquee) => {
  const box = marquee.getBoundingClientRect(), inside = marquee.firstChild.getBoundingClientRect();
  return /up|down/.test(marquee.direction) ? inside.y - box.y : inside.x - box.x;
};
const check = (name, right, got) => { if (!right) console.log("WRONG", name, got); };
let scrolls = 0;
addEventListener("scroll", () => scrolls++, true);

// Made by a script, and one in a shadow tree.
place.innerHTML = moving.concat(ended).map((one) => make(one[0])).join("");
host.attachShadow({ mode: "open" }).innerHTML = "<style>span { display: inline-block; width: 100px; }</style>" + make("");
const marquees = [...place.children], shaded = host.shadowRoot.lastChild;
const first = [], times = [];
let held;
const wait = (time, then) => setTimeout(() => requestAnimationFrame(then), time);
wait(100, (now) => {
  marquees.forEach((marquee, index) => { first[index] = at(marquee); });
  times[0] = now;
  held = at(shaded);
  wait(200, (now) => {
    moving.forEach(([attributes, speed, low, high], index) => {
      const place = at(marquees[index]), want = speed * (now - times[0]) / 1000;
      check(attributes, Math.abs(place - first[index] - want) < 2 + Math.abs(want) / 10, `${first[index]} ${place} ${want}`);
      check(attributes + " place", place >= low - 1 && place <= high + 1, place);
    });
    check("in the shadow", at(shaded) < held - 5, at(shaded));
    check("scrollLeft", marquees[0].scrollLeft === 0, marquees[0].scrollLeft);
    marquees[0].stop();
    held = at(marquees[0]);
    wait(300, () => {
      check("stopped", at(marquees[0]) === held, `${held} ${at(marquees[0])}`);
      marquees[0].start();
      wait(100, () => {
        const way = held - at(marquees[0]);
        check("goes on", way > 3 && way < 20, way);
        ended.forEach(([attributes, want], index) => check(attributes, Math.abs(at(marquees[moving.length + index]) - want) < 0.1, at(marquees[moving.length + index])));
        check("no scroll event", scrolls === 0, scrolls);
        console.log("DONE");
      });
    });
  });
});
</script>
HTML

failed=0
for mode in "" "--threads"; do
	timeout 60 "$browser" --run $mode --width=800 --height=1200 --settle-ms=3000 "$work/page.html" > "$work/out.txt" 2>&1
	grep -q "DONE" "$work/out.txt" || { echo "no answer $mode"; failed=1; }
	grep "WRONG" "$work/out.txt" && failed=1
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
