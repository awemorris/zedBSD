#!/bin/sh
# Checks that font-size-adjust, contain-intrinsic-width and -height and the
# layers of mask-position move in CSS transitions and in element.animate, and
# that mask-image changes at the half when its transition allows it: the
# values at a quarter of the time, the pairs that only change at once (none, two
# metrics, auto with a length, more layers than are kept), the sum of an
# additive animation, and a child that follows its parent's animated
# font-size-adjust without a transition of its own.  The values wanted are those
# css-fonts-5, css-sizing-4, css-values-4 and css-transitions-2 give; a list of
# images with a gradient changes at once.
# Last line: browser-motion-lists-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-motion-lists-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-motion-lists-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-motion-lists.XXXXXX")}
mkdir -p "$work" || exit 1
failed=0

# Transitions, a quarter of the way: the property, the value before, the value after.
cat > "$work/transition.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>div{transition:all 100s linear;transition-delay:-25s}</style><body><script>
const P=[['font-size-adjust','0.2','1'],['font-size-adjust','cap-height 0.5','cap-height 1.5'],['font-size-adjust','none','0.5'],['font-size-adjust','cap-height 0.5','ch-width 1.5'],['contain-intrinsic-width','10px','50px'],['contain-intrinsic-height','auto 10px','auto 90px'],['contain-intrinsic-width','auto 10px','50px'],['contain-intrinsic-width','none','50px'],['mask-position','0px 0px, 10px 10px','40px 40px, 50px 50px, 90px 90px',6],['mask-position','0px 0px, 4px 4px, 8px 8px','40px 40px, 44px 44px, 48px 48px, 52px 52px',4]];
// A row's fourth entry is the count of its mask's images, so that every layer's position is shown.
const E=P.map(([p,a,b,n])=>{const e=document.createElement('div');if(n)e.style.maskImage=Array(n).fill('linear-gradient(red, red)').join();e.style.setProperty(p,a);document.body.append(e);getComputedStyle(e).getPropertyValue(p);return e});
P.forEach(([p,a,b],i)=>{E[i].style.setProperty(p,b)});
P.forEach(([p,a,b],i)=>{const v=getComputedStyle(E[i]).getPropertyValue(p);console.log('TT '+i+' '+p+' '+v+' ['+E[i].getAnimations().map(x=>x.transitionProperty).join()+']')});
// The width of contain-intrinsic-size moves and its height, going to none, changes at once.
const s=document.createElement('div');s.style.cssText='contain-intrinsic-size:10px 20px';document.body.append(s);getComputedStyle(s).containIntrinsicWidth;
s.style.containIntrinsicSize='50px none';
console.log('TT 10 size '+getComputedStyle(s).containIntrinsicWidth+' / '+getComputedStyle(s).containIntrinsicHeight+' ['+s.getAnimations().map(x=>x.transitionProperty).join()+']');
// A child takes its parent's animated value and starts no transition of its own.
const parent=document.createElement('div');parent.style.fontSizeAdjust='0.2';const child=document.createElement('div');parent.append(child);document.body.append(parent);getComputedStyle(child).fontSizeAdjust;
const moving=parent.animate([{fontSizeAdjust:'0.2'},{fontSizeAdjust:'1'}],{duration:100000});moving.pause();
for(const [i,t] of [[11,25000],[12,50000]]){moving.currentTime=t;console.log('TT '+i+' child '+getComputedStyle(child).fontSizeAdjust+' ['+child.getAnimations().map(x=>x.transitionProperty).join()+']')}
</script>
HTML
cat > "$work/transition.want" <<'WANT'
TT 0 font-size-adjust 0.4 [font-size-adjust]
TT 1 font-size-adjust cap-height 0.75 [font-size-adjust]
TT 2 font-size-adjust 0.5 []
TT 3 font-size-adjust ch-width 1.5 []
TT 4 contain-intrinsic-width 20px [contain-intrinsic-width]
TT 5 contain-intrinsic-height auto 30px [contain-intrinsic-height]
TT 6 contain-intrinsic-width 50px []
TT 7 contain-intrinsic-width 50px []
TT 8 mask-position 10px 10px, 20px 20px, 22.5px 22.5px, 17.5px 17.5px, 12.5px 12.5px, 30px 30px [-webkit-mask-position-x,-webkit-mask-position-y]
TT 9 mask-position 40px 40px, 44px 44px, 48px 48px, 52px 52px []
TT 10 size 20px / none [contain-intrinsic-width]
TT 11 child 0.4 []
TT 12 child 0.6 []
WANT

# element.animate, a quarter of the way, and an additive one over the element's own value.
cat > "$work/animation.html" <<'HTML'
<!doctype html><meta charset=utf-8><body><script>
const show=(i,label,value)=>console.log('TT '+i+' '+label+' '+value);
const script=(css,frames,composite)=>{const e=document.createElement('div');e.style.cssText=css;document.body.append(e);const a=e.animate(frames,{duration:100000,composite:composite||'replace'});a.pause();a.currentTime=25000;return getComputedStyle(e)};
show(0,'animate',script('',[{fontSizeAdjust:'0.1'},{fontSizeAdjust:'0.5'}]).fontSizeAdjust);
show(1,'add',script('font-size-adjust:0.2',[{fontSizeAdjust:'0.1'},{fontSizeAdjust:'0.5'}],'add').fontSizeAdjust);
show(2,'contain',script('',[{containIntrinsicWidth:'10px'},{containIntrinsicWidth:'30px'}]).containIntrinsicWidth);
</script>
HTML
cat > "$work/animation.want" <<'WANT'
TT 0 animate 0.2
TT 1 add 0.4
TT 2 contain 15px
WANT

# mask-image in a transition that allows the discrete values, at 40% and 60% of
# the time, its position kept; without allow-discrete, and towards a gradient,
# it changes at once.
cat > "$work/images.html" <<'HTML'
<!doctype html><meta charset=utf-8><body><script>
const R=[['url(a.png)','url(b.png)',40,'allow-discrete'],['url(a.png)','url(b.png)',60,'allow-discrete'],['url(a.png), none','url(b.png), url(c.png)',40,'allow-discrete'],['url(a.png)','url(b.png)',40,'normal'],['url(a.png)','linear-gradient(red, blue)',40,'allow-discrete']];
R.forEach(([a,b,t,behavior],i)=>{const e=document.createElement('div');e.style.cssText='mask-position:10px 20px;transition:mask-image 100s linear -'+t+'s '+behavior;e.style.maskImage=a;document.body.append(e);getComputedStyle(e).maskImage;e.style.maskImage=b;
const s=getComputedStyle(e);console.log('TT '+i+' '+s.maskImage.replace(/url\("[^"]*\//g,'url("')+' / '+s.maskPosition.split(',')[0]+' ['+e.getAnimations().map(x=>x.transitionProperty).join()+']')});
</script>
HTML
cat > "$work/images.want" <<'WANT'
TT 0 url("a.png") / 10px 20px [mask-image]
TT 1 url("b.png") / 10px 20px [mask-image]
TT 2 url("a.png"), none / 10px 20px [mask-image]
TT 3 url("b.png") / 10px 20px []
TT 4 linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)) / 10px 20px []
WANT

# Runs a page and compares what it logged with what is wanted of it.
page() {
	label=$1
	shift
	timeout 60 "$browser" --run "$@" "$work/$label.html" > "$work/$label.log" 2>&1
	sed -n 's/.*\(TT [0-9].*\)/\1/p' "$work/$label.log" > "$work/$label.got"
	if diff "$work/$label.want" "$work/$label.got" > "$work/$label.diff"; then
		echo "PASS $label"
	else
		head -n 20 "$work/$label.diff"
		echo "FAIL $label"
		failed=1
	fi
}

page transition --settle-ms=600
page animation --settle-ms=600
page images --settle-ms=600

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($work)"
exit 1
