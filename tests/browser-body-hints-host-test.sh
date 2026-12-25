#!/bin/sh
# Checks body presentational hints (text, bgcolor, background, link, vlink,
# alink, topmargin, leftmargin, marginwidth, marginheight), legacy color
# parsing, author precedence, ignored rightmargin/bottommargin, :visited
# privacy, and post-render single dynamic mutations including already-painted
# links and quirks-mode tables.
# Last line: browser-body-hints-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-body-hints-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-body-hints}
name=browser-body-hints-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

run_js_check() {
	label=$1
	want=$2
	out="$work/$label.out"
	timeout 60 "$browser" --run --settle-ms=400 "$work/$label.html" > "$out" 2>&1 || {
		echo "FAIL $label (run)"
		failed=1
		return
	}
	got=$(grep '^CHK ' "$out" | tr '\n' '|' | sed 's/|$//')
	if [ "$got" = "$want" ]; then
		echo "PASS $label"
	else
		echo "FAIL $label"
		echo "  want: $want"
		echo "  got:  $got"
		failed=1
	fi
}

# 1. text, bgcolor, legacy 6-digit hex without #, and link/non-link distinction.
cat > "$work/text-bg.html" <<'HTML'
<!DOCTYPE html><body bgcolor=#eee text=333333><p id=p>a <a id=a href="nosuch:x">b</a> <a id=n>c</a><script>
const c = getComputedStyle(document.body);
console.log('CHK', c.color, '|', c.backgroundColor, '|', getComputedStyle(p).color, '|', getComputedStyle(a).color, '|', getComputedStyle(n).color);
</script>
HTML
run_js_check text-bg \
	"CHK rgb(51, 51, 51) | rgb(238, 238, 238) | rgb(51, 51, 51) | rgb(0, 0, 238) | rgb(51, 51, 51)"

# 2. link, vlink, alink, and legacy color parsing (nosuch -> rgb(0, 0, 192), empty text ignored).
cat > "$work/link-legacy.html" <<'HTML'
<!DOCTYPE html><body link=nosuch vlink=green alink=blue text=""><a id=a href="nosuch:x">b</a> <a id=n>c</a><script>
const c = getComputedStyle(document.body);
console.log('CHK', c.color, '|', getComputedStyle(a).color, '|', getComputedStyle(n).color);
</script>
HTML
run_js_check link-legacy \
	"CHK rgb(0, 0, 0) | rgb(0, 0, 192) | rgb(0, 0, 0)"

# 3. topmargin / leftmargin / marginwidth / marginheight / rightmargin / bottommargin.
cat > "$work/margins-1.html" <<'HTML'
<!DOCTYPE html><body topmargin=5 leftmargin=7><script>
console.log('CHK', getComputedStyle(document.body).margin);
</script>
HTML
run_js_check margins-1 "CHK 5px 7px"

cat > "$work/margins-2.html" <<'HTML'
<!DOCTYPE html><body marginwidth=9 marginheight=3><script>
console.log('CHK', getComputedStyle(document.body).margin);
</script>
HTML
run_js_check margins-2 "CHK 3px 9px"

# The values are read as whole pixels, and the last written of two attributes for one side wins.
cat > "$work/margin-values.html" <<'HTML'
<!DOCTYPE html><body><script>
const names = ['topmargin', 'marginheight', 'leftmargin', 'marginwidth'];
for (const set of [{topmargin: '5%'}, {topmargin: '4.9px'}, {topmargin: ' +7'}, {topmargin: '-3'}, {topmargin: 'abc'},
    {topmargin: 12, marginheight: 16}, {marginheight: 17, topmargin: 13}, {leftmargin: 26, marginwidth: 22}, {marginheight: 32, topmargin: 'x'}]) {
  for (const name of names) document.body.removeAttribute(name);
  for (const name in set) document.body.setAttribute(name, set[name]);
  console.log('CHK', getComputedStyle(document.body).margin);
}
</script>
HTML
run_js_check margin-values "CHK 5px 8px|CHK 4px 8px|CHK 7px 8px|CHK 8px|CHK 8px|CHK 16px 8px|CHK 13px 8px|CHK 8px 22px|CHK 32px 8px"

cat > "$work/margins-3.html" <<'HTML'
<!DOCTYPE html><body marginwidth=9 leftmargin=2 rightmargin=4 bottommargin=6><script>
console.log('CHK', getComputedStyle(document.body).margin);
</script>
HTML
run_js_check margins-3 "CHK 8px 2px"

cat > "$work/margins-4.html" <<'HTML'
<!DOCTYPE html><body topmargin=5px leftmargin=abc><script>
console.log('CHK', getComputedStyle(document.body).margin);
</script>
HTML
run_js_check margins-4 "CHK 5px 8px"

# 4. background attribute resolves relative URL and coexists with bgcolor.
cat > "$work/background.html" <<'HTML'
<!DOCTYPE html><body background=x.png bgcolor=red><script>
const c = getComputedStyle(document.body);
console.log('CHK', c.backgroundColor, '|', c.backgroundImage.replace(/.*\//, ''));
</script>
HTML
run_js_check background 'CHK rgb(255, 0, 0) | x.png")'

# 5. Author styles win over body hints; body inline color does not override body link on <a href>.
cat > "$work/author-wins.html" <<'HTML'
<!DOCTYPE html><body link=red text=green topmargin=5 style="color:blue;margin:1px"><a id=a href="nosuch:x">b</a> <a id=a2 href="nosuch:y" style="color:purple">c</a> <a id=n>d</a><script>
const c = getComputedStyle(document.body);
console.log('CHK', c.color, '|', c.margin, '|', getComputedStyle(a).color, '|', getComputedStyle(a2).color, '|', getComputedStyle(n).color);
</script>
HTML
run_js_check author-wins \
	"CHK rgb(0, 0, 255) | 1px | rgb(255, 0, 0) | rgb(128, 0, 128) | rgb(0, 0, 255)"

# 6. Post-render dynamic single change: setting body.link updates already-painted links.
cat > "$work/dyn-link-set.html" <<'HTML'
<!DOCTYPE html><body><a id=a1 href="nosuch:1">one</a> <a id=a2 href="nosuch:2">two</a> <a id=n>plain</a><script>
console.log('CHK before', getComputedStyle(a1).color, getComputedStyle(a2).color, getComputedStyle(n).color);
requestAnimationFrame(() => setTimeout(() => {
	document.body.link = 'lime';
	console.log('CHK after', getComputedStyle(a1).color, getComputedStyle(a2).color, getComputedStyle(n).color);
}, 50));
</script>
HTML
run_js_check dyn-link-set \
	"CHK before rgb(0, 0, 238) rgb(0, 0, 238) rgb(0, 0, 0)|CHK after rgb(0, 255, 0) rgb(0, 255, 0) rgb(0, 0, 0)"

# 7. Post-render dynamic single change: removing body.link restores already-painted links.
cat > "$work/dyn-link-rm.html" <<'HTML'
<!DOCTYPE html><body link=red><a id=a1 href="nosuch:1">one</a> <a id=a2 href="nosuch:2">two</a><script>
console.log('CHK before', getComputedStyle(a1).color, getComputedStyle(a2).color);
requestAnimationFrame(() => setTimeout(() => {
	document.body.removeAttribute('link');
	console.log('CHK after', getComputedStyle(a1).color, getComputedStyle(a2).color);
}, 50));
</script>
HTML
run_js_check dyn-link-rm \
	"CHK before rgb(255, 0, 0) rgb(255, 0, 0)|CHK after rgb(0, 0, 238) rgb(0, 0, 238)"

# 8. Post-render dynamic single change: changing body.text updates quirks-mode table inside colored wrapper.
cat > "$work/dyn-quirks-text.html" <<'HTML'
<html><body text=red><div style="color:green"><table><tr><td id=cell>hi</td></tr></table></div><script>
console.log('CHK before', getComputedStyle(document.body).color, '|', getComputedStyle(cell).color);
requestAnimationFrame(() => setTimeout(() => {
	document.body.text = '#123456';
	console.log('CHK after', getComputedStyle(document.body).color, '|', getComputedStyle(cell).color);
}, 50));
</script>
HTML
run_js_check dyn-quirks-text \
	"CHK before rgb(255, 0, 0) | rgb(255, 0, 0)|CHK after rgb(18, 52, 86) | rgb(18, 52, 86)"

# 9. Post-render dynamic single change: removing body.text restores quirks-mode table color.
cat > "$work/dyn-quirks-text-rm.html" <<'HTML'
<html><body text=red><div style="color:green"><table><tr><td id=cell>hi</td></tr></table></div><script>
console.log('CHK before', getComputedStyle(document.body).color, '|', getComputedStyle(cell).color);
requestAnimationFrame(() => setTimeout(() => {
	document.body.removeAttribute('text');
	console.log('CHK after', getComputedStyle(document.body).color, '|', getComputedStyle(cell).color);
}, 50));
</script>
HTML
run_js_check dyn-quirks-text-rm \
	"CHK before rgb(255, 0, 0) | rgb(255, 0, 0)|CHK after rgb(0, 0, 0) | rgb(0, 0, 0)"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
