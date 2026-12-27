#!/bin/sh
# Checks that an HTML <embed> loading an HTML child document runs child timers,
# renders visibly, fires pagehide and stops child timers on removal, blocks
# parent window load until the child finishes loading, and reloads when src
# changes.
# Last line: browser-embed-html-document-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-embed-html-document-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-embed-html-document-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-embed-html-document.XXXXXX") || exit 1
fi

cat > "$work/child1.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<body style="margin:0;background:rgb(255,0,0);width:100px;height:60px">
<script>
console.log('CHILD1_RUN');
var n = 0;
setInterval(function() {
	n++;
	console.log('CHILD1_TICK ' + n);
}, 80);
window.addEventListener('pagehide', function() {
	console.log('CHILD1_PAGEHIDE');
});
</script>
</body>
HTML

cat > "$work/child2.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<body style="margin:0;background:rgb(0,180,0);width:100px;height:60px">
<script>
console.log('CHILD2_RUN');
</script>
</body>
HTML

cat > "$work/page_life.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<body style="margin:0;background:white">
<embed id="e" type="text/html" src="child1.html" width="100" height="60">
<script>
var e = document.getElementById('e');
e.addEventListener('load', function() { console.log('EMBED_LOAD'); });
window.addEventListener('load', function() {
	console.log('PARENT_LOAD');
	setTimeout(function() {
		e.remove();
		console.log('EMBED_REMOVED');
	}, 360);
});
</script>
</body>
HTML

cat > "$work/page_reload.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<body style="margin:0;background:white">
<embed id="e" type="text/html" src="child1.html" width="100" height="60">
<script>
window.addEventListener('load', function() {
	setTimeout(function() {
		document.getElementById('e').setAttribute('src', 'child2.html');
	}, 80);
});
</script>
</body>
HTML

"$browser" --run --settle-ms=900 "$work/page_life.html" > "$work/life.out" 2>&1 || {
	echo "browser-embed-html-document-host-test: FAIL (life run)"
	exit 1
}
"$browser" --render --settle-ms=200 --width=120 --height=80 --output="$work/life.ppm" "$work/page_life.html" >/dev/null 2>&1 || {
	echo "browser-embed-html-document-host-test: FAIL (life render)"
	exit 1
}
"$browser" --run --settle-ms=400 "$work/page_reload.html" > "$work/reload.out" 2>&1 || {
	echo "browser-embed-html-document-host-test: FAIL (reload run)"
	exit 1
}
"$browser" --render --settle-ms=400 --width=120 --height=80 --output="$work/reload.ppm" "$work/page_reload.html" >/dev/null 2>&1 || {
	echo "browser-embed-html-document-host-test: FAIL (reload render)"
	exit 1
}

python3 - "$work/life.out" "$work/life.ppm" "$work/reload.out" "$work/reload.ppm" <<'PY' || { echo "browser-embed-html-document-host-test: FAIL"; exit 1; }
import sys
life = [l.strip() for l in open(sys.argv[1]).read().splitlines()]
reload_out = open(sys.argv[3]).read()

def first_idx(lines, token):
    for i, l in enumerate(lines):
        if token in l:
            return i
    return -1

i_run = first_idx(life, 'CHILD1_RUN')
i_load = first_idx(life, 'PARENT_LOAD')
i_hide = first_idx(life, 'CHILD1_PAGEHIDE')
i_rem = first_idx(life, 'EMBED_REMOVED')
ticks_before = [l for l in life[:i_rem] if 'CHILD1_TICK ' in l] if i_rem > 0 else []
ticks_after = [l for l in life[i_rem + 1:] if 'CHILD1_TICK ' in l] if i_rem > 0 else []

assert i_run >= 0 and i_load > i_run, f'parent load did not wait for child: {life}'
assert len(ticks_before) >= 2, f'child timer did not tick: {life}'
assert i_hide >= 0, f'pagehide did not fire: {life}'
assert len(ticks_after) == 0, f'child timer kept ticking after removal: {ticks_after}'
assert 'CHILD1_RUN' in reload_out and 'CHILD2_RUN' in reload_out, f'src change did not reload: {reload_out}'

def px(path, x, y):
    with open(path, 'rb') as f:
        f.readline()
        l = f.readline()
        while l.startswith(b'#'):
            l = f.readline()
        w, h = map(int, l.split())
        f.readline()
        d = f.read()
    i = (y * w + x) * 3
    return (d[i], d[i+1], d[i+2])

p1 = px(sys.argv[2], 30, 30)
p2 = px(sys.argv[4], 30, 30)
assert p1 == (255, 0, 0), f'child1 did not render red: {p1}'
assert p2 == (0, 180, 0), f'child2 did not render green after src change: {p2}'
PY
echo "browser-embed-html-document-host-test: PASS"
