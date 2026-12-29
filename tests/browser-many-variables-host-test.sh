#!/bin/sh
# Checks the values of custom properties where an element has thousands of
# them, its own and its ancestors': references to them, a name declared twice,
# initial in the middle, a parent's value hiding the root's, three levels, and
# one changed by setProperty.  The values are written out by hand.
# Last line: browser-many-variables-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-many-variables-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-many-variables}
name=browser-many-variables-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The page: 8000 variables and 8000 references to them on the root, hundreds more on a parent and children of its own.
awk 'BEGIN {
	print "<!DOCTYPE html><meta charset=utf-8><style>";
	printf ":root{";
	for (i = 0; i < 8000; i++) printf "--v%d:%dpx;", i, i;
	for (i = 0; i < 8000; i++) printf "--r%d:var(--v%d);", i, i;
	print "--v5:50000px;--x:initial;--y:var(--x,7px)}";
	printf "#p{";
	for (i = 0; i < 600; i++) printf "--a%d:var(--v%d);", i, i;
	print "--v100:111px;--v200:initial;--s:var(--v200,12px)}";
	print "#c{--c0:var(--a599);--c1:var(--v100);--c2:var(--v7999);--c3:var(--r7999);--c4:var(--v5);--c5:var(--v200,none);" \
	    "--c6:var(--a100);--d:1px;--c7:var(--d);--c8:8px;--c9:9px;--c10:10px;--c11:11px;--c12:12px;--c13:13px;--c14:14px;" \
	    "--c15:15px;--c16:16px;--d:2px;width:var(--v1000)}";
	print "#g{--g0:var(--c0);--g1:var(--v300);--g2:var(--a0);--g3:var(--nothing,none);--g4:var(--y)}";
	print "</style><div id=p><div id=c><div id=g></div></div></div>";
	print "<script>function V(e,n){return getComputedStyle(e).getPropertyValue(n);}";
	print "function all(t){var d=document.documentElement,o=[\"r5=\"+V(d,\"--r5\"),\"r300=\"+V(d,\"--r300\"),\"y=\"+V(d,\"--y\")];";
	print "[\"--a100\",\"--a599\",\"--s\",\"--v200\"].forEach(function(n){o.push(\"p\"+n+\"=\"+V(p,n));});";
	print "for(var i=0;i<8;i++)o.push(\"c\"+i+\"=\"+V(c,\"--c\"+i));o.push(\"width=\"+getComputedStyle(c).width);";
	print "for(i=0;i<5;i++)o.push(\"g\"+i+\"=\"+V(g,\"--g\"+i));console.log(\"CHK \"+t+\" \"+o.join(\" \"));}";
	print "all(\"first\");";
	print "document.documentElement.style.setProperty(\"--v300\",\"303px\");all(\"root-set\");";
	print "p.style.setProperty(\"--v100\",\"222px\");all(\"parent-set\");";
	print "</script>";
}' > "$work/many.html"

cat > "$work/want" <<'EOF2'
CHK first r5=50000px r300=300px y=7px p--a100=111px p--a599=599px p--s=12px p--v200= c0=599px c1=111px c2=7999px c3=7999px c4=50000px c5=none c6=111px c7=2px width=1000px g0=599px g1=300px g2=0px g3=none g4=7px
CHK root-set r5=50000px r300=303px y=7px p--a100=111px p--a599=599px p--s=12px p--v200= c0=599px c1=111px c2=7999px c3=7999px c4=50000px c5=none c6=111px c7=2px width=1000px g0=599px g1=303px g2=0px g3=none g4=7px
CHK parent-set r5=50000px r300=303px y=7px p--a100=222px p--a599=599px p--s=12px p--v200= c0=599px c1=222px c2=7999px c3=7999px c4=50000px c5=none c6=222px c7=2px width=1000px g0=599px g1=303px g2=0px g3=none g4=7px
EOF2

timeout 120 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/many.html" > "$work/out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
grep '^CHK ' "$work/out" > "$work/got"
if cmp -s "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
diff "$work/want" "$work/got" | head -n 8 | cut -c 1-600
echo "$name: FAIL"
exit 1
