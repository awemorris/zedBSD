#!/bin/sh
# Checks close requests: Escape closes popovers, dialogs and CloseWatchers one group at a time (the last made first), a canceled
# keydown asks nothing, a canceled cancel holds Escape back once, watchers made with no action of the user's close together,
# and CloseWatcher's and dialog's own methods.
# Last line: browser-close-watcher-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-close-watcher-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-close-watcher-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-close-watcher.XXXXXX")}
mkdir -p "$work" || exit 1
failed=0

# The style that puts each button at a place the steps click.
cat > "$work/style.css" <<'CSS'
body{margin:0}
button{position:absolute;width:80px;height:30px;margin:0;padding:0}
[popover]{position:fixed;inset:auto;margin:0;width:200px;height:80px}
dialog{position:fixed;left:10px;top:120px;margin:0;width:300px;height:150px}
CSS

# run NAME STEPS WANT...: the page $work/NAME.html is driven by STEPS, and the lines "@ ..." it writes are WANT in order.
run() {
	name_of=$1
	steps=$2
	shift 2
	want=$(printf '%s\n' "$@")
	got=$(timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 --steps="$steps" "$work/$name_of.html" 2>&1 | grep '^@ ')
	if [ "$got" = "$want" ]; then
		echo "PASS $name_of"
	else
		echo "FAIL $name_of"
		echo "--- got"; echo "$got"; echo "--- want"; echo "$want"
		failed=1
	fi
}

# The page's common head: state() writes what is open after each release of a key or a button.
page() {
	printf '<!DOCTYPE html><meta charset="utf-8"><link rel="stylesheet" href="style.css"><body>\n' > "$work/$1.html"
	cat >> "$work/$1.html"
}

page popovers <<'HTML'
<button id="b1" popovertarget="p1" style="left:10px;top:10px">1</button>
<div id="p1" popover style="left:10px;top:60px"><button id="b2" popovertarget="p2" style="left:10px;top:10px">2</button></div>
<div id="p2" popover style="left:10px;top:200px">two</div>
<script>
function o(e) { return e.matches(':popover-open') ? 1 : 0; }
function state() { setTimeout(function () { console.log('@ ' + o(p1) + o(p2)); }, 0); }
addEventListener('keyup', state, true);
addEventListener('pointerup', state, true);
</script>
HTML
run popovers 'click:30,20;click:30,80;key:Escape;key:Escape;key:Escape' '@ 10' '@ 11' '@ 10' '@ 00' '@ 00'

page dialog <<'HTML'
<button id="go" style="left:10px;top:10px">open</button>
<dialog id="d"><button id="inner" popovertarget="p" style="left:10px;top:10px">in</button><div id="p" popover style="left:10px;top:10px">over</div></dialog>
<script>
go.onclick = function () { d.showModal(); };
var log = [];
d.addEventListener('cancel', function (e) { log.push('cancel' + e.cancelable); });
function state() { setTimeout(function () { console.log('@ ' + (d.open ? 1 : 0) + (p.matches(':popover-open') ? 1 : 0) + ' ' + log.join()); log = []; }, 0); }
addEventListener('keyup', state, true);
addEventListener('pointerup', state, true);
</script>
HTML
run dialog 'click:30,20;click:30,135;key:Escape;key:Escape' '@ 10 ' '@ 11 ' '@ 10 ' '@ 00 canceltrue'

page keydown <<'HTML'
<button id="go" style="left:10px;top:10px">open</button>
<dialog id="d">d</dialog>
<script>
go.onclick = function () { d.showModal(); };
var keep = true;
addEventListener('keydown', function (e) { if (keep && e.key === 'Escape') { e.preventDefault(); keep = false; } });
function state() { setTimeout(function () { console.log('@ ' + (d.open ? 1 : 0)); }, 0); }
addEventListener('keyup', state, true);
addEventListener('pointerup', state, true);
</script>
HTML
run keydown 'click:30,20;key:Escape;key:Escape' '@ 1' '@ 1' '@ 0'

page cancel <<'HTML'
<button id="go" style="left:10px;top:10px">open</button>
<dialog id="d">d</dialog>
<script>
go.onclick = function () { d.showModal(); };
var log = [];
d.addEventListener('cancel', function (e) { log.push('cancel' + e.cancelable); e.preventDefault(); });
function state() { setTimeout(function () { console.log('@ ' + (d.open ? 1 : 0) + ' ' + log.join()); log = []; }, 0); }
addEventListener('keyup', state, true);
addEventListener('pointerup', state, true);
</script>
HTML
run cancel 'click:30,20;key:Escape;key:Escape' '@ 1 ' '@ 1 canceltrue' '@ 0 cancelfalse'

page watchers <<'HTML'
<script>
var log = [];
[1, 2, 3].forEach(function (i) { var w = new CloseWatcher(); w.onclose = function () { log.push(i); }; });
addEventListener('keyup', function () { setTimeout(function () { console.log('@ ' + log.join()); log = []; }, 0); }, true);
</script>
HTML
run watchers 'key:Escape;key:Escape' '@ 3,2,1' '@ '

page methods <<'HTML'
<dialog id="dl">d</dialog><dialog id="dm" closedby="any">m</dialog>
<script>
function out(label, v) { console.log('@ ' + label + ' ' + v); }
out('closedBy', [dl.closedBy, dm.closedBy, (dl.closedBy = 'CLOSEREQUEST', dl.closedBy), (dl.closedBy = 'zz', dl.closedBy), (dl.showModal(), dl.closedBy)].join());
dl.close();
dl.showModal();
dl.requestClose('q');
out('requestClose', [dl.open, dl.returnValue].join());
out('surface', [CloseWatcher.length, typeof CloseWatcher.prototype.requestClose, 'oncancel' in CloseWatcher.prototype, String(new CloseWatcher())].join());
function watch(run) {
	var w = new CloseWatcher(), r = [];
	w.oncancel = function (e) { r.push('cancel' + e.cancelable); };
	w.onclose = function () { r.push('close'); };
	run(w, r);
	w.destroy();
	return r.join();
}
out('requested', watch(function (w) { w.requestClose(); w.requestClose(); }));
out('closed', watch(function (w) { w.close(); }));
out('destroyed', watch(function (w) { w.destroy(); w.close(); }));
var a = new AbortController(), w = new CloseWatcher({ signal: a.signal }), r = [];
w.onclose = function () { r.push('close'); };
a.abort();
w.requestClose();
out('aborted', r.join());
out('prevented', watch(function (w, r) { w.oncancel = function (e) { e.preventDefault(); r.push('c' + e.defaultPrevented); }; w.requestClose(); }));
try { new CloseWatcher({ signal: 1 }); out('signal', 'made'); } catch (e) { out('signal', e.name); }
</script>
HTML
run methods 'key:z' '@ closedBy none,any,closerequest,none,closerequest' '@ requestClose false,q' '@ surface 0,function,true,[object CloseWatcher]' \
	'@ requested canceltrue,close' '@ closed close' '@ destroyed ' '@ aborted ' '@ prevented ctrue' '@ signal TypeError'

if [ $failed = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
