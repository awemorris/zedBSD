#!/bin/sh
# Verifies CSS transitions of mask-position, mask-size, mask-repeat,
# background-position, background-size, object-position, transform-origin,
# and perspective-origin, including shorthands, discrete/non-interpolable
# guards, reversal, zoom change during transition, and object-position paint.
# Last line: browser-layer-motion-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layer-motion-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-layer-motion-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-layer-motion.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/values.html"
<!DOCTYPE html><meta charset=utf-8>
<style>.k{width:50px;height:50px}</style><div id=root style="width:200px"></div>
<script>
function L(k,v){console.log('CASE '+k+' = '+v)}
var m='linear-gradient(red,blue)';
function E(css){var e=document.createElement('div');e.className='k';e.style.cssText=css;root.append(e);return e}
function X(prop,a,b,tp,ex){
  ['-0.25s','-0.75s'].forEach(function(d){
    var e=E('mask-image:'+m+';background-image:'+m+';'+prop+':'+a+';transition:'+tp+' 1s linear '+d+' '+(ex||''));
    getComputedStyle(e).getPropertyValue(prop);
    e.style.setProperty(prop,b);
    L(prop+' '+a+' > '+b+' by '+tp+' '+(ex||'')+' '+d,getComputedStyle(e).getPropertyValue(prop));
  });
}
onload=function(){
  X('mask-size','10px','90px','mask');
  X('mask-size','10px 10px','90px 50px','mask-size');
  X('mask-size','10px','90px','-webkit-mask-size');
  X('mask-size','10px 10px','90px 50%','all');
  X('mask-size','auto 10px','auto 50px','mask-size');
  X('mask-size','auto','90px','mask');
  X('mask-size','cover','contain','mask');
  X('mask-size','10px 10px','cover','mask');
  X('mask-size','10px 10px','10px 10px','all');
  X('mask-position','0px 0px','40px 40px','mask');
  X('mask-position','0px 0px','40px 40px','all');
  X('mask-position','0px 0px','100% 40px','mask-position');
  X('mask-position','0px 0px','40px 40px','-webkit-mask-position-x');
  X('mask-repeat','repeat','no-repeat','mask','allow-discrete');
  X('background-position','0px 0px','40px 40px','background-position');
  X('background-position','0% 0%','100% 0%','all');
  X('background-position','right 10px top 0px','0px 0px','background');
  X('background-position','0px 0px','40px 40px','background-position-y');
  X('background-position-x','0px','40px','background-position');
  X('background-size','10px 10px','90px 50px','background-size');
  X('background-size','0% 100%','100% 100%','background-size');
  X('background-size','auto','90px','all');
  X('background-size','cover','contain','all','allow-discrete');
  X('background-size','10px 10px','90px 50px','opacity');
  X('background-size','10px 10px','90px 50px','background');
  X('object-position','0px 0px','40px 40px','object-position');
  X('object-position','0% 0%','100% 50%','all');
  X('transform-origin','0px 0px','40px 40px','transform-origin');
  X('transform-origin','0px 0px','100% 100%','all');
  X('transform-origin','0px 0px 0px','40px 40px 40px','all');
  X('perspective-origin','0px 0px','40px 40px','perspective-origin');

  /* Reversal mid-transition starts from the current intermediate value. */
  var rev=E('background-image:'+m+';background-position:0px 0px;transition:background-position 1s linear -0.5s');
  getComputedStyle(rev).backgroundPosition;
  rev.style.backgroundPosition='100px 0px';
  var mid=parseFloat(getComputedStyle(rev).backgroundPosition);
  rev.style.transitionDelay='0s';
  rev.style.backgroundPosition='0px 0px';
  var back=parseFloat(getComputedStyle(rev).backgroundPosition);
  L('reversal', (mid>40 && mid<60 && back>30 && back<60) ? 'ok' : ('bad '+mid+'/'+back));

  /* Zoom change during a running transition preserves intermediate CSS px. */
  var z=E('background-image:'+m+';background-position:0px 0px;transition:background-position 1s linear -0.25s');
  getComputedStyle(z).backgroundPosition;
  z.style.backgroundPosition='100px 0px';
  var beforeZoom=parseFloat(getComputedStyle(z).backgroundPosition);
  document.documentElement.style.zoom='2';
  var afterZoom=parseFloat(getComputedStyle(z).backgroundPosition);
  document.documentElement.style.zoom='1';
  L('zoom_mid', (beforeZoom>20 && beforeZoom<35 && afterZoom>20 && afterZoom<40) ? 'ok' : ('bad '+beforeZoom+'/'+afterZoom));
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE mask-size 10px > 90px by mask  -0.25s = 30px auto
CASE mask-size 10px > 90px by mask  -0.75s = 70px auto
CASE mask-size 10px 10px > 90px 50px by mask-size  -0.25s = 30px 20px
CASE mask-size 10px 10px > 90px 50px by mask-size  -0.75s = 70px 40px
CASE mask-size 10px > 90px by -webkit-mask-size  -0.25s = 30px auto
CASE mask-size 10px > 90px by -webkit-mask-size  -0.75s = 70px auto
CASE mask-size 10px 10px > 90px 50% by all  -0.25s = 30px calc(12.5% + 7.5px)
CASE mask-size 10px 10px > 90px 50% by all  -0.75s = 70px calc(37.5% + 2.5px)
CASE mask-size auto 10px > auto 50px by mask-size  -0.25s = auto 20px
CASE mask-size auto 10px > auto 50px by mask-size  -0.75s = auto 40px
CASE mask-size auto > 90px by mask  -0.25s = 90px auto
CASE mask-size auto > 90px by mask  -0.75s = 90px auto
CASE mask-size cover > contain by mask  -0.25s = contain
CASE mask-size cover > contain by mask  -0.75s = contain
CASE mask-size 10px 10px > cover by mask  -0.25s = cover
CASE mask-size 10px 10px > cover by mask  -0.75s = cover
CASE mask-size 10px 10px > 10px 10px by all  -0.25s = 10px 10px
CASE mask-size 10px 10px > 10px 10px by all  -0.75s = 10px 10px
CASE mask-position 0px 0px > 40px 40px by mask  -0.25s = 10px 10px
CASE mask-position 0px 0px > 40px 40px by mask  -0.75s = 30px 30px
CASE mask-position 0px 0px > 40px 40px by all  -0.25s = 10px 10px
CASE mask-position 0px 0px > 40px 40px by all  -0.75s = 30px 30px
CASE mask-position 0px 0px > 100% 40px by mask-position  -0.25s = 25% 10px
CASE mask-position 0px 0px > 100% 40px by mask-position  -0.75s = 75% 30px
CASE mask-position 0px 0px > 40px 40px by -webkit-mask-position-x  -0.25s = 10px 40px
CASE mask-position 0px 0px > 40px 40px by -webkit-mask-position-x  -0.75s = 30px 40px
CASE mask-repeat repeat > no-repeat by mask allow-discrete -0.25s = repeat
CASE mask-repeat repeat > no-repeat by mask allow-discrete -0.75s = no-repeat
CASE background-position 0px 0px > 40px 40px by background-position  -0.25s = 10px 10px
CASE background-position 0px 0px > 40px 40px by background-position  -0.75s = 30px 30px
CASE background-position 0% 0% > 100% 0% by all  -0.25s = 25% 0%
CASE background-position 0% 0% > 100% 0% by all  -0.75s = 75% 0%
CASE background-position right 10px top 0px > 0px 0px by background  -0.25s = calc(75% - 7.5px) 0px
CASE background-position right 10px top 0px > 0px 0px by background  -0.75s = calc(25% - 2.5px) 0px
CASE background-position 0px 0px > 40px 40px by background-position-y  -0.25s = 40px 10px
CASE background-position 0px 0px > 40px 40px by background-position-y  -0.75s = 40px 30px
CASE background-position-x 0px > 40px by background-position  -0.25s = 10px
CASE background-position-x 0px > 40px by background-position  -0.75s = 30px
CASE background-size 10px 10px > 90px 50px by background-size  -0.25s = 30px 20px
CASE background-size 10px 10px > 90px 50px by background-size  -0.75s = 70px 40px
CASE background-size 0% 100% > 100% 100% by background-size  -0.25s = 25% 100%
CASE background-size 0% 100% > 100% 100% by background-size  -0.75s = 75% 100%
CASE background-size auto > 90px by all  -0.25s = 90px auto
CASE background-size auto > 90px by all  -0.75s = 90px auto
CASE background-size cover > contain by all allow-discrete -0.25s = contain
CASE background-size cover > contain by all allow-discrete -0.75s = contain
CASE background-size 10px 10px > 90px 50px by opacity  -0.25s = 90px 50px
CASE background-size 10px 10px > 90px 50px by opacity  -0.75s = 90px 50px
CASE background-size 10px 10px > 90px 50px by background  -0.25s = 30px 20px
CASE background-size 10px 10px > 90px 50px by background  -0.75s = 70px 40px
CASE object-position 0px 0px > 40px 40px by object-position  -0.25s = 10px 10px
CASE object-position 0px 0px > 40px 40px by object-position  -0.75s = 30px 30px
CASE object-position 0% 0% > 100% 50% by all  -0.25s = 25% 12.5%
CASE object-position 0% 0% > 100% 50% by all  -0.75s = 75% 37.5%
CASE transform-origin 0px 0px > 40px 40px by transform-origin  -0.25s = 10px 10px
CASE transform-origin 0px 0px > 40px 40px by transform-origin  -0.75s = 30px 30px
CASE transform-origin 0px 0px > 100% 100% by all  -0.25s = 12.5px 12.5px
CASE transform-origin 0px 0px > 100% 100% by all  -0.75s = 37.5px 37.5px
CASE transform-origin 0px 0px 0px > 40px 40px 40px by all  -0.25s = 10px 10px 10px
CASE transform-origin 0px 0px 0px > 40px 40px 40px by all  -0.75s = 30px 30px 30px
CASE perspective-origin 0px 0px > 40px 40px by perspective-origin  -0.25s = 10px 10px
CASE perspective-origin 0px 0px > 40px 40px by perspective-origin  -0.75s = 30px 30px
CASE reversal = ok
CASE zoom_mid = ok
EXP

for mode in "" "--threads"; do
	label=${mode:-single}
	timeout 60 "$browser" --run --settle-ms=600 $mode ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/values.html" 2>&1 | sed -n 's/.*\(CASE .*\)/\1/p' > "$work/got-$label.txt"
	if ! diff -u "$work/expected.txt" "$work/got-$label.txt"; then
		echo "FAIL: values mode=$label"
		failures=$((failures + 1))
	fi
done

# Paint check: object-position transition places the replaced image at the intermediate x offset.
cat <<'HTML' > "$work/paint.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
body{margin:0;background:#fff}
#pic{display:block;width:100px;height:40px;object-fit:none;object-position:0px 0px;transition:object-position 100s linear -50s}
</style>
<canvas id=pic width=20 height=20></canvas>
<script>
var p=document.getElementById('pic');
var c=p.getContext('2d');
c.fillStyle='red';
c.fillRect(0,0,20,20);
getComputedStyle(p).objectPosition;
p.style.objectPosition='80px 0px';
</script>
HTML

timeout 60 "$browser" --render --output="$work/paint.ppm" --width=100 --height=40 ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/paint.html" > "$work/paint.log" 2>&1
if ! /usr/bin/python3 - "$work/paint.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
lines = []
i = 0
while len(lines) < 3:
    j = data.index(b'\n', i)
    line = data[i:j]
    i = j + 1
    if not line.startswith(b'#'):
        lines.append(line)
w, h = map(int, lines[1].split())
pix = data[i:]
def is_red(x, y):
    o = (y * w + x) * 3
    return pix[o] > 200 and pix[o + 1] < 50 and pix[o + 2] < 50
if is_red(10, 10) or not is_red(50, 10) or is_red(90, 10):
    print('FAIL: paint object-position pixels', is_red(10, 10), is_red(50, 10), is_red(90, 10))
    sys.exit(1)
PY
then
	failures=$((failures + 1))
fi

if [ "$failures" -eq 0 ]; then
	echo "browser-layer-motion-host-test: PASS"
	exit 0
fi
echo "browser-layer-motion-host-test: FAIL"
exit 1
