#!/bin/sh
# Checks that border-image-slice, -width and -outset move in CSS transitions,
# in @keyframes and in element.animate: the values at a quarter of the time,
# the pairs that only change at once (the slice's fill, auto with a length,
# one side of another kind), the sums of additive animations, all three moving
# on one element, and the shared values a long transition of many boxes leaves
# behind.  The values wanted are those css-backgrounds-3 gives.
# Last line: browser-border-image-motion-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-border-image-motion-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-border-image-motion-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-border-image-motion.XXXXXX")}
mkdir -p "$work" || exit 1
failed=0

# Transitions, a quarter of the way: the property, the value before, the value after.
cat > "$work/transition.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>div{transition:all 100s linear;transition-delay:-25s;border:1px solid}</style><body><script>
const P=[['border-image-slice','10','50'],['border-image-slice','0%','100%'],['border-image-slice','10 20% 30 40%','50 60% 70 80%'],['border-image-slice','10 fill','50 fill'],['border-image-width','1px','41px'],['border-image-width','1','5'],['border-image-width','10%','50%'],['border-image-width','1 10px 2 10%','5 50px 6 20px'],['border-image-width','10px auto','50px auto'],['border-image-outset','1px','41px'],['border-image-outset','0','8'],['border-image-outset','0 4px','8 8px'],['border-image-slice','10','50 fill'],['border-image-width','auto','10px'],['border-image-width','1px','1px 2 1px 1px'],['border-image-outset','1','1px']];
const E=P.map(([p,a])=>{const e=document.createElement('div');e.style.setProperty(p,a);document.body.append(e);getComputedStyle(e).getPropertyValue(p);return e});
P.forEach(([p,a,b],i)=>{E[i].style.setProperty(p,b)});
P.forEach(([p,a,b],i)=>{const v=getComputedStyle(E[i]).getPropertyValue(p);console.log('TT '+i+' '+p+' '+v.replace(/\d+\.\d+/g,x=>Math.round(x))+' ['+E[i].getAnimations().map(x=>x.transitionProperty).join()+']')});
// All three on one element, named by their shorthand: none takes another's place.
const d=document.createElement('div');d.style.cssText='transition:border-image 100s linear -25s;border-image-slice:10;border-image-width:1px;border-image-outset:0';document.body.append(d);getComputedStyle(d).borderImageSlice;
d.style.borderImageSlice='50';d.style.borderImageWidth='41px';d.style.borderImageOutset='8';
const s=getComputedStyle(d);console.log('TT 16 three '+[s.borderImageSlice,s.borderImageWidth,s.borderImageOutset].map(v=>v.replace(/\d+\.\d+/g,x=>Math.round(x))).join(' / ')+' ['+d.getAnimations().map(x=>x.transitionProperty).sort().join()+']');
</script>
HTML
cat > "$work/transition.want" <<'WANT'
TT 0 border-image-slice 20 [border-image-slice]
TT 1 border-image-slice 25% [border-image-slice]
TT 2 border-image-slice 20 30% 40 50% [border-image-slice]
TT 3 border-image-slice 20 fill [border-image-slice]
TT 4 border-image-width 11px [border-image-width]
TT 5 border-image-width 2 [border-image-width]
TT 6 border-image-width 20% [border-image-width]
TT 7 border-image-width 2 20px 3 calc(8% + 5px) [border-image-width]
TT 8 border-image-width 20px auto [border-image-width]
TT 9 border-image-outset 11px [border-image-outset]
TT 10 border-image-outset 2 [border-image-outset]
TT 11 border-image-outset 2 5px [border-image-outset]
TT 12 border-image-slice 50 fill []
TT 13 border-image-width 10px []
TT 14 border-image-width 1px 2 1px 1px []
TT 15 border-image-outset 1px []
TT 16 three 20 / 11px / 2 [border-image-outset,border-image-slice,border-image-width]
WANT

# @keyframes and element.animate, a quarter of the way, and additive ones over the element's own value.
cat > "$work/animation.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>div{border:1px solid;animation-duration:100s;animation-timing-function:linear;animation-delay:-25s;animation-play-state:paused}
@keyframes slice{from{border-image-slice:10}to{border-image-slice:50}}
@keyframes fill{from{border-image-slice:10}to{border-image-slice:50 fill}}
@keyframes width{from{border-image-width:1px}to{border-image-width:41px}}
@keyframes outset{from{border-image-outset:0}to{border-image-outset:8}}
@keyframes all{from{border-image-slice:10;border-image-width:1;border-image-outset:1px}to{border-image-slice:50;border-image-width:5;border-image-outset:41px}}
</style><body><script>
const show=(i,label,values)=>console.log('TT '+i+' '+label+' '+values.map(v=>v.replace(/\d+\.\d+/g,x=>Math.round(x))).join(' / '));
const box=css=>{const e=document.createElement('div');e.style.cssText=css;document.body.append(e);return e};
show(0,'slice',[getComputedStyle(box('animation-name:slice')).borderImageSlice]);
show(1,'fill',[getComputedStyle(box('animation-name:fill')).borderImageSlice]);
show(2,'width',[getComputedStyle(box('animation-name:width')).borderImageWidth]);
show(3,'outset',[getComputedStyle(box('animation-name:outset')).borderImageOutset]);
const s=getComputedStyle(box('animation-name:all'));
show(4,'all',[s.borderImageSlice,s.borderImageWidth,s.borderImageOutset]);
const script=(css,frames,composite)=>{const e=box(css);const a=e.animate(frames,{duration:100000,composite:composite||'replace'});a.pause();a.currentTime=25000;return getComputedStyle(e)};
show(5,'animate',[script('',[{borderImageOutset:'1px'},{borderImageOutset:'41px'}]).borderImageOutset]);
show(6,'add outset',[script('border-image-outset:2px',[{borderImageOutset:'10px'},{borderImageOutset:'30px'}],'add').borderImageOutset]);
show(7,'add width',[script('border-image-width:2',[{borderImageWidth:'1'},{borderImageWidth:'5'}],'add').borderImageWidth]);
show(8,'add slice',[script('border-image-slice:5 fill',[{borderImageSlice:'10 fill'},{borderImageSlice:'30 fill'}],'accumulate').borderImageSlice]);
show(9,'add auto',[script('border-image-width:auto',[{borderImageWidth:'10px'},{borderImageWidth:'30px'}],'add').borderImageWidth]);
show(10,'add beside auto',[script('border-image-width:1px auto',[{borderImageWidth:'10px auto'},{borderImageWidth:'30px auto'}],'add').borderImageWidth]);
</script>
HTML
cat > "$work/animation.want" <<'WANT'
TT 0 slice 20
TT 1 fill 10
TT 2 width 11px
TT 3 outset 2
TT 4 all 20 / 2 / 11px
TT 5 animate 11px
TT 6 add outset 17px
TT 7 add width 4
TT 8 add slice 20 fill
TT 9 add auto 15px
TT 10 add beside auto 16px auto
WANT

# Many boxes whose border image moves for some hundred frames: the values of the frames gone by are swept from the shared table.
cat > "$work/frames.html" <<'HTML'
<!doctype html><meta charset=utf-8><style>body{margin:0}div{width:20px;height:20px;border:1px solid;display:inline-block;border-image-width:0px}</style><body><script>
var E=[];for(var i=0;i<50;i++){var d=document.createElement('div');document.body.append(d);E.push(d)}
getComputedStyle(E[0]).borderImageWidth;E.forEach(function(d,i){d.style.transition='border-image-width 4s linear';d.style.borderImageWidth=(10+i)+'px'});
var n=0;function step(){n++;if(performance.now()<4500)requestAnimationFrame(step);else console.log('TT 0 frames '+(n>=200?'many':n)+' '+getComputedStyle(E[0]).borderImageWidth)}requestAnimationFrame(step);
</script>
HTML
cat > "$work/frames.want" <<'WANT'
TT 0 frames many 10px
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
page frames --stats --settle-ms=5000

# Without the sweep every frame of every box would still be in the shared table.
entries=$(tr ' ' '\n' < "$work/frames.log" | sed -n 's/^intern\.entries\.count=//p')
if [ -n "$entries" ] && [ "$entries" -lt 4000 ]; then
	echo "PASS shared values ($entries)"
else
	echo "FAIL shared values (${entries:-none})"
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($work)"
exit 1
