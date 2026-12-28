#!/bin/sh
# Checks that a layout holds the style engine it was made with for as long as
# the layout is kept, and no longer: counts the frames' engines made and
# released (--stats).
# Last line: browser-layout-style-engine-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-style-engine-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-layout-style-engine.XXXXXX")}
name=browser-layout-style-engine-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
failures=0

# One layout of a frame, then a change that has its styles computed by another engine, without another layout.
# Both documents show text, and the change comes after their first contentful paint: a document that waits for that
# paint is laid out again.
cat > "$work/kept.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><p>text</p>
<iframe id=f srcdoc='<!DOCTYPE html><style id=s>p{color:red}</style><p id=p>text</p>'></iframe>
<script>
onload = function() {
	var d = f.contentDocument, w = f.contentWindow;
	var p = d.getElementById("p");
	p.offsetWidth;
	setTimeout(function() {
		d.getElementById("s").textContent = "p{color:blue}";
		console.log("ENGINE color " + w.getComputedStyle(p).color);
	}, 100);
};
</script>
HTML

# Many changes of the styles with a layout after each: the engines no layout holds any more are released.
cat > "$work/rounds.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<iframe id=f srcdoc='<!DOCTYPE html><style id=s>p{color:red}</style><p id=p>text</p>'></iframe>
<script>
onload = function() {
	var d = f.contentDocument, w = f.contentWindow;
	var p = d.getElementById("p");
	for (var i = 1; i <= 40; i++) {
		d.getElementById("s").textContent = "p{color:rgb(" + i + ",0,0);width:" + (100 + i) + "px}";
		p.offsetWidth;
		d.elementFromPoint(20, 20);
		w.getComputedStyle(p).width;
	}
	console.log("ENGINE width " + p.offsetWidth);
};
</script>
HTML

# Prints a counter of the final STATS line of a log (0: the line leaves a counter of zero out).
counter() {
	value=$(grep '^ZBROWSER STATS final ' "$1" | tr ' ' '\n' | sed -n "s/^$2=//p" | tail -1)
	echo "${value:-0}"
}

# Runs a counting page; the log is left in the work directory.
count_page() {
	(cd "$work" && timeout 60 "$browser" --run --stats --settle-ms=500 "$work/$1.html" >"$work/$1.log" 2>&1)
}

# The engine the kept layout was made with stays beside the one the window has now.
if count_page kept && grep -q 'ENGINE color rgb(0, 0, 255)' "$work/kept.log"; then
	made=$(counter "$work/kept.log" style.frame.engines.count)
	released=$(counter "$work/kept.log" style.frame.engines.released.count)
	if [ "$made" -eq 2 ] && [ "$released" -eq 0 ]; then
		echo "ok: kept (made $made, released $released)"
	else
		echo "FAIL: kept (made $made, released $released, expected 2 and 0)"
		failures=$((failures + 1))
	fi
else
	echo "FAIL: kept (run)"
	failures=$((failures + 1))
fi

# The engines do not pile up: the window's one, and the few the kept layouts hold.
if count_page rounds && grep -q 'ENGINE width 140' "$work/rounds.log"; then
	made=$(counter "$work/rounds.log" style.frame.engines.count)
	released=$(counter "$work/rounds.log" style.frame.engines.released.count)
	left=$((made - released))
	if [ "$made" -ge 40 ] && [ "$left" -ge 1 ] && [ "$left" -le 6 ]; then
		echo "ok: rounds (made $made, released $released)"
	else
		echo "FAIL: rounds (made $made, released $released)"
		failures=$((failures + 1))
	fi
else
	echo "FAIL: rounds (run)"
	failures=$((failures + 1))
fi

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
