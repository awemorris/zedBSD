#!/bin/sh
# Checks that the HTML parser refuses to insert a node as a descendant of
# itself (preventing infinite loops when inline scripts mutate ancestor
# relationships during adoption agency or foster parenting; HTML Standard
# section 13.2.6.1 and DOM Standard section 4.2.3 pre-insert).
# Last line: browser-parser-cycle-guard-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-parser-cycle-guard-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-parser-cycle-guard}
name=browser-parser-cycle-guard-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

run_case() {
	label=$1
	html=$2
	want=$3
	printf '%s' "$html" > "$work/$label.html"
	timeout 5 "$browser" --run --settle-ms=200 "$work/$label.html" > "$work/$label.out" 2>&1
	rc=$?
	if [ "$rc" -ne 0 ]; then
		echo "FAIL $label (exit $rc)"
		failed=1
		return
	fi
	/usr/bin/python3 - "$work/$label.out" "$label" "$want" <<'PY' || failed=1
import sys

got = []
with open(sys.argv[1], 'r', encoding='utf-8', errors='replace') as f:
	for line in f:
		i = line.find('CHK ')
		if i >= 0:
			got.append(line[i:].strip())

want = sys.argv[3]
if got == [want]:
	print('PASS', sys.argv[2])
	sys.exit(0)
print('FAIL', sys.argv[2], 'got:', repr(got), 'want:', repr([want]))
sys.exit(1)
PY
}

run_case cyc1 '<!DOCTYPE html><body><div id=o><b id=b><p id=p><script>o.remove();p.append(b)</script></b>x</p></div>y<script>console.log("CHK",document.body.innerHTML.replace(/<script[^]*?<.script>/g,"S"))</script>' 'CHK yS/g,"S"))</script>'
run_case cyc2 '<!DOCTYPE html><body><div id=o><b id=b><p id=p><script>document.body.append(p);p.append(o)</script></b>x</p></div>y<script>console.log("CHK",document.body.innerHTML.replace(/<script[^]*?<.script>/g,"S"))</script>' 'CHK yS/g,"S"))</script>'
run_case cyc3 '<!DOCTYPE html><body><b id=b><p id=p><i id=i><script>document.body.append(i);i.append(b)</script></b>x</i></p>y<script>console.log("CHK",document.body.innerHTML.replace(/<script[^]*?<.script>/g,"S"))</script>' 'CHK <i id="i">S<b id="b"></b></i><p id="p"><b id="b"></b><i id="i">x</i></p>yS/g,"S"))</script>'
run_case cyc4 '<!DOCTYPE html><body><a id=a><div id=d><script>document.body.append(d);d.append(a)</script></a>x</div>y<script>console.log("CHK",document.body.innerHTML.replace(/<script[^]*?<.script>/g,"S"))</script>' 'CHK <div id="d"><a id="a">S<a id="a"></a></a>x</div>yS/g,"S"))</script>'
run_case cyc5 '<!DOCTYPE html><body><table id=t><tr id=r><td id=c><b id=b><script>document.body.append(b);b.append(t)</script></b>x</td>zz</table>y<script>console.log("CHK",document.body.innerHTML.replace(/<script[^]*?<.script>/g,"S"))</script>' 'CHK <b id="b">Szz<table id="t"><tbody><tr id="r"><td id="c">x</td></tr></tbody></table></b>yS/g,"S"))</script>'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
