#!/bin/sh
# Checks CSS property parsing and computed values: removes font-width, rejects
# place-items: space-around legacy, rejects duplicate/conflicting font-variant-*
# groups, computes font-stretch, accepts calc() in font-feature-settings,
# font-variation-settings, and font-size-adjust, and rejects 3-word background-repeat.
# Last line: browser-css-font-align-repeat-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-font-align-repeat-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-css-font-align-repeat-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-css-font-align-repeat.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS font, place-items, background-repeat</title>
<body>
<div id="c">c</div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}
function checkProp(label, prop, val, wantCssText, wantProp, wantComp) {
	c.style.cssText = '';
	c.style.setProperty(prop, val);
	check(label + '.cssText', c.style.cssText, wantCssText);
	check(label + '.prop', c.style.getPropertyValue(prop), wantProp);
	check(label + '.comp', getComputedStyle(c).getPropertyValue(prop), wantComp);
	c.style.cssText = '';
}

/* 1. font-width is not a CSS property. */
checkProp('font-width', 'font-width', '75%', '', '', '');

/* 2. place-items rejects space-around legacy; keeps center legacy. */
checkProp('place-items-bad', 'place-items', 'space-around legacy', '', '', 'normal');
checkProp('place-items-good', 'place-items', 'center legacy', 'place-items: center legacy;', 'center legacy', 'center normal');
checkProp('place-items-legacy-first', 'place-items', 'legacy center', '', '', 'normal');

/* Negative guard 1: align-content still accepts space-around. */
checkProp('neg1-align-content-space-around', 'align-content', 'space-around', 'align-content: space-around;', 'space-around', 'space-around');

/* 3. font-variant-* rejects duplicate/conflicting groups. */
checkProp('fvl-conflict', 'font-variant-ligatures', 'common-ligatures no-common-ligatures', '', '', 'normal');
checkProp('fvn-dup', 'font-variant-numeric', 'lining-nums lining-nums', '', '', 'normal');
checkProp('fvea-conflict', 'font-variant-east-asian', 'jis78 jis83', '', '', 'normal');

/* Negative guard 2: distinct font-variant-* groups still accepted. */
c.style.cssText = '';
c.style.setProperty('font-variant-ligatures', 'common-ligatures contextual');
check('neg2-fvl-distinct', c.style.getPropertyValue('font-variant-ligatures'), 'common-ligatures contextual');
c.style.setProperty('font-variant-numeric', 'lining-nums tabular-nums');
check('neg2-fvn-distinct', c.style.getPropertyValue('font-variant-numeric'), 'lining-nums tabular-nums');
c.style.setProperty('font-variant-east-asian', 'jis78 full-width');
check('neg2-fvea-distinct', c.style.getPropertyValue('font-variant-east-asian'), 'jis78 full-width');
c.style.cssText = '';

/* 4. font-stretch computed value. */
checkProp('font-stretch-75', 'font-stretch', '75%', 'font-stretch: 75%;', '75%', '75%');
checkProp('font-stretch-condensed', 'font-stretch', 'condensed', 'font-stretch: condensed;', 'condensed', '75%');

/* 5. calc() in font-feature-settings, font-variation-settings, font-size-adjust. */
checkProp('ffs-calc', 'font-feature-settings', '"kern" calc(1 + 1)', 'font-feature-settings: "kern" calc(2);', '"kern" calc(2)', '"kern" 2');
checkProp('fvs-calc', 'font-variation-settings', '"wght" calc(100 * 4)', 'font-variation-settings: "wght" calc(400);', '"wght" calc(400)', '"wght" 400');
checkProp('fsa-calc', 'font-size-adjust', 'calc(1 / 2)', 'font-size-adjust: calc(0.5);', 'calc(0.5)', '0.5');

/* 6. background-repeat rejects 3 words; Negative guard 3: keeps 2 words. */
checkProp('bg-repeat-3', 'background-repeat', 'repeat space round', '', '', 'repeat');
checkProp('neg3-bg-repeat-2', 'background-repeat', 'repeat space', 'background-repeat: repeat space;', 'repeat space', 'repeat space');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
