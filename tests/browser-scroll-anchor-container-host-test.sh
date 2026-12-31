#!/bin/sh
# Checks that a scrolled container and a scrolled frame keep what they show in
# place while content above it comes, goes or changes its size, and do not when
# they are at their start, opt out, or the page moved the element itself.
# The lines are Chromium 156's.
# Last line: browser-scroll-anchor-container-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-anchor-container-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-scroll-anchor-container-host-test
if [ -n "${1:-}" ]; then
	mkdir -p "$1" || exit 1
	work=$(cd "$1" && pwd)
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-scroll-anchor-container.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0}p{flex:none;height:100px;margin:0;border-top:1px solid;box-sizing:border-box}.b{height:300px;overflow:auto;width:300px}</style><div id=b class=b></div><div id=c class=b style="display:flex;flex-direction:column-reverse"></div><iframe id=f width=300 height=300></iframe><script>
function R(n, v) { console.log("RES " + n + "=" + v); }
var w = () => new Promise(r => setTimeout(r, 120)), events = 0;
function fill(e, d) { for (var i = 0; i < 40; i++) { var p = d.createElement("p"); p.id = e.id + i; p.textContent = i; e.append(p); } }
function tall(h, d) { var l = (d || document).createElement("div"); l.style.cssText = "flex:none;height:" + h + "px"; return l; }
function line(n, e, at) { R(n, Math.round(e.scrollTop) + " " + Math.round(at.getBoundingClientRect().top - (e === b || e === c ? e.getBoundingClientRect().top : 0))); }
onload = async () => {
  var d, r, l;
  fill(b, document); fill(c, document);
  d = f.contentDocument; d.open(); d.write("<!DOCTYPE html><style>body{margin:0}p{height:100px;margin:0;border-top:1px solid;box-sizing:border-box}</style><body>"); d.close(); d.body.id = "x"; fill(d.body, d); r = d.documentElement;
  b.addEventListener("scroll", () => events++);
  await w();
  b.scrollTop = 520; await w(); events = 0; line("start", b, b5);
  l = tall(500); b1.before(l); line("insert now", b, b5); await w(); line("insert", b, b5); R("events", events);
  l.style.height = "200px"; await w(); line("smaller", b, b5);
  l.remove(); await w(); line("remove", b, b5);
  b20.before(tall(300)); await w(); line("below", b, b5);
  b.scrollTop = 0; await w(); b.prepend(l); await w(); line("at top", b, b5); l.remove(); await w();
  b.scrollTop = 520; await w(); b5.style.marginTop = "30px"; await w(); line("own margin", b, b5); b5.style.marginTop = ""; await w();
  b.scrollTop = 520; await w(); b.style.overflowAnchor = "none"; await w(); b1.before(l); await w(); line("none", b, b5); l.remove(); b.style.overflowAnchor = ""; await w();
  b.scrollTop = 1e6; await w(); b.append(tall(200)); await w(); R("append at end", b.scrollTop);
  b.scrollTop = 520; await w(); b.scrollTop = 620; b1.before(l); await w(); line("scroll and insert", b, b6); l.remove(); await w();
  c.scrollTop = -520; await w(); line("reverse", c, c8); c.prepend(tall(150)); await w(); line("reverse insert", c, c8);
  r.scrollTop = 520; await w(); line("frame", r, d.getElementById("x5"));
  l = tall(500, d); d.getElementById("x1").before(l); await w(); line("frame insert", r, d.getElementById("x5"));
  l.remove(); line("frame remove now", r, d.getElementById("x5")); await w(); line("frame remove", r, d.getElementById("x5"));
  r.scrollTop = 1e6; await w(); l = r.scrollTop; for (var i = 20; i < 40; i++) d.getElementById("x" + i).remove(); await w(); R("frame shrink", l + " " + r.scrollTop);
  R("end", 1);
};
</script>
HTML
cat > "$work/want" <<'WANT'
RES start=520 -20
RES insert now=1020 -20
RES insert=1020 -20
RES events=1
RES smaller=720 -20
RES remove=520 -20
RES below=520 -20
RES at top=0 700
RES own margin=520 10
RES none=520 180
RES append at end=4000
RES scroll and insert=820 -20
RES reverse=-520 -80
RES reverse insert=-670 -80
RES frame=520 -20
RES frame insert=1020 -20
RES frame remove now=520 -20
RES frame remove=520 -20
RES frame shrink=3700 1700
RES end=1
WANT

# Runs the page one way and compares its lines.
failed=0
run() {
	way=$1
	shift
	timeout 100 "$browser" --run --settle-ms=6000 --width=800 --height=700 "$@" "file://$work/page.html" 2>&1 | grep -o 'RES .*' > "$work/$way"
	if cmp -s "$work/want" "$work/$way"; then
		echo "$way: PASS"
	else
		echo "$way: FAIL"
		diff "$work/want" "$work/$way" | sed -n '1,40p'
		failed=1
	fi
}
run one-thread
run threads --threads
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$failed"
