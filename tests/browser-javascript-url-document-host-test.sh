#!/bin/sh
# Checks that the string a javascript: URL ends with takes the place of a
# top-level window's document, that any other value leaves the document, and
# that a securitypolicyviolation event says which line and column of a script
# did what the policy refused.  The lines are those of Chromium.
# Last line: browser-javascript-url-document-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-javascript-url-document-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-javascript-url-document-host-test
work=${1:-$root/build/tmp/browser-javascript-url-document}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/string.html" <<'PAGE'
<!DOCTYPE html><title>old</title><body><p>old</p><script>
setTimeout(() => { location.href = "javascript:void 0"; }, 50);
setTimeout(() => { location.href = "javascript:7"; }, 100);
setTimeout(() => {
	console.log('JU kept', document.title, document.compatMode, document.body.textContent.includes('old'));
	location.href = "javascript:'<title>new</title><p>made%20it</p><script>onload=()=>console.log(\"JU\",document.title,document.compatMode,document.body.textContent.slice(0,7),location.protocol,document.readyState)</'+'script>'";
}, 200);
</script>
PAGE
cat > "$work/policy.html" <<'PAGE'
<!DOCTYPE html><meta http-equiv="Content-Security-Policy" content="script-src 'nonce-a'; style-src 'nonce-a'"><body>
<script nonce=a>
document.addEventListener('securitypolicyviolation', e => console.log('JU', e.effectiveDirective, e.sourceFile.replace(/.*\//, ''), e.lineNumber, e.columnNumber));
const s = document.createElement('script'); s.textContent = '1';
document.body.append(s);
try { eval('1'); } catch (e) { }
  document.body.setAttribute('style', 'color:red');
</script>
PAGE
cat > "$work/expected" <<'WANT'
JU kept old CSS1Compat true
JU new BackCompat made it file: complete
JU script-src-elem policy.html 5 15
JU script-src policy.html 6 7
JU style-src-attr policy.html 7 17
WANT

: > "$work/actual"
for page in string policy; do
	timeout 60 "$browser" --run --settle-ms=600 "$work/$page.html" > "$work/$page.out" 2>&1
	grep -o '^JU .*' "$work/$page.out" >> "$work/actual"
done
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
