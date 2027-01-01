#!/bin/sh
# Checks what a frame's document asks of its page through its parent, in a
# frame and in a frame of a frame: the value of a textarea that wraps hard is
# sent with its wraps, a form that is not valid is told, and a view transition
# is made and ends.
# Last line: browser-frame-nested-requests-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-nested-requests-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-frame-nested-requests-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd) || exit 1

# The document that asks, put into the page or into a frame of it.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body><script>
const inner = `<!DOCTYPE html><style>body { margin: 0; } #a { width: 50px; height: 50px; view-transition-name: a; }
html::view-transition-group(*) { animation-duration: 300s; }</style><div id=a></div>
<form id=fm><textarea name=t cols=5 wrap=hard style="font: 16px monospace">aaaa bbbb cccc</textarea><input id=r required></form>
<script>const say = t => top.postMessage(t, '*');
onload = () => requestAnimationFrame(() => requestAnimationFrame(async () => {
  say('wrapped ' + JSON.stringify(new FormData(fm).get('t')));
  say('valid ' + fm.reportValidity() + ' ' + document.activeElement.id);
  try {
    const t = document.startViewTransition(() => { a.style.width = '80px'; });
    await t.ready;
    say('ready');
    t.skipTransition();
    await t.finished;
    say('finished');
  } catch (e) { say('failed ' + e.name); }
}))<\/script>`;
onmessage = e => console.log('CHK ' + e.data);
const frame = (where, text, loaded) => {
  const f = where.createElement('iframe');
  f.width = 300;
  f.height = 200;
  f.srcdoc = text;
  if (loaded)
    f.onload = loaded;
  where.body.append(f);
  return f;
};
if (location.hash === '#nested') {
  const outer = frame(document, '<!DOCTYPE html><body>outer</body>', () => {
    outer.onload = null;
    frame(outer.contentDocument, inner);
  });
} else {
  frame(document, inner);
}
</script></body>
HTML
cat > "$work/want" <<'WANT'
CHK wrapped "aaaa \nbbbb \ncccc"
CHK valid false r
CHK ready
CHK finished
WANT
status=0
for where in frame nested; do
	timeout 60 "$browser" --run --settle-ms=2000 --width=800 --height=600 "file://$work/page.html#$where" > "$work/$where.out" 2>&1
	ran=$?
	grep -o 'CHK .*' "$work/$where.out" > "$work/$where.got"
	if [ "$ran" -ne 0 ] || ! diff "$work/want" "$work/$where.got"; then
		echo "$where: exit $ran"
		status=1
	fi
done
[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
