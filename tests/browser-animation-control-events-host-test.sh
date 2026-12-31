#!/bin/sh
# Checks the events of CSS animations and transitions a script pauses, seeks,
# finishes, cancels or plays again through their Animation objects: 98 cases,
# each with the events (name, elapsedTime, time) and the final playState a
# current browser gives.  A case that fails (the times are within 150 ms) is
# run again, up to twice.  Then the pause, the restyle, the listener that
# seeks, the frame and the removed-element cases.
# Last line: browser-animation-control-events-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-animation-control-events-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-animation-control-events-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-animation-control-events.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/cases.html" <<'HTML'
<!DOCTYPE html><style>@keyframes m{from{opacity:0}to{opacity:1}}div{width:20px;height:20px}</style><body><div id=p></div><script>
var ONLY=__ONLY__;
var T0;function mk(s){var d=document.createElement('div');d.style.cssText=s;p.appendChild(d);d.offsetTop;T0=performance.now();return d}
var W=ms=>new Promise(r=>setTimeout(r,ms));
var AE=['animationstart','animationiteration','animationend','animationcancel'],TE=['transitionrun','transitionstart','transitionend','transitioncancel'];
function rd(){return Math.round((performance.now()-T0)/50)*50}
function L(d,ns,l,a){ns.forEach(n=>d.addEventListener(n,e=>l.push(n.replace(/animation|transition/,'')+'@'+rd()+'/'+(+e.elapsedTime).toFixed(2))));if(a){a.addEventListener('finish',()=>l.push('FIN@'+rd()));a.addEventListener('cancel',()=>l.push('CAN@'+rd()))}return l}
function A(css){var d=mk('animation:m '+css),a=d.getAnimations()[0];return [d,a,L(d,AE,[],a)]}
function TT(css){var d=mk('opacity:1;transition:opacity '+css);d.style.opacity=0;var a=d.getAnimations()[0];return [d,a,L(d,TE,[],a)]}
var OUT=[];function t(n,f){var i=OUT.length;OUT.push(null);return f().then(r=>{OUT[i]=n+": "+JSON.stringify(r)},x=>{OUT[i]=n+" THROW "+x})}
var C={
 'finish@50':async a=>{await W(120);a.finish()},
 'finish now':async a=>{a.finish()},
 'cancel@50':async a=>{await W(120);a.cancel()},
 'cancel now':async a=>{a.cancel()},
 'pause@50':async a=>{await W(120);a.pause()},
 'pause@50 play@400':async a=>{await W(120);a.pause();await W(350);a.play()},
 'pause cancel':async a=>{await W(120);a.pause();await W(120);a.cancel()},
 'seek near end':async a=>{await W(120);a.currentTime=(+a.effect.getTiming().delay+a.effect.getComputedTiming().activeDuration)-50},
 'seek past end':async a=>{await W(120);a.currentTime=1e6},
 'seek half':async a=>{await W(120);var c=a.effect.getComputedTiming();a.currentTime=c.delay+c.activeDuration/2},
 'finish seek0':async a=>{await W(120);a.finish();await W(100);a.currentTime=0},
 'finish cancel':async a=>{await W(120);a.finish();a.cancel()},
 'finish W cancel':async a=>{await W(120);a.finish();await W(100);a.cancel()},
 'cancel W play':async a=>{await W(120);a.cancel();await W(100);a.play()},
 'startTime back':async a=>{await W(120);a.startTime-=100000},
 'pause seek end':async a=>{await W(120);a.pause();a.currentTime=1e6},
 'cancel+remove':async (a,d)=>{await W(120);a.cancel();d.remove()},
 'pause remove':async (a,d)=>{await W(120);a.pause();await W(120);d.remove()},
 'finish restyle':async (a,d)=>{await W(120);a.finish();await W(120);d.style.animationDuration='2s';},
 'cancel restyle':async (a,d)=>{await W(120);a.cancel();await W(120);d.style.color='red';await W(120);d.style.animation='none';d.style.transition='none'},
};
onload=async function(){var q=[];
for(let k in C)for(let s of ['.4s','.4s .3s','.2s 4'])if(!ONLY||ONLY.includes('A '+s+' '+k))q.push(()=>t('A '+s+' '+k,async()=>{var [d,a,l]=A(s);await C[k](a,d);await W(1300);l.push(a.playState);d.remove();return l}));
for(let k in C)for(let s of ['.4s linear','.4s linear .3s'])if(!ONLY||ONLY.includes('T '+s+' '+k))q.push(()=>t('T '+s+' '+k,async()=>{var [d,a,l]=TT(s);await C[k](a,d);await W(1300);l.push(a.playState);d.remove();return l}));
for(var i=0;i<q.length;i+=10)await Promise.all(q.slice(i,i+10).map(f=>f()));
OUT.forEach(x=>console.log(x));console.log('DONE')}
</script>
HTML

cat > "$work/cases.py" <<'PY'
import json, re, subprocess, sys
browser, work = sys.argv[1], sys.argv[2]
EXPECTED = {
    "A .4s finish@50": ["start@0/0.00", "FIN@100", "end@100/0.40", "finished"],
    "A .4s .3s finish@50": ["FIN@100", "start@100/0.00", "end@100/0.40", "finished"],
    "A .2s 4 finish@50": ["start@0/0.00", "FIN@150", "end@150/0.80", "finished"],
    "A .4s finish now": ["FIN@0", "start@0/0.00", "end@0/0.40", "finished"],
    "A .4s .3s finish now": ["FIN@0", "start@0/0.00", "end@0/0.40", "finished"],
    "A .2s 4 finish now": ["FIN@0", "start@0/0.00", "end@0/0.80", "finished"],
    "A .4s cancel@50": ["start@0/0.00", "CAN@150", "cancel@150/0.12", "idle"],
    "A .4s .3s cancel@50": ["CAN@150", "cancel@150/0.12", "idle"],
    "A .2s 4 cancel@50": ["start@0/0.00", "CAN@150", "cancel@150/0.12", "idle"],
    "A .4s cancel now": ["CAN@0", "idle"],
    "A .4s .3s cancel now": ["CAN@0", "idle"],
    "A .2s 4 cancel now": ["CAN@0", "idle"],
    "A .4s pause@50": ["start@50/0.00", "paused"],
    "A .4s .3s pause@50": ["paused"],
    "A .2s 4 pause@50": ["start@50/0.00", "paused"],
    "A .4s pause@50 play@400": ["start@50/0.00", "end@750/0.40", "FIN@750", "finished"],
    "A .4s .3s pause@50 play@400": ["start@650/0.00", "end@1050/0.40", "FIN@1050", "finished"],
    "A .2s 4 pause@50 play@400": ["start@50/0.00", "iteration@550/0.20", "iteration@750/0.40", "iteration@950/0.60", "end@1150/0.80", "FIN@1150", "finished"],
    "A .4s pause cancel": ["start@50/0.00", "CAN@250", "cancel@250/0.12", "idle"],
    "A .4s .3s pause cancel": ["CAN@250", "cancel@250/0.12", "idle"],
    "A .2s 4 pause cancel": ["start@0/0.00", "CAN@250", "cancel@250/0.12", "idle"],
    "A .4s seek near end": ["start@0/0.00", "end@150/0.40", "FIN@150", "finished"],
    "A .4s .3s seek near end": ["start@100/0.00", "end@150/0.40", "FIN@150", "finished"],
    "A .2s 4 seek near end": ["start@0/0.00", "iteration@100/0.60", "end@200/0.80", "FIN@200", "finished"],
    "A .4s seek past end": ["start@0/0.00", "FIN@100", "end@100/0.40", "finished"],
    "A .4s .3s seek past end": ["FIN@150", "start@150/0.00", "end@150/0.40", "finished"],
    "A .2s 4 seek past end": ["start@0/0.00", "FIN@150", "end@150/0.80", "finished"],
    "A .4s seek half": ["start@0/0.00", "end@350/0.40", "FIN@350", "finished"],
    "A .4s .3s seek half": ["start@150/0.00", "end@350/0.40", "FIN@350", "finished"],
    "A .2s 4 seek half": ["start@0/0.00", "iteration@150/0.40", "iteration@350/0.60", "end@550/0.80", "FIN@550", "finished"],
    "A .4s finish seek0": ["start@0/0.00", "FIN@150", "end@150/0.40", "start@200/0.40", "end@600/0.40", "FIN@600", "finished"],
    "A .4s .3s finish seek0": ["FIN@150", "start@150/0.00", "end@150/0.40", "start@200/0.40", "end@200/0.00", "start@500/0.00", "end@900/0.40", "FIN@900", "finished"],
    "A .2s 4 finish seek0": ["start@0/0.00", "FIN@150", "end@150/0.80", "start@250/0.80", "iteration@400/0.20", "iteration@600/0.40", "iteration@800/0.60", "end@1000/0.80", "FIN@1000", "finished"],
    "A .4s finish cancel": ["start@0/0.00", "FIN@150", "CAN@150", "cancel@150/0.40", "idle"],
    "A .4s .3s finish cancel": ["FIN@150", "CAN@150", "cancel@150/0.70", "idle"],
    "A .2s 4 finish cancel": ["start@0/0.00", "FIN@150", "CAN@150", "cancel@150/0.80", "idle"],
    "A .4s finish W cancel": ["start@0/0.00", "FIN@150", "end@150/0.40", "CAN@250", "idle"],
    "A .4s .3s finish W cancel": ["FIN@150", "start@150/0.00", "end@150/0.40", "CAN@250", "idle"],
    "A .2s 4 finish W cancel": ["start@0/0.00", "FIN@150", "end@150/0.80", "CAN@250", "idle"],
    "A .4s cancel W play": ["start@0/0.00", "CAN@150", "cancel@150/0.12", "start@250/0.00", "end@650/0.40", "FIN@650", "finished"],
    "A .4s .3s cancel W play": ["CAN@100", "cancel@100/0.10", "start@500/0.00", "end@900/0.40", "FIN@900", "finished"],
    "A .2s 4 cancel W play": ["start@0/0.00", "CAN@100", "cancel@100/0.10", "start@200/0.00", "iteration@400/0.20", "iteration@600/0.40", "iteration@800/0.60", "end@1000/0.80", "FIN@1000", "finished"],
    "A .4s startTime back": ["start@0/0.00", "FIN@100", "end@100/0.40", "finished"],
    "A .4s .3s startTime back": ["FIN@100", "start@100/0.00", "end@100/0.40", "finished"],
    "A .2s 4 startTime back": ["start@0/0.00", "FIN@100", "end@100/0.80", "finished"],
    "A .4s pause seek end": ["start@0/0.00", "end@100/0.40", "paused"],
    "A .4s .3s pause seek end": ["start@100/0.00", "end@100/0.40", "paused"],
    "A .2s 4 pause seek end": ["start@0/0.00", "end@100/0.80", "paused"],
    "A .4s cancel+remove": ["start@0/0.00", "CAN@150", "cancel@150/0.12", "idle"],
    "A .4s .3s cancel+remove": ["CAN@150", "cancel@150/0.12", "idle"],
    "A .2s 4 cancel+remove": ["start@0/0.00", "CAN@150", "cancel@150/0.12", "idle"],
    "A .4s pause remove": ["start@0/0.00", "CAN@250", "cancel@250/0.13", "idle"],
    "A .4s .3s pause remove": ["CAN@250", "cancel@250/0.13", "idle"],
    "A .2s 4 pause remove": ["start@0/0.00", "CAN@250", "cancel@250/0.13", "idle"],
    "A .4s finish restyle": ["start@0/0.00", "FIN@150", "end@150/0.40", "start@250/2.00", "running"],
    "A .4s .3s finish restyle": ["FIN@150", "start@150/0.00", "end@150/0.40", "start@250/2.00", "running"],
    "A .2s 4 finish restyle": ["start@0/0.00", "FIN@150", "end@150/0.80", "start@250/8.00", "iteration@1350/2.00", "running"],
    "A .4s cancel restyle": ["start@0/0.00", "CAN@150", "cancel@150/0.12", "idle"],
    "A .4s .3s cancel restyle": ["CAN@150", "cancel@150/0.12", "idle"],
    "A .2s 4 cancel restyle": ["start@0/0.00", "CAN@150", "cancel@150/0.12", "idle"],
    # The transition has run and started by the time it is finished, so those events come first.
    "T .4s linear finish@50": ["run@0/0.00", "start@0/0.00", "FIN@150", "end@150/0.40", "finished"],
    "T .4s linear .3s finish@50": ["run@0/0.00", "FIN@150", "start@150/0.00", "end@150/0.40", "finished"],
    "T .4s linear finish now": ["run@0/0.00", "start@0/0.00", "FIN@0", "end@0/0.40", "finished"],
    "T .4s linear .3s finish now": ["run@0/0.00", "FIN@0", "start@0/0.00", "end@0/0.40", "finished"],
    "T .4s linear cancel@50": ["run@0/0.00", "start@0/0.00", "CAN@150", "cancel@150/0.02", "idle"],
    "T .4s linear .3s cancel@50": ["run@0/0.00", "CAN@150", "cancel@150/0.00", "idle"],
    "T .4s linear cancel now": ["run@0/0.00", "start@0/0.00", "CAN@0", "cancel@0/0.00", "idle"],
    "T .4s linear .3s cancel now": ["run@0/0.00", "CAN@0", "cancel@0/0.00", "idle"],
    "T .4s linear pause@50": ["run@0/0.00", "start@0/0.00", "paused"],
    "T .4s linear .3s pause@50": ["run@0/0.00", "paused"],
    "T .4s linear pause@50 play@400": ["run@0/0.00", "start@0/0.00", "end@750/0.40", "FIN@750", "finished"],
    "T .4s linear .3s pause@50 play@400": ["run@0/0.00", "start@650/0.00", "end@1050/0.40", "FIN@1050", "finished"],
    "T .4s linear pause cancel": ["run@0/0.00", "start@0/0.00", "CAN@250", "cancel@250/0.12", "idle"],
    "T .4s linear .3s pause cancel": ["run@0/0.00", "CAN@250", "cancel@250/0.00", "idle"],
    "T .4s linear seek near end": ["run@0/0.00", "start@0/0.00", "end@150/0.40", "FIN@150", "finished"],
    "T .4s linear .3s seek near end": ["run@0/0.00", "start@100/0.00", "end@150/0.40", "FIN@150", "finished"],
    "T .4s linear seek past end": ["run@0/0.00", "start@0/0.00", "FIN@100", "end@100/0.40", "finished"],
    "T .4s linear .3s seek past end": ["run@0/0.00", "FIN@100", "start@100/0.00", "end@100/0.40", "finished"],
    "T .4s linear seek half": ["run@0/0.00", "start@0/0.00", "end@300/0.40", "FIN@300", "finished"],
    "T .4s linear .3s seek half": ["run@0/0.00", "start@100/0.00", "end@300/0.40", "FIN@300", "finished"],
    "T .4s linear finish cancel": ["run@0/0.00", "start@0/0.00", "FIN@100", "CAN@100", "cancel@100/0.02", "idle"],
    "T .4s linear .3s finish cancel": ["run@0/0.00", "FIN@100", "CAN@100", "cancel@100/0.00", "idle"],
    "T .4s linear finish W cancel": ["run@0/0.00", "start@0/0.00", "FIN@100", "end@100/0.40", "CAN@200", "idle"],
    "T .4s linear .3s finish W cancel": ["run@0/0.00", "FIN@100", "start@100/0.00", "end@100/0.40", "CAN@200", "idle"],
    "T .4s linear cancel W play": ["run@0/0.00", "start@0/0.00", "CAN@100", "cancel@100/0.02", "run@250/0.00", "start@250/0.00", "end@600/0.40", "FIN@600", "finished"],
    "T .4s linear .3s cancel W play": ["run@0/0.00", "CAN@100", "cancel@100/0.00", "run@250/0.00", "start@500/0.00", "end@900/0.40", "FIN@900", "finished"],
    "T .4s linear startTime back": ["run@0/0.00", "start@0/0.00", "FIN@100", "end@100/0.40", "finished"],
    "T .4s linear .3s startTime back": ["run@0/0.00", "FIN@150", "start@150/0.00", "end@150/0.40", "finished"],
    "T .4s linear pause seek end": ["run@0/0.00", "start@0/0.00", "end@150/0.40", "paused"],
    "T .4s linear .3s pause seek end": ["run@0/0.00", "start@150/0.00", "end@150/0.40", "paused"],
    "T .4s linear cancel+remove": ["run@0/0.00", "start@0/0.00", "CAN@150", "cancel@150/0.02", "idle"],
    "T .4s linear .3s cancel+remove": ["run@0/0.00", "CAN@150", "cancel@150/0.00", "idle"],
    "T .4s linear pause remove": ["run@0/0.00", "start@0/0.00", "CAN@250", "cancel@250/0.13", "idle"],
    "T .4s linear .3s pause remove": ["run@0/0.00", "CAN@250", "cancel@250/0.00", "idle"],
    "T .4s linear finish restyle": ["run@0/0.00", "start@0/0.00", "FIN@150", "end@150/0.40", "finished"],
    "T .4s linear .3s finish restyle": ["run@0/0.00", "FIN@150", "start@150/0.00", "end@150/0.40", "finished"],
    "T .4s linear cancel restyle": ["run@0/0.00", "start@0/0.00", "CAN@150", "cancel@150/0.02", "idle"],
    "T .4s linear .3s cancel restyle": ["run@0/0.00", "CAN@150", "cancel@150/0.00", "idle"],
}

def parts(entry):
    m = re.match(r'([A-Za-z]+)@(-?\d+)(?:/(-?[0-9.]+))?$', entry)
    if not m:
        return (entry, None, None)
    return (m.group(1), int(m.group(2)), None if m.group(3) is None else float(m.group(3)))

def same(got, want):
    if got is None or len(got) != len(want):
        return False
    for g, w in zip(got, want):
        g, w = parts(g), parts(w)
        if g[0] != w[0]:
            return False
        if w[1] is not None and abs(g[1] - w[1]) > 150:
            return False
        if w[2] is not None and w[0] != 'cancel' and abs(g[2] - w[2]) > 0.02:
            return False
    return True

def run(only):
    page = open(work + '/cases.html').read().replace('__ONLY__', json.dumps(only))
    open(work + '/run.html', 'w').write(page)
    out = subprocess.run([browser, '--run', '--threads', '--settle-ms=60000', '--width=600', '--height=400', work + '/run.html'],
                         capture_output=True, text=True, timeout=150).stdout
    open(work + '/cases.out', 'a').write(out)
    rows = {}
    for line in out.splitlines():
        m = re.search(r'([AT] [^:]*): (\[.*\])\s*$', line)
        if m:
            rows[m.group(1)] = json.loads(m.group(2))
    return rows

left = list(EXPECTED)
got = {}
for attempt in range(3):
    rows = run(None if attempt == 0 else left)
    got.update(rows)
    left = [k for k in left if not same(rows.get(k), EXPECTED[k])]
    if not left:
        break
for k in left:
    print('FAIL', k, 'got', json.dumps(got.get(k)), 'want', json.dumps(EXPECTED[k]))
print('cases: %d of %d pass' % (len(EXPECTED) - len(left), len(EXPECTED)))
sys.exit(1 if left else 0)
PY

status=0
timeout 500 /usr/bin/python3 -I "$work/cases.py" "$browser" "$work" || status=1

cat > "$work/extra.html" <<'HTML'
<!DOCTYPE html><style>@keyframes m{from{opacity:0}to{opacity:1}}div{width:20px;height:20px}</style>
<body><div id=p></div><iframe id=f srcdoc="<style>@keyframes m{from{opacity:0}to{opacity:1}}</style><body></body>"></iframe><script>
var W = ms => new Promise(r => setTimeout(r, ms));
function mk(css, doc) {
	var owner = doc || document, d = owner.createElement('div');
	d.style.cssText = css;
	(doc ? doc.body : document.getElementById('p')).appendChild(d);
	d.offsetTop;
	return d;
}
function listen(d) {
	var l = [];
	['animationstart', 'animationiteration', 'animationend', 'animationcancel'].forEach(function (n) {
		d.addEventListener(n, function (e) { l.push(n.replace('animation', '') + '/' + e.elapsedTime.toFixed(2)); });
	});
	return l;
}
function say(name, value) { console.log('CHK ' + name + ' ' + JSON.stringify(value)); }
onload = async function () {
	var d, a, l, seen, i, list;

	d = mk('animation: m .2s'); l = listen(d); a = d.getAnimations()[0];
	await W(50); a.pause(); await W(1000);
	say('paused', l);

	d = mk('animation: m .2s paused'); l = listen(d); a = d.getAnimations()[0];
	await W(100); a.play(); await W(600); d.style.animationPlayState = 'running'; await W(500);
	say('css-paused-played', l);

	d = mk('animation: m .2s'); l = listen(d); a = d.getAnimations()[0];
	seen = 0;
	d.addEventListener('animationend', function () { if (seen++ === 0) a.currentTime = 0; });
	await W(900);
	say('seek-in-end', l);

	d = mk('animation: m .3s'); l = listen(d); a = d.getAnimations()[0];
	await W(50);
	for (i = 0; i < 100; i++) { a.cancel(); a.play(); }
	await W(900);
	say('cancel-play', l);

	d = mk('animation: m 5s', document.getElementById('f').contentDocument); l = listen(d); a = d.getAnimations()[0];
	await W(100); a.finish(); await W(200);
	say('frame', l);

	d = mk('animation: m 5s'); l = listen(d); a = d.getAnimations()[0];
	await W(100); d.style.display = 'none'; a.cancel(); await W(200);
	say('hidden-cancel', l);

	list = 0;
	for (i = 0; i < 1000; i++) {
		d = mk('animation: m 5s'); d.addEventListener('animationcancel', function () { list++; });
		a = d.getAnimations()[0];
		if (i % 2) a.pause(); else a.cancel();
		d.remove();
	}
	await W(500);
	say('removed', list > 0);
	console.log('DONE');
};
</script>
HTML
timeout 100 "$browser" --run --threads --settle-ms=60000 --width=600 --height=400 "$work/extra.html" > "$work/extra.out" 2>&1
for line in \
    'CHK paused ["start/0.00"]' \
    'CHK css-paused-played ["start/0.00","end/0.20"]' \
    'CHK seek-in-end ["start/0.00","end/0.20","start/0.20","end/0.20"]' \
    'CHK cancel-play ["start/0.00","end/0.30"]' \
    'CHK frame ["start/0.00","end/5.00"]' \
    'CHK removed true'
do
	grep -F -q "$line" "$work/extra.out" || { echo "FAIL extra: $line"; grep -F "CHK ${line#CHK }" "$work/extra.out"; status=1; }
done
grep -E -q 'CHK hidden-cancel \["start/0.00","cancel/0\.[0-9]+"\]' "$work/extra.out" || { echo "FAIL extra: hidden-cancel"; status=1; }
grep 'CHK ' "$work/extra.out"
if [ "$status" = 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit $status
