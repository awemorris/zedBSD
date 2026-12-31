#!/bin/sh
# Checks that the document of an iframe's srcdoc is never in quirks mode, whatever DOCTYPE it has,
# and that other documents without one still are.
# Last line: browser-srcdoc-mode-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-srcdoc-mode-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-srcdoc-mode-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-srcdoc-mode}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>modes</title><body><script>
const tall = '<style>html, body { margin: 0; }</style><div style="height: 900px"></div>';
const say = (name, frame) => {
	const inner = frame.contentDocument, root = inner.documentElement;
	console.log('CHECK ' + name + ' ' + inner.compatMode + ' ' + root.clientHeight + ' ' + inner.scrollingElement.tagName);
};
const add = (name, text) => new Promise(done => {
	const frame = document.createElement('iframe');
	frame.style = 'width: 100px; height: 100px; border: 0';
	frame.srcdoc = text;
	frame.onload = () => { say(name, frame); done(); };
	document.body.append(frame);
});
(async () => {
	await add('none', tall);
	await add('html', '<!DOCTYPE html>' + tall);
	await add('old', '<!DOCTYPE html PUBLIC "-//W3C//DTD HTML 3.2 Final//EN">' + tall);
	const frame = document.createElement('iframe');
	frame.style = 'width: 100px; height: 100px; border: 0';
	document.body.append(frame);
	frame.contentDocument.open();
	frame.contentDocument.write(tall);
	frame.contentDocument.close();
	say('written', frame);
	console.log('CHECK parsed ' + new DOMParser().parseFromString('x', 'text/html').compatMode);
})();
</script>
HTML
timeout 60 "$browser" --run --settle-ms=3000 "$work/page.html" 2>&1 | grep -o 'CHECK .*' > "$work/got"
cat > "$work/want" <<'WANT'
CHECK none CSS1Compat 100 HTML
CHECK html CSS1Compat 100 HTML
CHECK old CSS1Compat 100 HTML
CHECK written BackCompat 900 BODY
CHECK parsed BackCompat
WANT
if diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
