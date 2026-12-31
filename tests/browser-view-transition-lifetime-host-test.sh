#!/bin/sh
# Takes the sheets a view transition's pseudo-elements are styled by away while the transition is shown, and reads the styles after
# it: the user agent's rules of the names replaced (the named element changes size) and let go (the transition is skipped), the
# page's own rules on those pseudo-elements rewritten, removed, adopted and replaced, a frame with a transition of its own removed or
# given another document, and the whole page left.  Best run with a browser built with AddressSanitizer
# (MIKUSCAPE_LINUX_SANITIZE=address); a sanitizer's report fails the case.
# Last line: browser-view-transition-lifetime-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-view-transition-lifetime-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-view-transition-lifetime-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-view-transition-lifetime}
mkdir -p "$work" || exit 1
if BROWSER="$browser" timeout 900 /usr/bin/python3 -I - "$work" <<'PY'
import os, subprocess, sys

work = sys.argv[1]
browser = os.environ['BROWSER']
# A box with a name of its own; its group moves for 300 s, at a linear rate so that the middle of it is the middle of the two sizes.
STYLE = ''':root { view-transition-name: unset; } body { margin: 0; } #a { width: 100px; height: 100px; background: #00f; view-transition-name: a; }
html::view-transition-group(*) { animation-duration: 300s; animation-timing-function: linear; }'''
START = '''<script>const G = '::view-transition-group(a)';
const read = (w, d) => w.getComputedStyle(d.documentElement, G);
const groupOf = d => d.getAnimations().find(x => x.effect.pseudoElement === G);
const keys = e => e.getKeyframes().map(k => k.width + ' ' + k.transform).join(' / ');
const frames = () => new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)));
const churn = () => { let kept = []; for (let i = 0; i < 50000; i++) { let o = { s: 'n' + i, l: [i] }; if (i %% 97 === 0) kept.push(o); } return kept.length; };
onload = async () => { await frames(); %s };</script>'''
# The case's name, its style, its body, its script, the lines the console has, and the ways it is run.
CASES = []
BOTH = ('plain', 'threads')

# The names' rules are made again at each change of size: the keyframes and the animation read before are read after.  The tree
# follows its boxes as the view draws it, so only the view with its threads, which draws every frame, runs this one.
CASES.append(('replaced', STYLE, '<div id=a></div>', '''
let t = document.startViewTransition(() => { a.style.width = '200px'; });
await t.ready;
let g = groupOf(document);
g.pause(); g.currentTime = 150000;
console.log('first ' + read(window, document).width + ' ' + keys(g.effect));
for (let size of [300, 400, 500, 600]) {
    a.style.width = size + 'px';
    await frames();
    churn();
    console.log('then ' + read(window, document).width + ' ' + g.effect.getKeyframes()[1].width);
}''', ['first 150px 100px matrix(1, 0, 0, 1, 0, 0) / 200px matrix(1, 0, 0, 1, 0, 0)', 'then 200px 300px',
       'then 250px 400px', 'then 300px 500px', 'then 350px 600px'], ('threads',)))

# The rules go with the transition; what was taken from them is read after.
CASES.append(('skipped', STYLE, '<div id=a></div>', '''
let t = document.startViewTransition(() => { a.style.width = '200px'; });
await t.ready;
let g = groupOf(document);
let style = read(window, document);
g.pause(); g.currentTime = 150000;
console.log('shown ' + style.width);
await frames();
t.skipTransition();
await t.finished;
await frames();
churn();
g.effect.getKeyframes();
console.log('after ' + document.getAnimations().filter(x => x.effect.pseudoElement).length + ' [' + style.width + '] ' + read(window, document).transform);
let u = document.startViewTransition(() => { a.style.width = '300px'; });
await u.ready;
let h = groupOf(document);
h.pause(); h.currentTime = 150000;
console.log('again ' + read(window, document).width);''', ['shown 150px', 'after 0 [auto] none', 'again 250px'], BOTH))

# The page's own rules on the pseudo-elements, rewritten, removed, adopted, replaced and deleted while the transition is shown.
CASES.append(('author', STYLE, '''<style id=s>html::view-transition-group(a) { --w: 7px; margin-left: var(--w); font-family: "Some Family", serif;
grid-template-columns: [left] 10px [right]; grid-template-areas: "x"; color: color(display-p3 1 0 0); cursor: url(none.png), auto;
counter-reset: c 1; animation: shift 300s; } @keyframes shift { from, to { padding-left: var(--w); } }</style><div id=a></div>''', '''
let t = document.startViewTransition(() => { a.style.width = '200px'; });
await t.ready;
let old = read(window, document);
let g = groupOf(document);
const line = label => { let v = read(window, document); console.log(label + ' ' + v.marginLeft + ' ' + v.paddingLeft + ' ' + v.fontFamily + ' ' +
    v.gridTemplateColumns + ' ' + v.counterReset); };
line('written');
await frames();
s.textContent = 'html::view-transition-group(a) { margin-left: 9px; }';
line('rewritten');
await frames();
churn();
s.remove();
line('removed');
await frames();
let sheet = new CSSStyleSheet();
sheet.replaceSync('html::view-transition-group(a) { margin-left: 11px; font-family: Other; }');
document.adoptedStyleSheets = [sheet];
line('adopted');
await frames();
sheet.replaceSync('html::view-transition-group(a) { margin-left: 13px; }');
line('replaced');
await frames();
sheet.deleteRule(0);
line('deleted');
await frames();
document.adoptedStyleSheets = [];
churn();
g.effect.getKeyframes();
void old.marginLeft; void old.fontFamily; void old.gridTemplateColumns;
line('none');''', ['written 7px 7px "Some Family", serif', 'rewritten 9px', 'removed 0px', 'adopted 11px', 'replaced 13px', 'deleted 0px',
                   'none 0px'], BOTH))

FRAME = '''<iframe id=f srcdoc="<style>body { margin: 0; } #a { width: 50px; height: 50px; view-transition-name: a; }
html::view-transition-group(*) { animation-duration: 300s; animation-timing-function: linear; }</style><div id=a></div>"></iframe>'''
# A frame's own transition: a second one takes the first one's place, so the rules of the frame's names are replaced.  The frame has
# to be drawn before its animations are there.
FRAME_START = '''let w = f.contentWindow, d = f.contentDocument;
const inner = () => new Promise(r => w.requestAnimationFrame(() => w.requestAnimationFrame(r)));
let first = d.startViewTransition(() => { d.getElementById('a').style.width = '80px'; });
await first.ready;
await inner();
let held = groupOf(d);
console.log('first ' + read(w, d).width + ' ' + keys(held.effect));
let t = d.startViewTransition(() => { d.getElementById('a').style.width = '90px'; });
await t.ready;
await inner();
let g = groupOf(d);
let style = read(w, d);
held.effect.getKeyframes(); churn();
console.log('shown ' + style.width + ' ' + keys(g.effect));
'''
SHOWN = ['first 80px 50px matrix(1, 0, 0, 1, 0, 0) / 80px matrix(1, 0, 0, 1, 0, 0)',
         'shown 90px 80px matrix(1, 0, 0, 1, 0, 0) / 90px matrix(1, 0, 0, 1, 0, 0)']
# A frame whose transition is shown is removed, and what was read of it is read again.
CASES.append(('frame-removed', STYLE, FRAME, FRAME_START + '''f.remove();
g.effect.getKeyframes(); void style.width; read(w, d).width; d.getAnimations();
await frames();
churn();
await frames();
g.effect.getKeyframes(); void style.width; read(w, d).width;
console.log('gone ' + document.querySelector('iframe'));''', SHOWN + ['gone null'], BOTH))

# The same frame given another document.
CASES.append(('frame-navigated', STYLE, FRAME, FRAME_START + '''f.onload = async () => {
    await frames();
    churn();
    g.effect.getKeyframes(); void style.width; read(w, d).width;
    console.log('next ' + f.contentDocument.body.textContent);
};
f.srcdoc = 'second';''', SHOWN + ['next second'], BOTH))

# The frame is removed between the capture of the old state and the new one.
CASES.append(('frame-in-callback', STYLE, FRAME, '''let d = f.contentDocument, w = f.contentWindow;
let t = d.startViewTransition(() => { f.remove(); });
t.ready.catch(() => {}); t.finished.catch(() => {});
await new Promise(r => setTimeout(r, 100));
read(w, d).width; d.getAnimations();
await frames();
churn();
console.log('gone ' + document.querySelector('iframe'));''', ['gone null'], BOTH))

# The page is left while its transition and its frame's are shown.
CASES.append(('left', STYLE, '<div id=a></div>' + FRAME, FRAME_START + '''let u = document.startViewTransition(() => { a.style.width = '200px'; });
await u.ready;
await frames();
console.log('top ' + read(window, document).transform);
location.href = 'next.html';''', SHOWN + ['top matrix(1, 0, 0, 1, 0, 0)', 'arrived'], BOTH))

with open(os.path.join(work, 'next.html'), 'w') as out:
    out.write('<!DOCTYPE html><html><body><script>onload = () => console.log("arrived");</script></body></html>')
failed = 0
environment = dict(os.environ)
environment.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
for case, style, body, script, lines, ways in CASES:
    page = os.path.join(work, case + '.html')
    with open(page, 'w') as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>%s</style></head><body>%s%s</body></html>' % (style, body, START % script))
    # Once on the program's own thread, once with the view's threads (which draws every frame).
    for way in ways:
        options = ['--threads'] if way == 'threads' else []
        ran = subprocess.run([browser, '--run', '--settle-ms=4000', '--follow=1', '--width=800', '--height=600'] + options + [page],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300, text=True, env=environment)
        missing = [want for want in lines if want not in ran.stdout]
        if ran.returncode != 0 or missing or 'Sanitizer' in ran.stdout:
            failed = 1
            print('FAIL %s (%s): status %d, missing %r, %r' % (case, way, ran.returncode, missing, ran.stdout[-3000:]))
sys.exit(failed)
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
