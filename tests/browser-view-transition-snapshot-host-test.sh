#!/bin/sh
# Checks what a view transition shows and lists: a repeated gradient and a translucent box as they were captured, an animation of the
# page's own at the time a script sets, the animations of all five pseudo-elements, and that a view transition's name makes a stacking
# context and flattens preserve-3d; that the pictures are where the viewport is on a scrolled page and hold the frames' documents, and that
# no animation frame runs while the update callback does; that the pseudo-elements' @keyframes run as a page's own (every property, their
# events, their order, a paused one holding the transition open, none left after it) and that their events wait with the rendering; that a
# box split into columns ends the transition, and that what it captured is not hit where it stands while its pictures are; that a blurred
# inline box in a captured box is blurred in its picture; that a box under a scale, a turned one and one in perspective are captured flat
# and shown by their group where they stood, also in a group an author gives a border and a margin; that a group follows a turn made while
# it shows; and that a captured element stays flat and shown once it has its name no longer.  The pictures keep web font text, shadows and
# blurs, boxes of no width or height, unequal scales and a turned ancestor, the same on the caller's thread and on the view's own threads,
# and a pseudo-element given its own size stretches its picture to it.
# Last line: browser-view-transition-snapshot-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-view-transition-snapshot-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-view-transition-snapshot-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-view-transition-snapshot}
mkdir -p "$work" || exit 1
if BROWSER="$browser" timeout 300 /usr/bin/python3 -I - "$work" <<'PY'
import os, shutil, subprocess, sys

work = sys.argv[1]
browser = os.environ['BROWSER']
# A web font of the repository's, beside the pages.
shutil.copyfile('userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf', os.path.join(work, 'web.ttf'))
shutil.copyfile('userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf', os.path.join(work, 'other.ttf'))
START = '''<script>onload = () => requestAnimationFrame(() => requestAnimationFrame(() => {
let t = document.startViewTransition(() => { %s }); t.ready.then(() => { %s }); }));</script>'''
HOLD = '''html::view-transition-group(*) { animation-duration: 300s; }
html::view-transition-new(*) { animation: unset; opacity: 0; } html::view-transition-old(*) { animation: unset; opacity: 1; }'''
# A name's own animations only, on a box at the corner; the other names' are the user agent's rules, which the cases below take away.
NAMED = ''':root { view-transition-name: unset; } #a { position: absolute; left: 0; top: 0; width: 100px; height: 100px; background: #00f; view-transition-name: a; }
html::view-transition-old(*), html::view-transition-new(*) { animation: unset; } '''
ORDER = '::view-transition,::view-transition-group(a),::view-transition-image-pair(a),::view-transition-old(a),::view-transition-new(a)'
# What is hit while a transition keeps a box's old picture to its right: under the box nothing of it, on the picture the root, and beside it the
# element there.
HOLD_NEW = '''html::view-transition-group(*) { animation-duration: 300s; }
html::view-transition-new(*) { animation: unset; opacity: 1; } html::view-transition-old(*) { animation: unset; opacity: 0; }'''
HITS = '''html::view-transition { pointer-events: none; } html::view-transition-group(*) { pointer-events: auto; }
html::view-transition-group(a) { animation-delay: 300s; } html::view-transition-new(a) { display: none; } html::view-transition-old(a) { animation: unset; opacity: 1; }
#a { position: relative; width: 100px; height: 100px; background: #ff0; view-transition-name: a; } #a.before { left: 200px; } #b { width: 100px; height: 50px; }'''
HIT_BODY = '<div id=a class=before></div><div id=b></div>'
HIT_CHANGE = 'document.getElementById("a").className = "";'
HIT_READY = '''const at = (x, y) => { let e = document.elementFromPoint(x, y); return e.id || e.tagName; };
requestAnimationFrame(() => console.log("hit " + at(20, 20) + " " + at(220, 20) + " " + at(20, 120) + " " +
document.elementsFromPoint(20, 20).map(e => e.id || e.tagName).join()));'''
# The page's name, its style, its body, what the change does, what is done at ready, the pixels looked at, and the lines of the console.
CASES = [
    ('gradient', HOLD + 'html { overflow: hidden; background: #ffc0cb; } div { width: 400px; height: 400px; background: linear-gradient(45deg, transparent 75%, #000 75%) 0 0 / 200px 200px; }',
     '<div></div>', '', '', [(110, 150, 'ffc0cb'), (160, 30, '000000'), (360, 230, '000000'), (310, 350, 'ffc0cb')], ''),
    ('opacity', HOLD + '#a { position: absolute; left: 0; top: 0; width: 100px; height: 100px; background: #00f; opacity: 0.5; view-transition-name: a; } #b { height: 50px; background: #f00; }',
     '<div id=a><div id=b></div></div>', '', '', [(50, 25, 'ff7f7f'), (50, 75, '7f7fff')], ''),
    ('time', ''':root { view-transition-name: unset; } #a { position: absolute; left: 0; top: 0; width: 100px; height: 100px; background: #00f; view-transition-name: a; }
html::view-transition-group(*) { animation: unset; } html::view-transition-old(*) { animation: unset; opacity: 0; } @keyframes move { from { transform: translate(400px); } }
html::view-transition-new(a) { animation: move 1s linear paused; }''',
     '<div id=a></div>', '', 'let l = document.getAnimations(); console.log("names " + l.map(a => a.animationName).join()); l.forEach(a => { a.currentTime = 500; });',
     [(250, 50, '0000ff'), (450, 50, 'ffffff'), (50, 50, 'ffffff')], 'names move'),
    ('list', ''':root::view-transition, :root::view-transition-group(root), :root::view-transition-image-pair(root), :root::view-transition-old(root),
:root::view-transition-new(root) { animation: fade 300s; } @keyframes fade { to { opacity: 0; } }''',
     '', '', 'console.log("count " + document.documentElement.getAnimations({ subtree: true }).length);', [], 'count 5'),
    ('context', '#a { view-transition-name: a; } #a div, #b { position: absolute; left: 0; top: 0; width: 100px; height: 100px; } #a div { z-index: 5; background: #f00; } #b { z-index: 1; background: #0f0; }',
     '<div id=a><div></div></div><div id=b></div>', None, '', [(50, 50, '00ff00')], ''),
    ('flat', '''body { perspective: 1000px; height: 500px; } div { position: absolute; left: 0; top: 0; width: 100px; height: 100px; background: #f00; transform-style: preserve-3d; view-transition-name: a; }
div div { background: #0f0; transform: translateZ(-500px); view-transition-name: none; }''',
     '<div><div></div></div>', None, '', [(5, 5, '00ff00'), (95, 95, '00ff00'), (150, 110, 'ffffff')], ''),
    ('scrolled', HOLD + 'body { height: 3000px; } #a { position: absolute; left: 0; top: 700px; width: 100px; height: 100px; background: #00f; view-transition-name: a; }',
     '<div id=a></div><script>scrollTo(0, 500);</script>', '', '', [(50, 250, '0000ff'), (50, 190, 'ffffff'), (50, 310, 'ffffff')], ''),
    ('frame', HOLD + 'iframe { position: absolute; left: 0; top: 0; width: 100px; height: 100px; border: 0; }',
     '<iframe srcdoc="<style>html { background: #0f0; }</style>"></iframe>', 'document.querySelector("iframe").remove();', '',
     [(50, 50, '00ff00'), (150, 50, 'ffffff')], ''),
    ('waits', HOLD, '', 'requestAnimationFrame(() => console.log("frame " + window.isReady)); return new Promise(r => setTimeout(r, 100));',
     'window.isReady = 1;', [], 'frame 1'),
    ('author', NAMED + 'html::view-transition-group(a) { animation: shift 300s; } @keyframes shift { from, to { margin-left: 100px; color: rgb(1, 2, 3); } }',
     '<div id=a></div><script>document.documentElement.addEventListener("animationstart", e => console.log("start " + e.pseudoElement + " " + e.animationName));</script>',
     '', 'const s = getComputedStyle(document.documentElement, "::view-transition-group(a)"); console.log("style " + s.marginLeft + " " + s.color);',
     [(150, 50, '0000ff'), (50, 50, 'ffffff')], ['style 100px rgb(1, 2, 3)', 'start ::view-transition-group(a) shift']),
    ('order', NAMED + ''':root::view-transition, :root::view-transition-group(a), :root::view-transition-image-pair(a), :root::view-transition-old(a),
:root::view-transition-new(a) { animation: fade 300s; } @keyframes fade { to { opacity: 0.5; } }''', '<div id=a></div>', '',
     'console.log("order " + document.documentElement.getAnimations({ subtree: true }).map(a => a.effect.pseudoElement));', [], 'order ' + ORDER),
    ('paused', '', '<p>x</p>', '',
     'let done = "waiting"; t.finished.then(() => { done = "done"; }); document.getAnimations().forEach(a => { a.pause(); a.currentTime = 1000; }); setTimeout(() => console.log("state " + done), 350);',
     [], 'state waiting'),
    ('ends', '', '<p>x</p>', '', 't.finished.then(() => console.log("left " + document.getAnimations().length));', [], 'left 0'),
    # The root's group has one of the user agent's animations, and each of its two images has two (its fade and its blending).
    ('again', '', '<p>x</p>', '',
     'const u = document.startViewTransition(() => {}); u.ready.then(() => console.log("count " + document.getAnimations().length));', [], 'count 5'),
    # A group's UA animation gives its keyframes, from the old place and size to the new one.
    ('keyframes', NAMED, '<div id=a></div>', 'a.style.left = "200px"; a.style.width = "50px";',
     '''const g = document.getAnimations().find(x => x.effect.pseudoElement === "::view-transition-group(a)");
console.log(g.animationName + " " + g.effect.getKeyframes().map(k => k.offset + " " + k.width + " " + k.transform).join(" / "));''',
     [], '-ua-view-transition-group-anim-a 0 100px matrix(1, 0, 0, 1, 0, 0) / 1 50px matrix(1, 0, 0, 1, 200, 0)'),
    # What is captured with a name is on its group once the transition shows, not while the update callback runs.
    ('captured', NAMED + '#a { mix-blend-mode: multiply; }', '<div id=a></div>',
     'console.log("in " + getComputedStyle(document.documentElement, "::view-transition-group(a)").mixBlendMode);',
     'console.log("ready " + getComputedStyle(document.documentElement, "::view-transition-group(a)").mixBlendMode);', [],
     ['in normal', 'ready multiply']),
    # A name that is no plain identifier.
    ('escaped', ''':root { view-transition-name: none; } #a { width: 100px; height: 100px; view-transition-name: a\\ b\\)\\e9 ; }''', '<div id=a></div>', '',
     'console.log("names " + document.getAnimations().filter(x => x.effect.pseudoElement.startsWith("::view-transition-group")).map(x => x.animationName));',
     [], 'names -ua-view-transition-group-anim-a b)\u00e9'),
    # A named element that changes size while its group moves: the group goes to the new size.
    ('follows', NAMED + 'html::view-transition-group(a) { animation-duration: 1s; animation-timing-function: linear; animation-play-state: paused; }',
     '<div id=a></div>', 'a.style.width = "200px";', 'document.getAnimations().forEach(x => { x.currentTime = 500; }); a.style.width = "300px";',
     [(180, 50, '0000ff'), (220, 50, 'ffffff')], ''),
    # A transition of a frame's document: its names' rules are on its own pseudo-elements' styles.
    ('framed', '', '''<iframe srcdoc="<style>div { width: 50px; view-transition-name: a; }</style><div></div><script>setTimeout(() => {
document.startViewTransition(() => { document.querySelector('div').style.width = '80px'; }).ready.then(() =>
console.log('framed ' + getComputedStyle(document.documentElement, '::view-transition-group(a)').width)); }, 50);</script>"></iframe>''',
     None, '', [], 'framed 80px'),
    # The finished promise's reactions run after the tree is gone and before the next frame.
    ('finished', 'html::view-transition-group(*) { animation-duration: 0s; }', '<p>x</p>', '',
     '''requestAnimationFrame(() => setTimeout(() => { let same = true; requestAnimationFrame(() => { same = false; });
t.finished.then(() => console.log("finished " + same + " " + document.activeViewTransition)); }, 0));''',
     [], 'finished true null'),
    ('blocked', '@keyframes s { from { opacity: 0; } }', '''<div id=a></div><script>let held = 1; onload = () => requestAnimationFrame(() => {
document.startViewTransition(() => new Promise(r => setTimeout(() => { held = 0; r(); }, 150))); a.style.animation = "s 0.01s";
a.onanimationend = () => console.log("end held " + held); });</script>''', None, '', [], 'end held 0'),
    ('fragment', HOLD + '#c { width: 500px; height: 500px; } #a { width: 200px; height: 200px; background: #00f; view-transition-name: a; } #s { height: 950px; }',
     '<div id=c><div id=s></div><div id=a></div></div>', '',
     'requestAnimationFrame(() => document.getElementById("c").style.columns = 2); t.finished.then(() => console.log("finished " + document.documentElement.getAnimations({ subtree: true }).length));',
     [], 'finished 0'),
    # A turn made while the transition shows is on the group: the box's picture is taken without it.
    ('turned-later', HOLD_NEW + 'html::view-transition-group(*) { animation: unset; } #a { position: absolute; left: 200px; top: 200px; width: 100px; height: 100px; background: #00f; view-transition-name: a; }',
     '<div id=a></div>', '', 'requestAnimationFrame(() => { a.style.transform = "rotate(45deg)"; });',
     [(250, 250, '0000ff'), (315, 250, '0000ff'), (205, 205, 'ffffff'), (295, 295, 'ffffff')], ''),
    # A captured element whose name is taken away is still shown by its new picture, and keeps no depth.
    ('removed', HOLD_NEW + '''body { perspective: 1000px; height: 500px; } #a, #a div { position: absolute; left: 0; top: 0; width: 100px; height: 100px; }
#a { background: #f00; transform-style: preserve-3d; } #a.named { view-transition-name: a; } #a div { background: #0f0; transform: translateZ(-500px); }''',
     '<div id=a class=named><div></div></div>', '', 'requestAnimationFrame(() => { a.className = ""; });',
     [(5, 5, '00ff00'), (95, 95, '00ff00'), (150, 110, 'ffffff')], ''),
    ('hit', HITS + ':root { view-transition-name: none; }', HIT_BODY, HIT_CHANGE, HIT_READY, [], 'hit BODY HTML b BODY,HTML'),
    ('hit-root', 'html::view-transition, html::view-transition-group(*) { pointer-events: none; } html::view-transition-group(*) { animation-duration: 300s; }'
     + 'body { margin: 0; } div { width: 100px; height: 100px; }', '<div id=a></div>', '',
     'console.log("at " + document.elementFromPoint(20, 20).tagName);', [], 'at HTML'),
    # A border and a margin an author gives the group of a scaled box grow the group about its middle and leave the picture in place.
    ('origin', HOLD + '#a { position: absolute; left: 100px; top: 100px; width: 100px; height: 100px; background: #00f; transform: scale(2); view-transition-name: a; }'
     + ' html::view-transition-group(a) { border: 10px solid #000; margin: -10px 0 0 -10px; }', '<div id=a></div>', '', '',
     [(55, 150, '0000ff'), (245, 150, '0000ff'), (35, 150, '000000'), (265, 150, '000000'), (25, 150, 'ffffff'), (275, 150, 'ffffff')], ''),
]
failed = 0
for case, style, body, change, ready, points, line in CASES:
    page = os.path.join(work, case + '.html')
    with open(page, 'w') as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body { margin: 0; } %s</style></head><body>%s%s</body></html>'
                  % (style, body, '' if change is None else START % (change, ready)))
    picture = os.path.join(work, case + '.ppm')
    # The tree follows its boxes as the view draws it; a view of its own threads draws every frame.
    options = ['--threads'] if case in ('fragment', 'turned-later', 'removed') else []
    ran = subprocess.run([browser, '--run', '--settle-ms=400', '--width=800', '--height=600', '--output=' + picture] + options + [page],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60, text=True)
    lines = line if isinstance(line, list) else [line]
    if ran.returncode != 0 or any(want not in ran.stdout for want in lines):
        failed = 1
        print('FAIL %s: status %d, %r' % (case, ran.returncode, ran.stdout[-300:]))
        continue
    with open(picture, 'rb') as data:
        pixels = data.read()[-800 * 600 * 3:]
    for x, y, want in points:
        at = (y * 800 + x) * 3
        got = pixels[at:at + 3]
        if max(abs(a - b) for a, b in zip(got, bytes.fromhex(want))) > 2:
            failed = 1
            print('FAIL %s at %d,%d: %s, not %s' % (case, x, y, got.hex(), want))
# A positioned inline box's blur inside a captured box is in its picture: held, it looks as the page without a transition does.
BLURRED = '''#a { width: 100px; height: 100px; background: #808080; overflow-clip-margin: 40px; contain: paint; view-transition-name: a; }
#c { position: relative; left: 100px; top: 100px; color: #90ee90; background: #006400; filter: blur(30px); }'''
pictures = []
for case, script in (('blur-still', ''), ('blur', START % ('document.getElementById("a").remove();', ''))):
    page = os.path.join(work, case + '.html')
    with open(page, 'w') as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body { margin: 0; } %s %s</style></head><body><div id=a><span id=c>INLINE</span></div>%s</body></html>'
                  % (HOLD, BLURRED, script))
    picture = os.path.join(work, case + '.ppm')
    ran = subprocess.run([browser, '--run', '--settle-ms=400', '--width=800', '--height=600', '--output=' + picture, page],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60, text=True)
    if ran.returncode != 0:
        failed = 1
        print('FAIL %s: status %d, %r' % (case, ran.returncode, ran.stdout[-300:]))
        continue
    with open(picture, 'rb') as data:
        pictures.append(data.read()[-800 * 600 * 3:])
if len(pictures) == 2:
    differ = sum(1 for a, b in zip(*pictures) if abs(a - b) > 2)
    if differ:
        failed = 1
        print('FAIL blur: %d values differ from the still page' % differ)
# A box its transform or an ancestor's puts elsewhere looks, held in its group by either picture, as the page without a transition does:
# only the edges may round apart (some of the colour values of a box of this size).
NAMED_A = '#a { width: 100px; height: 100px; background: #00f; view-transition-name: a; } #a div { width: 30px; height: 30px; background: #f00; }'
PLACED = [
    ('scaled', '#o { transform: scale(2); transform-origin: 0 0; }', '<div id=o><div id=a><div></div></div></div>'),
    ('scaled-about', '#o { margin: 200px; width: 100px; transform: scale(0.5); }', '<div id=o><div id=a><div></div></div></div>'),
    ('turned', '#a { margin: 100px; transform: rotate(30deg); }', '<div id=a><div></div></div>'),
    ('seen', 'body { perspective: 500px; height: 500px; } #a { margin: 100px; transform: rotateY(60deg); }', '<div id=a><div></div></div>'),
    ('stretched', '#o { width: 100px; transform: scale(2, 0.5); transform-origin: 0 0; }', '<div id=o><div id=a><div></div></div></div>'),
    ('turned-ancestor', '#o { margin: 100px; width: 100px; transform: rotate(30deg); }', '<div id=o><div id=a><div></div></div></div>'),
    ('empty', '#a { width: 0; } #b { width: 100px; height: 0; view-transition-name: b; } #c { width: 100px; height: 100px; background: #0f0; }',
     '<div id=a></div><div id=b></div><div id=c></div>'),
    ('font', '@font-face { font-family: Web; src: url(web.ttf); } #a { width: 300px; height: 60px; background: #fff; color: #000; font: 40px Web; }',
     '<div id=a>Web font</div>'),
    ('shadow', '#a { margin: 40px; box-shadow: 10px 10px 8px #000; } #a div { filter: blur(3px); }', '<div id=a><div></div></div>'),
]
def shown(case, page, options):
    picture = os.path.join(work, case + '.ppm')
    ran = subprocess.run([browser, '--run', '--settle-ms=400', '--width=800', '--height=600', '--output=' + picture] + options + [page],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60, text=True)
    if ran.returncode != 0:
        print('FAIL %s: status %d, %r' % (case, ran.returncode, ran.stdout[-300:]))
        return None
    with open(picture, 'rb') as data:
        return data.read()[-800 * 600 * 3:]


def write(case, style, body, held):
    page = os.path.join(work, case + '.html')
    with open(page, 'w') as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body { margin: 0; } %s %s %s</style></head><body>%s%s</body></html>'
                  % (held or '', NAMED_A, style, body, '' if held is None else START % ('', '')))
    return page


for case, style, body in PLACED:
    still = shown(case, write(case, style, body, None), [])
    for which, held in (('old', HOLD), ('new', HOLD_NEW)):
        page = write(case, style, body, held)
        direct = shown(case, page, [])
        threaded = shown(case, page, ['--threads'])
        if still is None or direct is None or threaded is None:
            failed = 1
            break
        # The caller's thread and the view's own threads draw the same picture, and it is the still page's.
        differ = sum(1 for a, b in zip(direct, threaded) if a != b)
        if differ:
            failed = 1
            print('FAIL %s with the %s picture: the threads draw %d values otherwise' % (case, which, differ))
        differ = sum(1 for a, b in zip(still, direct) if abs(a - b) > 2)
        if differ > 1200:
            failed = 1
            print('FAIL %s with the %s picture: %d values differ from the still page' % (case, which, differ))
# The old picture keeps its web font once the page has given it up or put another in its place.
FONT = ('<style id=f>@font-face { font-family: Web; src: url(web.ttf); }</style><style>#a { width: 300px; height: 60px; background: #fff; color: #000; '
        'font: 40px Web; view-transition-name: a; }</style><div id=a>Web font</div><p id=p style="font: 40px Web; margin: 0">%s</p>')
still = shown('font-kept', write('font-kept', '', FONT % '', None), [])
for case, change in (('font-gone', 'f.remove();'), ('font-other', 'f.textContent = "@font-face { font-family: Web; src: url(other.ttf); }";')):
    page = os.path.join(work, case + '.html')
    with open(page, 'w') as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body { margin: 0; } %s #p { display: none; }</style></head><body>%s%s</body></html>'
                  % (HOLD, FONT % 'x', START % (change, '')))
    for options in ([], ['--threads']):
        got = shown(case, page, options)
        differ = -1 if got is None or still is None else sum(1 for a, b in zip(still, got) if abs(a - b) > 2)
        if differ:
            failed = 1
            print('FAIL %s %s: %d values differ from the old page' % (case, options, differ))
# A pseudo-element given its own size stretches the old picture to it (the group keeps the box's place).
SIZED = HOLD + 'html::view-transition-old(a) { width: 200px; height: 50px; }'
page = write('sized', '', '<div id=a><div></div></div>', SIZED)
for options in ([], ['--threads']):
    pixels = shown('sized', page, options)
    if pixels is None:
        failed = 1
        continue
    for x, y, want in [(40, 10, 'ff0000'), (80, 10, '0000ff'), (180, 40, '0000ff'), (40, 30, '0000ff'), (180, 60, 'ffffff')]:
        at = (y * 800 + x) * 3
        got = pixels[at:at + 3]
        if max(abs(a - b) for a, b in zip(got, bytes.fromhex(want))) > 2:
            failed = 1
            print('FAIL sized %s at %d,%d: %s, not %s' % (options, x, y, got.hex(), want))
sys.exit(failed)
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
