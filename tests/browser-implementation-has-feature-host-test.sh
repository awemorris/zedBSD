#!/bin/sh
# Checks DOMImplementation.hasFeature: always true, for any arguments and none,
# without reading them, on every document's implementation; a borrowed call on
# another object is a TypeError.
# Last line: browser-implementation-has-feature-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-implementation-has-feature-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-implementation-has-feature}
name=browser-implementation-has-feature-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/index.html" <<'EOT'
<!doctype html><meta charset=utf-8><script>
var i = document.implementation, f = i.hasFeature, refused = '';
try { f.call({}, 'Core', '2.0'); } catch (e) { refused = e.name; }
console.log('SAY ' + [i.hasFeature('http://www.w3.org/TR/SVG11/feature#Image', '1.1'), i.hasFeature(), i.hasFeature('no such', '9'),
  i.hasFeature({ toString() { throw 1; } }), i.createHTMLDocument('').implementation.hasFeature('Core', null), f.length, refused,
  Object.keys(DOMImplementation.prototype).indexOf('hasFeature') >= 0].join());
</script>
EOT

got=$(timeout 60 "$browser" --run "file://$work/index.html" 2>&1 | sed -n 's/^SAY //p')
want='true,true,true,true,true,0,TypeError,true'
if [ "$got" = "$want" ]; then
	echo "$name: PASS"
	exit 0
fi
echo "got  $got"
echo "want $want"
echo "$name: FAIL"
exit 1
