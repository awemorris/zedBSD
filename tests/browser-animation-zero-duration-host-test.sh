#!/bin/sh
# Checks the progress, the iteration and the value shown of an animation of no
# duration, which is over at its start: those its iterations, direction and fill
# end with, for a CSS animation and a script's.
# Last line: browser-animation-zero-duration-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-animation-zero-duration-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-animation-zero-duration}
name=browser-animation-zero-duration-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>@keyframes k { from { opacity: 0 } to { opacity: .5 } } div { width: 10px }</style><body><script>
// How each animation is given, and its progress, its iteration and the opacity once it is over (or still before its start).
const cases = [
  ["0s linear forwards", "1 0 0.5"], ["0s linear 5s both", "0 0 0"], ["0s linear 3 forwards alternate", "1 2 0.5"],
  ["0s linear 2 forwards alternate", "0 1 0"], ["0s linear infinite forwards", "1 Infinity 0.5"],
  ["0s linear forwards reverse", "0 0 0"], ["0s linear 0 forwards", "0 0 0"], ["0s linear 2.5 forwards", "0.5 2 0.25"],
  [{ duration: 0, fill: "forwards" }, "1 0 0.5"], [{ duration: 0 }, "null null 1"], [{ fill: "both", delay: 5000 }, "0 0 0"],
  [{ iterations: 2, fill: "forwards", direction: "alternate" }, "0 1 0"], [{ iterations: 2.5, fill: "both" }, "0.5 2 0.25"],
  [{ duration: 50, iterations: 2.5, fill: "forwards" }, "0.5 2 0.25"]
];
const made = cases.map(([given, want]) => {
  const box = document.body.appendChild(document.createElement("div"));
  if (typeof given === "string") box.style.animation = "k " + given;
  else box.animate([{ opacity: 0 }, { opacity: .5 }], given);
  return [given, want, box, box.getAnimations()[0]];
});
const instant = document.body.appendChild(document.createElement("div")).animate([{ opacity: 0 }, { opacity: 1 }], 0);
if (instant.effect.getComputedTiming().progress !== null)
  console.log("WRONG instant");
setTimeout(() => {
  for (const [given, want, box, animation] of made) {
    if (!animation) { if (want !== "null null 1") console.log("WRONG none", JSON.stringify(given)); continue; }
    const timing = animation.effect.getComputedTiming();
    const got = [timing.progress, timing.currentIteration, getComputedStyle(box).opacity].map(String).join(" ");
    if (got !== want)
      console.log("WRONG", JSON.stringify(given), got);
  }
  console.log("DONE");
}, 400);
</script>
HTML

# The page says what is not as wanted.
timeout 60 "$browser" --run --settle-ms=1000 "file://$work/page.html" > "$work/log" 2>&1
grep "WRONG" "$work/log"
if grep -q "DONE" "$work/log" && ! grep -q "WRONG" "$work/log"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
