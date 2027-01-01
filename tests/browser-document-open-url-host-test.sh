#!/bin/sh
# Checks the URL and the canvas of an iframe's blank document that the page's
# script writes: it has the page's URL without the fragment, one the script only
# changes stays about:blank, and a written one is opaque in an iframe of the
# other color scheme (the answers are those of Chromium 156).
# Last line: browser-document-open-url-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-document-open-url-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-document-open-url-host-test
work=${1:-$root/build/tmp/browser-document-open-url}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!doctype html><style>body { margin: 0 } iframe { border: 0; width: 60px; height: 40px; display: block; color-scheme: dark } html { background: #88f }</style>
<iframe id=opened></iframe><iframe id=written></iframe><iframe id=changed></iframe><iframe id=string srcdoc=s></iframe><iframe id=outer srcdoc='<iframe id=inner></iframe>'></iframe>
<script>
const page = location.href;
location.hash = 'part';
const tell = (name, w) => console.log(name + ' ' + [w.document.URL, w.location.href, w.document.baseURI].map(u => u === page ? 'page' : u.startsWith(page) ? 'page#' : u).join(' '));
opened.contentDocument.open(); opened.contentDocument.write('x'); opened.contentDocument.close();
tell('opened', opened.contentWindow);
written.contentDocument.write('y'); written.contentDocument.close();
tell('written', written.contentWindow);
changed.contentDocument.body.textContent = 'z';
tell('changed', changed.contentWindow);
onload = () => {
    string.contentDocument.open(); string.contentDocument.close();
    tell('string', string.contentWindow);
    const script = outer.contentDocument.createElement('script');
    script.textContent = 'inner.contentDocument.write("x"); inner.contentDocument.close()';
    outer.contentDocument.body.append(script);
    console.log('inner ' + outer.contentWindow[0].document.URL);
};
</script>
HTML
"$browser" --run "$work/page.html" --settle-ms=300 > "$work/got" 2> "$work/log"
cat > "$work/want" <<'TEXT'
opened page page page
written page page page
changed about:blank about:blank page
string page page page
inner about:blank
TEXT
failed=0
cmp -s "$work/got" "$work/want" || { diff "$work/got" "$work/want"; failed=1; }

# The written ones are opaque, the one only changed shows the page.
timeout 60 "$browser" --render --settle-ms=200 --width=100 --height=200 --output="$work/page.ppm" "$work/page.html" > "$work/render.log" 2>&1
got=$(/usr/bin/python3 -I - "$work/page.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read().split(b'\n', 3)[3]
print(*(data[((40 * i + 35) * 100 + 30) * 3:][:3].hex() for i in range(3)))
PY
)
[ "$got" = 'ffffff ffffff 8888ff' ] || { echo "grounds: $got"; failed=1; }
if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
