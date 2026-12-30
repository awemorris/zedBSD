#!/bin/sh
# Whether an anchored box fits its place does not count its transform: an entry
# animation that moves it up by a few pixels does not send it to a fallback.
# Last line: browser-anchor-fallback-transform-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-anchor-fallback-transform-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-anchor-fallback-transform.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-anchor-fallback-transform-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>*{box-sizing:border-box}body{margin:0;height:3000px}
@position-try --fit-block-bottom{bottom:.5rem;height:auto;max-height:none;top:calc(anchor(bottom) + .25rem)}
@position-try --fit-block-top{bottom:calc(100vh - anchor(top) + .25rem);height:auto;max-height:none;top:.5rem}
@position-try --inline-end-center{align-self:anchor-center;bottom:auto;left:anchor(right);margin-left:.25rem;top:auto}
@position-try --inline-start-center{align-self:anchor-center;bottom:auto;left:auto;margin-right:.25rem;right:anchor(left);top:auto}
@keyframes ap{0%{opacity:0;transform:translateY(-8px)}}
.o{background:#fff;border:1px solid;width:auto;min-width:192px;max-width:calc(-2rem + 100vw);height:auto;max-height:100vh;overflow:auto;width:320px;animation:.2s cubic-bezier(.33,1,.68,1) 0s 1 ap;
position-try-fallbacks:flip-block,flip-inline,flip-block flip-inline,--inline-end-center,--inline-start-center,--fit-block-bottom,--fit-block-top;position-visibility:anchors-visible;z-index:100;position:fixed!important;left:calc(anchor(left) - 0px);top:calc(anchor(bottom) + .25rem);position-anchor:--a}
button{position:absolute;left:32px;top:261px;width:116px;height:32px;anchor-name:--a}
</style><button>b</button><div style="z-index:1000;position:absolute;width:100%"><div style="position:relative;z-index:1" id=host></div></div>
<script>
function run(name,first,then,want){return new Promise(ok=>{
 host.innerHTML='<div class=o><div id=c style="height:'+first+'px"></div></div>';var o=host.firstChild;o.getBoundingClientRect();
 requestAnimationFrame(()=>requestAnimationFrame(()=>{if(then)c.style.height=then+'px';
  setTimeout(()=>{var r=o.getBoundingClientRect(),g=[r.x|0,r.y|0].join();console.log((g===want?'PASS ':'FAIL ')+name+' '+g+', want '+want);ok()},400)}))})}
(async()=>{
 await run('fits below the anchor',400,0,'32,297');
 await run('fits below by little',458,0,'32,297');
 await run('taller than the room below',700,0,'152,0');
 await run('grows and still fits',40,458,'32,297');
 console.log('done')})();
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=1280 --height=800 --settle-ms=3500 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
