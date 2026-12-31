#!/bin/sh
# Checks the CSSOM rules of @font-palette-values and @font-feature-values (their members, the feature value maps, writing back to
# the sheet, the text of the rules, the rules after a page replaced methods of the built-in prototypes), the @page rule's margin
# rules, and that an empty page makes none of the font rules' objects (needs gdb; skipped without it).
# Last line: browser-font-rules-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-rules-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-rules}
name=browser-font-rules-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

failed=0

run_js_check() {
	label=$1
	want=$2
	out="$work/$label.out"
	timeout 60 "$browser" --run --settle-ms=400 "$work/$label.html" > "$out" 2>&1 || {
		echo "FAIL $label (run)"
		failed=1
		return
	}
	got=$(grep '^CHK ' "$out" | tr '\n' '|' | sed 's/|$//')
	if [ "$got" = "$want" ]; then
		echo "PASS $label"
	else
		echo "FAIL $label"
		echo "  want: $want"
		echo "  got:  $got"
		failed=1
	fi
}

cat > "$work/palette.html" <<'HTML'
<!DOCTYPE html><style id=st>@font-palette-values --p { font-family: Bixa; base-palette: 2; override-colors: 0 red, 1 #0f0; }</style><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const r = st.sheet.cssRules[0];
C(r.name, r.fontFamily, r.basePalette, r.overrideColors);
C(r.cssText);
C(r.type, Object.prototype.toString.call(r), r instanceof CSSFontPaletteValuesRule, r instanceof CSSRule, r.parentStyleSheet === st.sheet);
let e = [];
try { CSSFontPaletteValuesRule.prototype.name; e.push('no'); } catch (x) { e.push(x.name); }
try { new CSSFontPaletteValuesRule(); e.push('no'); } catch (x) { e.push(x.name); }
C(e.join(','));
</script>
HTML
run_js_check palette 'CHK --p | Bixa | 2 | 0 red, 1 rgb(0, 255, 0)|CHK @font-palette-values --p { font-family: Bixa; base-palette: 2; override-colors: 0 red, 1 rgb(0, 255, 0); }|CHK 0 | [object CSSFontPaletteValuesRule] | true | true | true|CHK TypeError,TypeError'

cat > "$work/feature.html" <<'HTML'
<!DOCTYPE html><style id=st>@font-feature-values Font One { @styleset { nice-style: 12 13; bad: -1; } @swash { fancy: 1; } }</style><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const r = st.sheet.cssRules[0];
C(r.type, r.fontFamily, r.cssText);
C(Object.prototype.toString.call(r), Object.prototype.toString.call(r.styleset), r.styleset === r.styleset, r.styleset === r.swash, r instanceof CSSFontFeatureValuesRule);
const got = r.styleset.get('nice-style'); got[0] = 99;
C(r.styleset.size, r.styleset.get('nice-style').join(), r.styleset.has('bad'), r.swash.get('fancy').join(), r.annotation.size, r.annotation.get('x'));
r.styleset.set('k2', 1);
C(st.sheet.cssRules[0].cssText);
r.styleset.set('n', [-1, 2.7]);
C(r.styleset.get('n').join(), r.styleset.delete('k2'), r.styleset.delete('k2'), r.styleset.size);
let t = ''; try { r.styleset.set('a', []); t = 'no'; } catch (x) { t = x.name; }
let u = ''; try { r.styleset.set('a'); u = 'no'; } catch (x) { u = x.name; }
C(t, u);
const seen = []; r.styleset.forEach((v, k, m) => seen.push(k + '=' + v.join('/') + (m === r.styleset)));
C(seen.join(), [...r.styleset].map(a => a[0]).join(), [...r.styleset.keys()].join(), [...r.styleset.values()].join(';'));
r.styleset.clear();
C(r.styleset.size, r.cssText);
r.fontFamily = 'X';
r.fontFamily = 'a { }';
r.fontFamily = '';
C(r.fontFamily, r.cssText);
st.sheet.insertRule('@font-feature-values Q {}', 1);
C(st.sheet.cssRules[1].cssText);
let w = []; try { CSSFontFeatureValuesRule.prototype.styleset; w.push('no'); } catch (x) { w.push(x.name); }
try { Object.getOwnPropertyDescriptor(CSSFontFeatureValuesRule.prototype, 'swash').get.call({}); w.push('no'); } catch (x) { w.push(x.name); }
C(w.join(), 'CSSFontFeatureValuesMap' in window);
</script>
HTML
run_js_check feature 'CHK 14 | "Font One" | @font-feature-values "Font One" { @swash { fancy: 1; } @styleset { nice-style: 12 13; } }|CHK [object CSSFontFeatureValuesRule] | [object CSSFontFeatureValuesMap] | true | false | true|CHK 1 | 12,13 | false | 1 | 0 | |CHK @font-feature-values "Font One" { @swash { fancy: 1; } @styleset { nice-style: 12 13; k2: 1; } }|CHK 4294967295,2 | true | false | 2|CHK TypeError | TypeError|CHK nice-style=12/13true,n=4294967295/2true | nice-style,n | nice-style,n | 12,13;4294967295,2|CHK 0 | @font-feature-values "Font One" { @swash { fancy: 1; } }|CHK X | @font-feature-values X { @swash { fancy: 1; } }|CHK @font-feature-values Q { }|CHK TypeError,TypeError | false'

cat > "$work/tamper.html" <<'HTML'
<!DOCTYPE html><style id=st>@font-feature-values Z { @swash { fancy: 1; } } @font-palette-values --q { font-family: A, B; override-colors: 0 #0f0, 1 blue; }</style><script>
const C = (...a) => console.log('CHK', a.join(' | '));
// The rules are read first: reading a sheet's rule list calls methods of the built-ins a page can replace, which is another matter.
const r = st.sheet.cssRules[0], p = st.sheet.cssRules[1];
r.swash;
const bad = () => { throw new Error('page method'); };
for (const k of ['push', 'map', 'join', 'indexOf', 'slice', 'splice', 'filter', 'forEach']) Array.prototype[k] = bad;
for (const k of ['get', 'set', 'has', 'delete']) { Map.prototype[k] = bad; WeakMap.prototype[k] = bad; }
r.swash.set('b', 2);
console.log('CHK ' + r.swash.get('b')[0] + ' | ' + r.swash.has('fancy') + ' | ' + r.cssText);
console.log('CHK ' + p.cssText);
</script>
HTML
run_js_check tamper 'CHK 2 | true | @font-feature-values Z { @swash { fancy: 1; b: 2; } }|CHK @font-palette-values --q { font-family: A, B; override-colors: 0 rgb(0, 255, 0), 1 blue; }'

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><style id=st>@page foo { margin: 1cm; @top-left { content: "x"; color: blue; } }</style><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const p = st.sheet.cssRules[0], m = p.cssRules[0];
C(p.cssText);
C(CSSPageRule.prototype instanceof CSSGroupingRule, m instanceof CSSMarginRule, m.name, m.type, m.style.color);
m.style.color = 'red';
C(p.cssText);
let e = ''; try { p.insertRule('div{}', 0); e = 'no'; } catch (x) { e = x.name; }
C(e);
</script>
HTML
run_js_check page 'CHK @page foo { margin: 1cm; @top-left { content: "x"; color: blue; } }|CHK true | true | top-left | 9 | blue|CHK @page foo { margin: 1cm; @top-left { content: "x"; color: red; } }|CHK SyntaxError'

# An empty page makes no object of the font rules and runs no script group.
echo '<!DOCTYPE html><p>x</p>' > "$work/empty.html"
if command -v gdb > /dev/null 2>&1; then
	out="$work/empty.gdb"
	# The functions are in the engine's library, so their breakpoints are set once main runs.
	timeout 120 gdb -batch -nx -ex 'break main' -ex run -ex 'break bind_surface_group' -ex 'break bind_surface_group_prototype' -ex continue \
		--args "$browser" --run --settle-ms=200 "$work/empty.html" > "$out" 2>&1
	if grep -q '^Breakpoint 2 at' "$out" && grep -q '^Breakpoint 3 at' "$out" && ! grep -q '^Breakpoint [23], ' "$out" && grep -q 'exited normally' "$out"; then
		echo "PASS empty"
	else
		echo "FAIL empty (see $out)"
		failed=1
	fi
else
	echo "SKIP empty (no gdb)"
fi

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
