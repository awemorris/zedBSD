#!/bin/sh
# Checks the URL and the load event of iframes at about: URLs: about:blank
# with a query or a fragment keeps them in the document's URL, its location
# and its clone, any other about: URL shows an empty document that loads once,
# and a navigation over another document brings the one named; the document's
# origin and base URL are its parent's.  Runs the browser for the Linux host
# headless, on the caller's thread and on its own threads.
# Last line: browser-frame-about-url-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-about-url-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-about-url}
name=browser-frame-about-url-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>x</title><base href="https://base.example/dir/">
<body><iframe id="parsed" src="about:blank?p#q" onload="console.log('parsed load ' + this.contentDocument.URL)"></iframe>
<iframe id="text" srcdoc="<a id=a href='about:blank?z'>x</a>"></iframe>
<script>
var URLS = ['about:blank', 'about:blank?q', 'about:blank#f', 'about:blank?q#f', 'about:foo', 'about:foo?q#f'];
function frame(srcdoc) { var f = document.createElement('iframe'); if (srcdoc) f.srcdoc = srcdoc; f.loads = 0; f.addEventListener('load', function () { f.loads++; }); return f; }
function tell(what, f) { var d = f.contentDocument; console.log(what + ' loads ' + f.loads + ' ' + d.URL + ' ' + d.documentURI + ' ' + f.contentWindow.location.href + ' ' + (d.body && d.body.innerHTML === '') + ' ' + d.baseURI + ' ' + (f.contentWindow.origin === self.origin)); }
// The URL is there as soon as the iframe is, and after its load.
URLS.forEach(function (url) { var f = frame(); f.src = url; document.body.appendChild(f); console.log('now ' + url + ' loads ' + f.loads + ' ' + f.contentDocument.URL); setTimeout(function () { tell('src ' + url, f); }, 2000); });
// A frame looked into only after its load, one navigated from a document of its own, and one whose attribute is set again.
URLS.forEach(function (url) { var f = frame(); f.src = url; document.body.appendChild(f); setTimeout(function () { tell('late ' + url, f); }, 2000); });
URLS.forEach(function (url) { var f = frame('<p>y'); document.body.appendChild(f); f.addEventListener('load', function () { if (f.loads === 1) f.contentWindow.location.href = url; }); setTimeout(function () { tell('go ' + url, f); }, 3000); });
var again = frame(); document.body.appendChild(again);
setTimeout(function () { again.src = 'about:blank?1'; setTimeout(function () { tell('again', again); again.src = 'about:blank'; setTimeout(function () { tell('again', again); }, 1000); }, 1000); }, 500);
onload = function () {
	// A link of a frame, whose document tells its URL in a copy and after the frame is gone.
	text.onload = function () { var d = text.contentDocument, c = d.cloneNode(true); console.log('link ' + d.URL + ' copy ' + c.URL); text.remove(); console.log('gone ' + d.URL); };
	text.contentDocument.getElementById('a').click();
};
</script>
HTML

cat > "$work/want" <<'TEXT'
again loads 2 about:blank?1 about:blank?1 about:blank?1 true https://base.example/dir/ true
again loads 3 about:blank about:blank about:blank true https://base.example/dir/ true
go about:blank#f loads 2 about:blank#f about:blank#f about:blank#f true https://base.example/dir/ true
go about:blank loads 2 about:blank about:blank about:blank true https://base.example/dir/ true
go about:blank?q#f loads 2 about:blank?q#f about:blank?q#f about:blank?q#f true https://base.example/dir/ true
go about:blank?q loads 2 about:blank?q about:blank?q about:blank?q true https://base.example/dir/ true
go about:foo loads 2 about:foo about:foo about:foo true https://base.example/dir/ true
go about:foo?q#f loads 2 about:foo?q#f about:foo?q#f about:foo?q#f true https://base.example/dir/ true
gone about:blank?z
late about:blank#f loads 0 about:blank#f about:blank#f about:blank#f true https://base.example/dir/ true
late about:blank loads 1 about:blank about:blank about:blank true https://base.example/dir/ true
late about:blank?q#f loads 1 about:blank?q#f about:blank?q#f about:blank?q#f true https://base.example/dir/ true
late about:blank?q loads 1 about:blank?q about:blank?q about:blank?q true https://base.example/dir/ true
late about:foo loads 1 about:foo about:foo about:foo true https://base.example/dir/ true
late about:foo?q#f loads 1 about:foo?q#f about:foo?q#f about:foo?q#f true https://base.example/dir/ true
link about:blank?z copy about:blank?z
now about:blank#f loads 0 about:blank#f
now about:blank loads 1 about:blank
now about:blank?q#f loads 1 about:blank?q#f
now about:blank?q loads 1 about:blank?q
now about:foo loads 1 about:foo
now about:foo?q#f loads 1 about:foo?q#f
parsed load about:blank?p#q
src about:blank#f loads 0 about:blank#f about:blank#f about:blank#f true https://base.example/dir/ true
src about:blank loads 1 about:blank about:blank about:blank true https://base.example/dir/ true
src about:blank?q#f loads 1 about:blank?q#f about:blank?q#f about:blank?q#f true https://base.example/dir/ true
src about:blank?q loads 1 about:blank?q about:blank?q about:blank?q true https://base.example/dir/ true
src about:foo loads 1 about:foo about:foo about:foo true https://base.example/dir/ true
src about:foo?q#f loads 1 about:foo?q#f about:foo?q#f about:foo?q#f true https://base.example/dir/ true
TEXT

status=0
for threads in "" --threads; do
	out="$work/out$threads"
	# shellcheck disable=SC2086
	timeout 60 "$browser" --run $threads "$work/page.html" 2>&1 | sort > "$out"
	if cmp -s "$out" "$work/want"; then
		echo "PASS ${threads:---caller}"
	else
		diff "$work/want" "$out"
		echo "FAIL ${threads:---caller}"
		status=1
	fi
done
if [ "$status" -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit "$status"
