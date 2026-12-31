#!/bin/sh
# Checks the fonts of a worker: fonts.ready of a worker that lays nothing out is released once a FontFace its script added is in,
# also when the script adds it after its own end, and the text of an OffscreenCanvas is measured with it then.
# Last line: browser-worker-fonts-ready-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-worker-fonts-ready-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-worker-fonts-ready-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-worker-fonts.XXXXXX")}
mkdir -p "$work" || exit 1
cp userland/desktop/fonts/unifont/unifont_jp-15.0.06.ttf "$work/face.ttf" || exit 1

cat > "$work/now.js" <<'JS'
async function run() {
  var context = new OffscreenCanvas(100, 50).getContext('2d'), face = new FontFace('Added', "url('face.ttf')"), before;
  context.font = '64px Added';
  if (measured) before = context.measureText('iiii').width;
  face.load();
  self.fonts.add(face);
  await self.fonts.ready;
  postMessage(face.status + ' ' + self.fonts.status + ' ' + context.measureText('iiii').width + ' ' + (before !== 128));
}
var measured = false;
run();
JS
sed 's/^run();$/Promise.resolve().then(run);/' "$work/now.js" > "$work/after.js"
sed 's/^run();$/measured = true; setTimeout(run, 50);/' "$work/now.js" > "$work/measured.js"
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><script>
(async function () {
  for (var name of ['now', 'after', 'measured'])
    await new Promise(function (next) { new Worker(name + '.js').onmessage = function (e) { console.log('@ ' + name + ' ' + e.data); next(); }; });
})();
</script>
HTML
got=$(timeout 60 "$browser" --run --threads --settle-ms=4000 "$work/page.html" 2>&1 | grep '^@ ')
want='@ now loaded loaded 128 true
@ after loaded loaded 128 true
@ measured loaded loaded 128 true'
if [ "$got" = "$want" ]; then
	echo "$name: PASS"
	exit 0
fi
echo "--- got"; echo "$got"; echo "--- want"; echo "$want"
echo "$name: FAIL"
exit 1
