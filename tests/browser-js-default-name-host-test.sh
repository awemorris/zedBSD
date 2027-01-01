#!/bin/sh
# Checks that a function a script names "*default*" keeps the name, and that
# an anonymous default export is named default.
# Last line: browser-js-default-name-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-default-name-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-js-default-name-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1

echo 'export default function () {}' > "$work/one.js"
echo 'export default (class {});' > "$work/two.js"
echo 'export default () => 1;' > "$work/three.js"
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><script>
const o = { '*default*': function () {}, m: { '*default*'() {} }, c: { '*default*': class {} } };
class K { '*default*'() {} static '*default*' = () => 1; }
console.log('CHK own', o['*default*'].name, o.m['*default*'].name, o.c['*default*'].name, new K()['*default*'].name, K['*default*'].name);
</script>
<script type="module">
import one from './one.js';
import two from './two.js';
import three from './three.js';
console.log('CHK export', one.name, two.name, three.name);
one();
console.log('CHK called', one.name);
</script>
HTML
cat > "$work/want" <<'WANT'
CHK own *default* *default* *default* *default* *default*
CHK export default default default
CHK called default
WANT
timeout 60 "$browser" --run --settle-ms=500 "$work/page.html" > "$work/page.out" 2>&1
ran=$?
grep "^CHK" "$work/page.out" > "$work/got"
if [ "$ran" -eq 0 ] && diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
