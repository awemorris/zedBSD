#!/bin/sh
# Checks that fragment script marking handles trees deeper than 512 levels
# iteratively for both innerHTML (inert) and createContextualFragment (runs),
# while preserving shallow and template behavior.  The parser keeps 512 open
# elements, so the depth comes from nested templates: each one adds its element
# and its contents fragment, and 400 of them put the script 800 levels down.
# Last line: browser-markup-deep-script-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-markup-deep-script.XXXXXX")}
[ -x "$browser" ] || { echo "browser-markup-deep-script-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<body>
<script>
function log(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }

/* Markup of a script inside 400 nested templates that sets window[name]. */
function deepMarkup(name) {
  return '<template>'.repeat(400) + '<script>window.' + name + '=1<\/script>' + '</template>'.repeat(400);
}

/* The script inside the nested templates; logs how many templates were entered. */
function deepScript(key, root) {
  var levels = 0;
  while (root.firstElementChild && root.firstElementChild.localName === 'template') {
    root = root.firstElementChild.content;
    levels++;
  }
  log(key, levels);
  return root.querySelector('script');
}

/* Target 1: deep (>512) innerHTML script stays inert even if moved into body. */
var d1 = document.createElement('div');
d1.innerHTML = deepMarkup('ran1');
var s1 = deepScript('deep_innerHTML_templates', d1);
document.body.appendChild(s1);
log('deep_innerHTML_ran', window.ran1 === 1);

/* Target 2: deep (>512) createContextualFragment script is left runnable (not started). */
var r = document.createRange();
r.selectNodeContents(document.body);
var frag = r.createContextualFragment(deepMarkup('ran2'));
document.body.appendChild(deepScript('deep_frag_templates', frag));
log('deep_frag_ran', window.ran2 === 1);

/* Negative guard 1: shallow innerHTML script stays inert. */
var d3 = document.createElement('div');
d3.innerHTML = '<script>window.ran3=1<\/script>';
document.body.appendChild(d3.querySelector('script'));
log('shallow_innerHTML_ran', window.ran3 === 1);

/* Negative guard 2: shallow createContextualFragment script executes. */
var frag2 = r.createContextualFragment('<script>window.ran4=1<\/script>');
document.body.appendChild(frag2);
log('shallow_frag_ran', window.ran4 === 1);

/* Negative guard 3: template inside innerHTML keeps its script inert on clone. */
var d5 = document.createElement('div');
d5.innerHTML = '<template><script>window.ran5=1<\/script></template>';
var tpl = d5.querySelector('template');
document.body.appendChild(tpl.content.cloneNode(true));
log('tpl_clone_ran', window.ran5 === 1);

/* Post-render dynamic mutation. */
onload = function () {
  var d6 = document.createElement('div');
  d6.innerHTML = deepMarkup('ran6');
  document.body.appendChild(deepScript('post_render_deep_templates', d6));
  log('post_render_deep_innerHTML_ran', window.ran6 === 1);
};
</script>
</body>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ deep_innerHTML_templates = 400
@@ deep_innerHTML_ran = false
@@ deep_frag_templates = 400
@@ deep_frag_ran = true
@@ shallow_innerHTML_ran = false
@@ shallow_frag_ran = true
@@ tpl_clone_ran = false
@@ post_render_deep_templates = 400
@@ post_render_deep_innerHTML_ran = false
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-markup-deep-script-host-test: PASS"
  exit 0
fi
echo "browser-markup-deep-script-host-test: FAIL"
exit 1
