#!/bin/sh
# Verifies which of auto, none and normal each property of a length takes: one that the property has not (margin: none, padding: auto,
# max-width: auto) leaves the declaration before it.  The expected values are what Chromium 156 gives.
# Last line: browser-length-keywords-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-length-keywords-host-test.sh
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-length-keywords-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-length-keywords.XXXXXX") || exit 1

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8><div id=root></div>
<script>
var root=document.getElementById('root');
['width','height','min-width','min-height','max-width','max-height','max-inline-size','padding-left','padding','padding-inline','margin-left','margin','margin-inline-start','top','inset','line-height','flex-basis','background-size','letter-spacing','column-gap'].forEach(function(property){
['auto','none','normal'].forEach(function(value){
root.innerHTML='<p style="position:relative;'+property+':7px;'+property+':'+value+'"></p>';
var p=root.firstChild;
console.log('CASE '+property+' '+value+' = '+CSS.supports(property,value)+' '+p.style.getPropertyValue(property));
})});
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE width auto = true auto
CASE width none = false 7px
CASE width normal = false 7px
CASE height auto = true auto
CASE height none = false 7px
CASE height normal = false 7px
CASE min-width auto = true auto
CASE min-width none = false 7px
CASE min-width normal = false 7px
CASE min-height auto = true auto
CASE min-height none = false 7px
CASE min-height normal = false 7px
CASE max-width auto = false 7px
CASE max-width none = true none
CASE max-width normal = false 7px
CASE max-height auto = false 7px
CASE max-height none = true none
CASE max-height normal = false 7px
CASE max-inline-size auto = false 7px
CASE max-inline-size none = true none
CASE max-inline-size normal = false 7px
CASE padding-left auto = false 7px
CASE padding-left none = false 7px
CASE padding-left normal = false 7px
CASE padding auto = false 7px
CASE padding none = false 7px
CASE padding normal = false 7px
CASE padding-inline auto = false 7px
CASE padding-inline none = false 7px
CASE padding-inline normal = false 7px
CASE margin-left auto = true auto
CASE margin-left none = false 7px
CASE margin-left normal = false 7px
CASE margin auto = true auto
CASE margin none = false 7px
CASE margin normal = false 7px
CASE margin-inline-start auto = true auto
CASE margin-inline-start none = false 7px
CASE margin-inline-start normal = false 7px
CASE top auto = true auto
CASE top none = false 7px
CASE top normal = false 7px
CASE inset auto = true auto
CASE inset none = false 7px
CASE inset normal = false 7px
CASE line-height auto = false 7px
CASE line-height none = false 7px
CASE line-height normal = true normal
CASE flex-basis auto = true auto
CASE flex-basis none = false 7px
CASE flex-basis normal = false 7px
CASE background-size auto = true auto
CASE background-size none = false 7px auto
CASE background-size normal = false 7px auto
CASE letter-spacing auto = false 7px
CASE letter-spacing none = false 7px
CASE letter-spacing normal = true normal
CASE column-gap auto = false 7px
CASE column-gap none = false 7px
CASE column-gap normal = true normal
EXP
TMPDIR=$work timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/out.txt" 2> "$work/err.txt"
grep '^CASE' "$work/out.txt" > "$work/got.txt"
if diff "$work/expected.txt" "$work/got.txt"; then
	echo "browser-length-keywords-host-test: PASS"
	exit 0
fi
cat "$work/err.txt"
echo "browser-length-keywords-host-test: FAIL"
exit 1
