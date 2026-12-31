#!/bin/sh
# A line may break between a closing bracket and an opening one ("[1][2]"), not
# between a letter, a digit or a dollar sign and a bracket.
# Last line: browser-bracket-break-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-bracket-break-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-bracket-break.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-bracket-break-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>
body{font:16px/24px sans-serif;margin:0}p{margin:0}.n{white-space:nowrap}
</style><div id=r></div><script>
function lines(h,cut){ // the texts of the lines, joined with '|', in a box as wide as the text less cut
 var d=document.createElement('p');d.innerHTML='<span>'+h+'</span>';r.appendChild(d);
 d.style.width='2000px';d.style.width=(d.firstChild.getBoundingClientRect().width-cut)+'px';
 var o='',last=null,it=document.createTreeWalker(d,4),n;
 while(n=it.nextNode())for(var i=0;i<n.data.length;i++){var g=document.createRange();g.setStart(n,i);g.setEnd(n,i+1);var b=g.getBoundingClientRect();if(last!==null&&b.top>last+12)o+='|';last=b.top;o+=n.data[i]}
 return o.replace(/ ?[|] ?/g,'|')}
function t(h,cut,want){var g=lines(h,cut);console.log((g===want?'PASS ':'FAIL ')+want+(g===want?'':' got '+g))}
t('word[1][2]',4,'word[1]|[2]');
t('word<sup class=n>[1]</sup><sup class=n>[2]</sup>',4,'word[1]|[2]');
t('(one)(two)',4,'(one)|(two)');
t('a b(c)',4,'a|b(c)');
t('a b$(c)',4,'a|b$(c)');
t('a b1[c]',4,'a|b1[c]');
console.log('done');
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
