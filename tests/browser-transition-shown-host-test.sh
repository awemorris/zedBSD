#!/bin/sh
# Checks CSS transitions across display: none ancestors, repeated idle toggles,
# mid-transition ancestor hiding, container elements, shadow trees, iframes,
# @starting-style, ::before transitions, and large transition: all trees on the
# Linux host, both with and without --threads.
# Last line: browser-transition-shown-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-transition-shown-host-test.sh [WORK_DIR]
# A browser that finds no font of its own lays no page out: BROWSER_FONT names one for it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-transition-shown-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-transition-shown.XXXXXX") || exit 1
fi
failures=0

# Common JS harness written into each test page: checks opacity samples and
# transition events against expected profiles and prints CASE <name> PASS/FAIL.
write_common_js() {
	cat <<'JS'
const wait = ms => new Promise(r => setTimeout(r, ms));
let t0 = 0;
let ev = [];
function listenOn(target) {
  for (const n of ['transitionrun', 'transitionstart', 'transitionend', 'transitioncancel']) {
    target.addEventListener(n, e => {
      ev.push(n.slice(10) + '@' + Math.round((performance.now() - t0) / 50) * 50);
    });
  }
}
function opOf(el, ps) {
  return parseFloat((el.ownerDocument.defaultView || window).getComputedStyle(el, ps || null).opacity);
}
function hasMid(arr) {
  for (let i = 1; i < arr.length; i++) {
    if (arr[i] > 0.05 && arr[i] < 0.95) return true;
  }
  return false;
}
function evNames() {
  return ev.map(s => s.split('@')[0]).join(',');
}
function checkProfile(label, arr, expect, wantEv) {
  let ok = true;
  if (expect === 'stay1') {
    ok = arr.every(v => v >= 0.99);
  } else if (expect === 'stay0') {
    ok = arr.every(v => v <= 0.01);
  } else if (expect === 'up') {
    ok = arr[0] <= 0.05 && hasMid(arr) && arr[arr.length - 1] >= 0.99;
  } else if (expect === 'down') {
    ok = arr[0] >= 0.95 && hasMid(arr) && arr[arr.length - 1] <= 0.01;
  } else if (expect === 'cancel1') {
    ok = arr[0] <= 0.05 && arr[1] > 0.05 && arr[1] < 0.95 && arr[arr.length - 1] >= 0.99;
  }
  const gotEv = evNames();
  if (wantEv !== null && gotEv !== wantEv) ok = false;
  const vals = arr.map(v => v.toFixed(1)).join(',');
  console.log('CASE ' + label + ' ' + (ok ? 'PASS' : 'FAIL') + ' vals=' + vals + ' ev=' + (ev.join(' ') || 'none'));
}
async function sample(label, el, ps, fn, expect, wantEv, count) {
  ev = [];
  t0 = performance.now();
  fn();
  const arr = [];
  const n = count || 6;
  for (let i = 0; i < n; i++) {
    arr.push(opOf(el, ps));
    await wait(100);
  }
  checkProfile(label, arr, expect, wantEv);
}
JS
}

# Runs one HTML page in both single-thread and --threads modes and verifies all
# expected CASE lines passed and DONE was printed.
run_page() {
	page_name=$1
	settle_ms=$2
	expected_cases=$3
	for mode in "" --threads; do
		tag=${mode:-(one thread)}
		log="$work/$page_name$mode.log"
		timeout 60 "$browser" --run $mode --settle-ms="$settle_ms" ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/$page_name.html" > "$log" 2>&1
		status=$?
		done_seen=$(grep -c '^DONE$' "$log" || true)
		pass_count=$(grep -c '^CASE .* PASS ' "$log" || true)
		fail_lines=$(grep '^CASE .* FAIL ' "$log" || true)
		if [ "$status" -ne 0 ] || [ "$done_seen" -lt 1 ] || [ "$pass_count" -ne "$expected_cases" ] || [ -n "$fail_lines" ]; then
			echo "FAIL: $page_name $tag (exit=$status done=$done_seen pass=$pass_count/$expected_cases log=$log)"
			if [ -n "$fail_lines" ]; then
				printf '%s\n' "$fail_lines" | sed 's/^/  /'
			fi
			failures=$((failures + 1))
		fi
	done
}

# Page 1: display: none parent show/hide with and without prior reads (rows 1, 2, 3).
{
	cat <<'HTML'
<!doctype html><style>
.wrap{display:none}.wrap.on{display:block}
.p{width:100px;height:50px;background:red;opacity:0;transition:opacity .3s linear}.p.on{opacity:1}
</style><div class=wrap id=w><div class=p id=p>x</div></div><script>
HTML
	write_common_js
	cat <<'JS'
listenOn(document);
onload = async () => {
  await wait(300);
  await sample('A-noread', p, null, () => { w.className = 'wrap on'; p.className = 'p on'; }, 'stay1', '');
  await sample('A-close', p, null, () => { w.className = 'wrap'; p.className = 'p'; }, 'stay0', '');
  await sample('B-read-hidden', p, null, () => { opOf(p); w.className = 'wrap on'; p.className = 'p on'; }, 'stay1', '');
  await sample('B-close', p, null, () => { w.className = 'wrap'; p.className = 'p'; }, 'stay0', '');
  await sample('B2-again', p, null, () => { opOf(p); w.className = 'wrap on'; p.className = 'p on'; }, 'stay1', '');
  await sample('B2-close', p, null, () => { w.className = 'wrap'; p.className = 'p'; }, 'stay0', '');
  await sample('C-show-read-class', p, null, () => { w.className = 'wrap on'; opOf(p); p.className = 'p on'; }, 'up', 'run,start,end');
  await sample('C-close', p, null, () => { w.className = 'wrap'; p.className = 'p'; }, 'stay0', '');
  await sample('C2-again', p, null, () => { w.className = 'wrap on'; opOf(p); p.className = 'p on'; }, 'up', 'run,start,end');
  await sample('D-visible-off', p, null, () => { p.className = 'p'; }, 'down', 'run,start,end');
  await sample('D-visible-on', p, null, () => { p.className = 'p on'; }, 'up', 'run,start,end');
  console.log('DONE');
};
</script>
JS
} > "$work/shown-toggle.html"

# Page 2: show -> offsetHeight -> class (1st and 2nd) and mid-transition hide (rows 4, 6).
{
	cat <<'HTML'
<!doctype html><style>
.wrap{display:none}.wrap.on{display:block}
.p{width:100px;height:50px;background:red;opacity:0;transition:opacity .3s linear}.p.on{opacity:1}
</style><div class=wrap id=w><div class=p id=p>x</div></div><script>
HTML
	write_common_js
	cat <<'JS'
listenOn(document);
onload = async () => {
  await wait(300);
  await sample('reflow-1', p, null, () => { w.className = 'wrap on'; w.offsetHeight; p.className = 'p on'; }, 'up', 'run,start,end');
  await sample('hide-1', p, null, () => { w.className = 'wrap'; p.className = 'p'; }, 'stay0', '');
  await sample('reflow-2', p, null, () => { w.className = 'wrap on'; w.offsetHeight; p.className = 'p on'; }, 'up', 'run,start,end');
  await sample('hide-2', p, null, () => { w.className = 'wrap'; p.className = 'p'; }, 'stay0', '');
  await sample('show-read-class', p, null, () => { w.className = 'wrap on'; opOf(p); p.className = 'p on'; }, 'up', 'run,start,end');
  await sample('fade-out', p, null, () => { p.className = 'p'; }, 'down', 'run,start,end');
  await sample('hide-mid', p, null, () => { p.className = 'p on'; setTimeout(() => { w.className = 'wrap'; }, 150); }, 'cancel1', 'run,start,cancel');
  console.log('DONE');
};
</script>
JS
} > "$work/reflow-cancel.html"

# Page 3: repeated idle on/off toggles without listeners or timeline reads (row 5a).
{
	cat <<'HTML'
<!doctype html><style>
.p{width:100px;height:50px;background:red;opacity:0;transition:opacity .3s linear}.p.on{opacity:1}
</style><div class=p id=p>x</div><script>
HTML
	write_common_js
	cat <<'JS'
onload = async () => {
  await wait(300);
  for (let i = 1; i <= 4; i++) {
    await sample('on-' + i, p, null, () => { p.className = 'p on'; }, 'up', null);
    await sample('off-' + i, p, null, () => { p.className = 'p'; }, 'down', null);
  }
  console.log('DONE');
};
</script>
JS
} > "$work/idle-repeat-nolisten.html"

# Page 4: repeated idle on/off toggles with listeners and timeline/getAnimations reads (row 5b).
{
	cat <<'HTML'
<!doctype html><style>
.p{width:100px;height:50px;background:red;opacity:0;transition:opacity .3s linear}.p.on{opacity:1}
</style><div class=p id=p>x</div><script>
HTML
	write_common_js
	cat <<'JS'
listenOn(document);
async function sampleTimeline(label, fn, expect) {
  ev = [];
  t0 = performance.now();
  fn();
  const arr = [];
  for (let i = 0; i < 6; i++) {
    arr.push(opOf(p));
    document.timeline.currentTime;
    p.getAnimations();
    await wait(100);
  }
  checkProfile(label, arr, expect, 'run,start,end');
}
onload = async () => {
  await wait(300);
  for (let i = 1; i <= 4; i++) {
    await sampleTimeline('tl-on-' + i, () => { p.className = 'p on'; }, 'up');
    await sampleTimeline('tl-off-' + i, () => { p.className = 'p'; }, 'down');
  }
  console.log('DONE');
};
</script>
JS
} > "$work/idle-repeat-timeline.html"

# Page 5: keyframes and WAAPI after idle gaps and display: none reveal.
{
	cat <<'HTML'
<!doctype html><style>
@keyframes k{from{margin-left:0}to{margin-left:100px}}
.a{width:50px;height:50px;background:blue}.a.on{animation:k .3s linear}
.wrap{display:none}.wrap.on{display:block}
</style><div class=a id=a></div><div class=wrap id=w><div class=a id=b></div></div><script>
const wait = ms => new Promise(r => setTimeout(r, ms));
let ev = [];
for (const n of ['animationstart', 'animationend', 'animationcancel']) {
  document.addEventListener(n, e => ev.push(n.slice(9)));
}
async function go(name, el, fn, expectMove, wantEv) {
  ev = [];
  document.timeline.currentTime;
  fn();
  const r = [];
  for (let i = 0; i < 6; i++) {
    r.push(Math.round(parseFloat(getComputedStyle(el).marginLeft)));
    document.timeline.currentTime;
    await wait(100);
  }
  let ok = false;
  if (expectMove) {
    ok = r[0] <= 5 && r[1] > 5 && r[1] < 95 && r[2] > 5 && r[2] < 95 && r[5] <= 5;
  } else {
    ok = r.every(v => v <= 5);
  }
  if (wantEv !== null && ev.join(',') !== wantEv) ok = false;
  console.log('CASE ' + name + ' ' + (ok ? 'PASS' : 'FAIL') + ' vals=' + r.join(',') + ' ev=' + (ev.join(',') || 'none'));
}
onload = async () => {
  await wait(900);
  await go('kf-on-1', a, () => { a.className = 'a on'; }, true, 'start,end');
  await wait(900);
  await go('kf-off', a, () => { a.className = 'a'; }, false, '');
  await wait(900);
  await go('kf-on-2', a, () => { a.className = 'a on'; }, true, 'start,end');
  await go('kf-hidden', b, () => { b.className = 'a on'; }, false, '');
  await go('kf-shown', b, () => { w.className = 'wrap on'; }, true, 'start,end');
  await wait(900);
  await go('waapi', a, () => { a.className = 'a'; a.animate([{marginLeft:'0px'},{marginLeft:'100px'}], 300); }, true, '');
  console.log('DONE');
};
</script>
HTML
} > "$work/keyframes-waapi.html"

# Page 6: style.display, <dialog>, popover, <details>, nested hidden, unrelated show, display: contents.
{
	cat <<'HTML'
<!doctype html><style>
.wrap{display:none}.wrap.on{display:block}
.p{width:50px;height:20px;background:red;opacity:0;transition:opacity .3s linear}.p.on{opacity:1}
.contents{display:contents}
</style>
<div id=sw style="display:none"><div class=p id=sp>x</div></div>
<dialog id=dlg><div class=p id=gp>x</div></dialog>
<div popover id=pop><div class=p id=pp>x</div></div>
<details id=dt1><summary>s</summary><div class=p id=dp1>x</div></details>
<details id=dt2><summary>s</summary><div class=p id=dp2>x</div></details>
<div class=wrap id=o1><div class=wrap id=i1><div class=p id=n1>x</div></div></div>
<div class=wrap id=other><div class=p id=otherp>x</div></div>
<div class=p id=vis>x</div>
<div class=wrap id=cw><div class=contents><div class=p id=cp>x</div></div></div>
<script>
HTML
	write_common_js
	cat <<'JS'
listenOn(document);
onload = async () => {
  await wait(200);
  // style.display toggle using empty string and 'none'.
  await sample('styledisp-read', sp, null, () => { opOf(sp); sw.style.display = ''; sp.className = 'p on'; }, 'stay1', '', 5);
  await sample('styledisp-close', sp, null, () => { sw.style.display = 'none'; sp.className = 'p'; }, 'stay0', '', 5);
  await sample('styledisp-show-read-1', sp, null, () => { sw.style.display = ''; opOf(sp); sp.className = 'p on'; }, 'up', 'run,start,end', 5);
  await sample('styledisp-close-2', sp, null, () => { sw.style.display = 'none'; sp.className = 'p'; }, 'stay0', '', 5);
  await sample('styledisp-show-read-2', sp, null, () => { sw.style.display = ''; opOf(sp); sp.className = 'p on'; }, 'up', 'run,start,end', 5);

  // <dialog>: open attribute without focus flush vs show() with read.
  await sample('dlg-attr-read', gp, null, () => { opOf(gp); dlg.open = true; gp.className = 'p on'; }, 'stay1', '', 5);
  await sample('dlg-close-1', gp, null, () => { dlg.close(); gp.className = 'p'; }, 'stay0', '', 5);
  await sample('dlg-show-read', gp, null, () => { dlg.show(); opOf(gp); gp.className = 'p on'; }, 'up', 'run,start,end', 5);
  await sample('dlg-close-2', gp, null, () => { dlg.close(); gp.className = 'p'; }, 'stay0', '', 5);

  // Popover: showPopover() -> read -> class (1st and 2nd time) and hidePopover().
  await sample('pop-show-1', pp, null, () => { pop.showPopover(); opOf(pp); pp.className = 'p on'; }, 'up', 'run,start,end', 5);
  await sample('pop-hide-1', pp, null, () => { pop.hidePopover(); pp.className = 'p'; }, 'stay0', '', 5);
  await sample('pop-show-2', pp, null, () => { pop.showPopover(); opOf(pp); pp.className = 'p on'; }, 'up', 'run,start,end', 5);

  // <details>: open + class without read stays 1.0; open -> read -> class transitions.
  await sample('det-noread', dp1, null, () => { dt1.open = true; dp1.className = 'p on'; }, 'stay1', '', 5);
  await sample('det-open-read', dp2, null, () => { dt2.open = true; opOf(dp2); dp2.className = 'p on'; }, 'up', 'run,start,end', 5);

  // Two hidden ancestors: showing only the outer leaves child hidden.
  await sample('nested-outer-only', n1, null, () => { opOf(n1); o1.className = 'wrap on'; n1.className = 'p on'; }, 'stay1', '', 5);

  // Showing an unrelated ancestor at the same time does not block a visible element's transition.
  await sample('unrelated-sibling', vis, null, () => { other.className = 'wrap on'; vis.className = 'p on'; }, 'up', 'run,start,end', 5);

  // display: contents intermediate parent.
  await sample('contents-read', cp, null, () => { opOf(cp); cw.className = 'wrap on'; cp.className = 'p on'; }, 'stay1', '', 5);
  await sample('contents-close', cp, null, () => { cw.className = 'wrap'; cp.className = 'p'; }, 'stay0', '', 5);
  await sample('contents-show-read', cp, null, () => { cw.className = 'wrap on'; opOf(cp); cp.className = 'p on'; }, 'up', 'run,start,end', 5);

  // Adopted stylesheet toggling opacity after showing parent and reading style.
  const sheet = new CSSStyleSheet();
  document.adoptedStyleSheets = [sheet];
  await sample('adopted-close', sp, null, () => { sw.style.display = 'none'; sp.className = 'p'; }, 'stay0', '', 5);
  await sample('adopted-show-read-rule', sp, null, () => { sw.style.display = ''; opOf(sp); sheet.replaceSync('#sp { opacity: 1; }'); }, 'up', 'run,start,end', 5);
  sheet.replaceSync('');
  document.adoptedStyleSheets = [];

  console.log('DONE');
};
</script>
JS
} > "$work/containers.html"

# Page 7: shadow DOM, @starting-style under shown/hidden ancestors, and ::before transitions.
{
	cat <<'HTML'
<!doctype html><style>
.wrap{display:none}.wrap.on{display:block}
.s{width:50px;height:20px;background:green;opacity:1;transition:opacity .3s linear}
@starting-style{.s{opacity:0}}
.b::before{content:"x";display:block;width:20px;height:20px;opacity:0;transition:opacity .3s linear}
.b.on::before{opacity:1}
</style>
<div id=sh class=wrap></div>
<div class=wrap id=sw><div class=s id=sp>s</div></div>
<div class=wrap id=so><div class=wrap id=si><div class=s id=sn>s</div></div></div>
<div class=wrap id=bw><div class=b id=bp></div></div>
<script>
HTML
	write_common_js
	cat <<'JS'
const sr = sh.attachShadow({mode: 'open'});
sr.innerHTML = '<style>.p{width:50px;height:20px;opacity:0;transition:opacity .3s linear}.p.on{opacity:1}</style><div class=p id=shp>x</div>';
const shp = sr.getElementById('shp');
listenOn(document);
listenOn(sr);
onload = async () => {
  await wait(200);
  // Shadow DOM child under hidden host.
  await sample('shadow-read', shp, null, () => { opOf(shp); sh.className = 'wrap on'; shp.className = 'p on'; }, 'stay1', '', 5);
  await sample('shadow-close', shp, null, () => { sh.className = 'wrap'; shp.className = 'p'; }, 'stay0', '', 5);
  await sample('shadow-show-read', shp, null, () => { sh.className = 'wrap on'; opOf(shp); shp.className = 'p on'; }, 'up', 'run,start,end', 5);

  // @starting-style on child whose hidden parent becomes shown (with and without prior read, and a second reveal).
  await sample('starting-noread', sp, null, () => { sw.className = 'wrap on'; }, 'up', 'run,start,end', 5);
  await sample('starting-hide', sp, null, () => { sw.className = 'wrap'; }, 'stay1', '', 5);
  await sample('starting-readhidden', sp, null, () => { opOf(sp); sw.className = 'wrap on'; }, 'up', 'run,start,end', 5);
  await sample('starting-hide-2', sp, null, () => { sw.className = 'wrap'; }, 'stay1', '', 5);
  await sample('starting-noread-2', sp, null, () => { sw.className = 'wrap on'; }, 'up', 'run,start,end', 5);
  await sample('starting-still-hidden', sn, null, () => { opOf(sn); si.className = 'wrap on'; }, 'stay1', '', 5);

  // ::before transitions across hidden/shown parent (value checks).
  await sample('before-read', bp, '::before', () => { opOf(bp, '::before'); bw.className = 'wrap on'; bp.className = 'b on'; }, 'stay1', null, 5);
  await sample('before-close', bp, '::before', () => { bw.className = 'wrap'; bp.className = 'b'; }, 'stay0', null, 5);
  await sample('before-show-read', bp, '::before', () => { bw.className = 'wrap on'; opOf(bp, '::before'); bp.className = 'b on'; }, 'up', null, 6);
  await sample('before-off', bp, '::before', () => { bp.className = 'b'; }, 'down', null, 6);
  await sample('before-hide-mid', bp, '::before', () => { bp.className = 'b on'; setTimeout(() => { bw.className = 'wrap'; }, 150); }, 'cancel1', null, 6);

  console.log('DONE');
};
</script>
JS
} > "$work/shadow-starting-pseudo.html"

# Page 8: transitions inside an iframe (read-hidden, close, show-read-class x2, reflow, mid-hide).
{
	cat <<'HTML'
<!doctype html><iframe id=fr style="width:400px;height:200px"></iframe><script>
HTML
	write_common_js
	cat <<'JS'
onload = async () => {
  const D = fr.contentDocument;
  const W = fr.contentWindow;
  D.open();
  D.write('<!doctype html><style>.wrap{display:none}.wrap.on{display:block}.p{width:60px;height:30px;background:red;opacity:0;transition:opacity .3s linear}.p.on{opacity:1}</style><div class=wrap id=w><div class=p id=p>x</div></div>');
  D.close();
  const w = D.getElementById('w');
  const p = D.getElementById('p');
  listenOn(D);
  await wait(300);
  await sample('iframe-read-hidden', p, null, () => { opOf(p); w.className = 'wrap on'; p.className = 'p on'; }, 'stay1', '', 5);
  await sample('iframe-close', p, null, () => { w.className = 'wrap'; p.className = 'p'; }, 'stay0', '', 5);
  await sample('iframe-show-read-1', p, null, () => { w.className = 'wrap on'; opOf(p); p.className = 'p on'; }, 'up', 'run,start,end', 5);
  await sample('iframe-close-2', p, null, () => { w.className = 'wrap'; p.className = 'p'; }, 'stay0', '', 5);
  await sample('iframe-show-read-2', p, null, () => { w.className = 'wrap on'; opOf(p); p.className = 'p on'; }, 'up', 'run,start,end', 5);
  await sample('iframe-fade-out', p, null, () => { p.className = 'p'; }, 'down', 'run,start,end', 5);
  await sample('iframe-hide-mid', p, null, () => { p.className = 'p on'; setTimeout(() => { w.className = 'wrap'; }, 150); }, 'cancel1', 'run,start,cancel', 5);
  console.log('DONE');
};
</script>
JS
} > "$work/iframe-shown.html"

# Page 9: 5,000 elements with transition: all, changing class on one element.
{
	cat <<'HTML'
<!doctype html><style>
.item{width:10px;height:10px;opacity:0;transition:all 1.5s linear}.item.on{opacity:1}
</style><div id=root></div><script>
HTML
	write_common_js
	cat <<'JS'
const root = document.getElementById('root');
const parts = [];
for (let i = 0; i < 5000; i++) parts.push('<div class=item id=e' + i + '></div>');
root.innerHTML = parts.join('');
onload = async () => {
  const el = document.getElementById('e2500');
  el.offsetHeight;
  ev = [];
  t0 = performance.now();
  el.className = 'item on';
  const arr = [];
  for (let i = 0; i < 9; i++) {
    arr.push(opOf(el, null));
    await wait(250);
  }
  checkProfile('bulk-5000', arr, 'up', null);
  console.log('DONE');
};
</script>
JS
} > "$work/bulk-5000.html"

run_page shown-toggle 12000 11
run_page reflow-cancel 8000 7
run_page idle-repeat-nolisten 8000 8
run_page idle-repeat-timeline 8000 8
run_page keyframes-waapi 12000 6
run_page containers 18000 21
run_page shadow-starting-pseudo 12000 14
run_page iframe-shown 8000 7
run_page bulk-5000 6000 1

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
