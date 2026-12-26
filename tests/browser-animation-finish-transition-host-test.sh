#!/bin/sh
# Verifies that a style change scheduled in the next task after a Web Animation
# finishes naturally triggers CSS transitions from the underlying value, while
# manual finish()/cancel(), fill: forwards, transition: none, delay-only
# transitions, detached targets, and CSS animationend preserve expected behavior.
# Last line: browser-animation-finish-transition-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-animation-finish-transition-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-animation-finish-transition-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-animation-finish-transition.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
.b{width:80px;height:20px;transition:width 1s linear}
.w{width:400px}
@keyframes z{from{width:200px}to{width:100px}}
</style><div id=root></div>
<script>
function L(k,v){console.log('CASE '+k+' = '+v)}
function E(css){var e=document.createElement('div');e.className='b';if(css)e.style.cssText=css;root.append(e);return e}
function W(e){return Math.round(parseFloat(getComputedStyle(e).width))}
function B(v){return v>=399?'jumped':v>100&&v<360?'moves':'at '+v}
function after(k,e,wait){setTimeout(function(){e.className='b w';setTimeout(function(){L(k,B(W(e)))},400)},wait)}
var KF=[{width:'200px'},{width:'100px'}];
function run(k,start,css,opt){var e=E(css),a=e.animate(KF,opt||200);start(k,e,a)}
onload=function(){setTimeout(function(){
  run('onfinish then timer 0',function(k,e,a){a.onfinish=function(){after(k,e,0)}});
  run('onfinish then timer 50',function(k,e,a){a.onfinish=function(){after(k,e,50)}});
  run('finished then timer 0',function(k,e,a){a.finished.then(function(){after(k,e,0)})});
  run('onfinish rAF',function(k,e,a){a.onfinish=function(){requestAnimationFrame(function(){e.className='b w';setTimeout(function(){L(k,B(W(e)))},400)})}});
  run('finish() then timer 0',function(k,e,a){setTimeout(function(){a.finish();after(k,e,0)},50)});
  run('cancel() then timer 0',function(k,e,a){setTimeout(function(){a.cancel();after(k,e,0)},50)});
  run('fill forwards',function(k,e,a){a.onfinish=function(){after(k,e,0)}},'',{duration:200,fill:'forwards'});
  run('no transition',function(k,e,a){a.onfinish=function(){after(k,e,0)}},'transition:none');
  run('transition delay only',function(k,e,a){a.onfinish=function(){after(k,e,0)}},'transition:width 0s 10s');
  (function(){var e=E('animation:z 200ms');e.onanimationend=function(){after('css animationend',e,0)}})();
  (function(){var p=E('width:400px'),e=E('');p.append(e);e.animate(KF,200).onfinish=function(){e.remove();L('removed_sync','ok')}})();
  (function(){var p=E('width:400px'),e=E('');p.append(e);e.animate(KF,200).onfinish=function(){setTimeout(function(){e.remove();L('removed','ok')},0)}})();
  (function(){var a=new Animation(new KeyframeEffect(null,KF,200));a.onfinish=function(){L('null_target','ok')};a.play()})();
},200)};
</script>
HTML

cat <<'EXP' > "$work/expected-single.txt"
CASE cancel() then timer 0 = jumped
CASE css animationend = moves
CASE fill forwards = at 100
CASE finish() then timer 0 = jumped
CASE finished then timer 0 = moves
CASE no transition = jumped
CASE null_target = ok
CASE onfinish rAF = moves
CASE onfinish then timer 0 = moves
CASE onfinish then timer 50 = moves
CASE removed = ok
CASE removed_sync = ok
CASE transition delay only = at 80
EXP

cat <<'EXP' > "$work/expected-threads.txt"
CASE css animationend = moves
CASE fill forwards = at 100
CASE finished then timer 0 = moves
CASE no transition = jumped
CASE null_target = ok
CASE onfinish rAF = moves
CASE onfinish then timer 0 = moves
CASE onfinish then timer 50 = moves
CASE removed = ok
CASE removed_sync = ok
CASE transition delay only = at 80
EXP

timeout 60 "$browser" --run --settle-ms=3000 ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/test.html" 2>&1 | sed -n 's/.*\(CASE .*\)/\1/p' | LC_ALL=C sort > "$work/got-single.txt"
if ! diff -u "$work/expected-single.txt" "$work/got-single.txt"; then
	echo "FAIL: mode=single"
	failures=$((failures + 1))
fi

timeout 60 "$browser" --run --settle-ms=3000 --threads ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/test.html" 2>&1 | sed -n 's/.*\(CASE .*\)/\1/p' | grep -v 'finish() then timer 0\|cancel() then timer 0' | LC_ALL=C sort > "$work/got-threads.txt"
if ! diff -u "$work/expected-threads.txt" "$work/got-threads.txt"; then
	echo "FAIL: mode=--threads"
	failures=$((failures + 1))
fi

if [ "$failures" -eq 0 ]; then
	echo "browser-animation-finish-transition-host-test: PASS"
	exit 0
fi
echo "browser-animation-finish-transition-host-test: FAIL"
exit 1
