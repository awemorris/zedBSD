#!/bin/sh
# A flex box measured by its content is as wide as the picture in it that is
# given in percentages: the ratio gives the width from the definite height.
# Last line: browser-flex-percent-picture-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-percent-picture-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-flex-percent-picture.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-flex-percent-picture-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><style>*{box-sizing:border-box}.c{display:flex;width:40px;height:32px}.m{display:flex;max-width:100%}img{display:block;width:100%;height:100%}</style>
<div id=o></div><script>
const svg='data:image/svg+xml,'+encodeURIComponent('<svg width="24" height="24" viewBox="0 0 24 24" xmlns="http://www.w3.org/2000/svg"><rect width="24" height="24"/></svg>');
const cases=[
['stretched','','','32x32 32x32'],
['height given','height:32px','','32x32 32x32'],
['maximum width','','max-width:32px;max-height:32px','32x32 32x32'],
['half width','','width:50%','16x32 32x32'],
['own ratio','','aspect-ratio:2','40x32 40x32'],
['half height','','height:50%','16x16 16x32'],
['maximum height','','max-height:20px','20x20 20x32']];
cases.forEach((v,i)=>o.insertAdjacentHTML('beforeend',`<div class=c><div class=m style="${v[1]}"><img id=i${i} style="${v[2]}" src='${svg}'></div></div>`));
onload=()=>{cases.forEach((v,i)=>{const e=document.getElementById('i'+i),p=e.parentElement,g=`${e.offsetWidth}x${e.offsetHeight} ${p.offsetWidth}x${p.offsetHeight}`;
console.log((g===v[3]?'PASS ':'FAIL ')+v[0]+' '+g)});console.log('done')}
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
