#!/bin/sh
# Checks UA default cursor values for HTML form controls and labels
# per HTML Standard Rendering section.
# Also verifies author cursor override (control) and post-render type/style mutation.
# Last line: browser-ua-control-cursor-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-ua-control-cursor-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-ua-control-cursor}
name=browser-ua-control-cursor-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
#ov { cursor: crosshair; }
</style><body>
<button id=btn>b</button>
<select id=sel><option>1</select>
<textarea id=ta></textarea>
<label id=lab><span id=labtxt>l</span></label>
<button id=ov>o</button>
<input id=dinp disabled>
<textarea id=dta disabled></textarea>
<fieldset disabled><input id=finp><textarea id=fta></textarea></fieldset>
<div id=inputs></div>
<script>
var types = ['text','password','search','tel','url','email','number','submit','button','reset','image','checkbox','radio','hidden','file','color','range','date','datetime-local','month','week','time'];
var box = document.getElementById('inputs');
var out = [];
for (var i = 0; i < types.length; i++) {
	var el = document.createElement('input');
	el.type = types[i];
	box.appendChild(el);
	out.push(types[i] + ':' + getComputedStyle(el).cursor);
}
console.log('CHK inputs', out.join(' '));
var ids = ['btn', 'sel', 'ta', 'lab', 'labtxt', 'ov', 'dinp', 'dta', 'finp', 'fta'];
console.log('CHK controls', ids.map(function (id) { return id + ':' + getComputedStyle(document.getElementById(id)).cursor; }).join(' '));
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<input id=inp type=text>
<button id=b>b</button>
<script>
setTimeout(function () {
	var inp = document.getElementById('inp');
	var b = document.getElementById('b');
	inp.type = 'checkbox';
	b.style.cursor = 'pointer';
	console.log('DYN', getComputedStyle(inp).cursor, getComputedStyle(b).cursor);
}, 300);
</script>
</body>
HTML

timeout 30 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/test.out" 2>&1 || {
	echo "$name: FAIL (run test)"
	exit 1
}
timeout 30 "$browser" --run --settle-ms=800 "$work/dyn.html" > "$work/dyn.out" 2>&1 || {
	echo "$name: FAIL (run dyn)"
	exit 1
}

/usr/bin/python3 - "$work/test.out" "$work/dyn.out" <<'PY'
import sys

def lines(path, prefix):
	out = []
	with open(path, 'r', encoding='utf-8', errors='replace') as f:
		for line in f:
			i = line.find(prefix)
			if i >= 0:
				out.append(line[i:].strip())
	return out

got = lines(sys.argv[1], 'CHK ')
want = [
	'CHK inputs text:text password:text search:text tel:text url:text email:text number:text submit:default button:default reset:default image:pointer checkbox:default radio:default hidden:default file:default color:default range:default date:default datetime-local:default month:default week:default time:default',
	'CHK controls btn:default sel:default ta:text lab:default labtxt:default ov:crosshair dinp:default dta:default finp:default fta:default',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN default pointer']

ok = True
if got != want:
	ok = False
	for a, b in zip(got, want):
		if a != b:
			print('MISMATCH got:', a, '| want:', b)
	if len(got) != len(want):
		print('COUNT got:', len(got), 'want:', len(want))
if dyn != want_dyn:
	ok = False
	print('DYN got:', dyn, '| want:', want_dyn)
sys.exit(0 if ok else 1)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
