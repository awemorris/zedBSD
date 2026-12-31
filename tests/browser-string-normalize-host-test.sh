#!/bin/sh
# Checks String.prototype.normalize in its four forms on the Linux host.
# The expected lines are what a current Chromium prints.
# Last line: browser-string-normalize-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-string-normalize-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-string-normalize-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
	work=$(cd "$work" && pwd) || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-string-normalize.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><title>t</title><script>
const X=s=>[...s].map(c=>c.codePointAt(0).toString(16)).join(' ');
function T(n,f){var r;try{r=f()}catch(e){r='THROW '+e.name}console.log('R '+n+' = '+r)}
const F=['NFC','NFD','NFKC','NFKD'];
const S={accent:'résumé Ångström',marks:'e\u0301 q\u0323\u0307 q\u0307\u0323',ga:'が か\u3099 ヴ ぱ',hangul:'한글 \u1112\u1161\u11ab \u1112\u1161 \uac00\u11a8',wide:'ＡＢＣ１２３ ｶﾞ ﾊﾟ ￥ 　',circled:'① ㈱ ㍻ ㌔ ㋿',ligature:'ﬁ ﬀ ŉ ǆ',super:'x² ½ ª µ',ohm:'Ω K Å',compat:'神 塚 \u2f800'.replace('\u2f800','\u{2f800}'),exclusion:'\u0958 \ufb1d \u2adc',long:'\ufdfa',space:'a\u00a0b\u2003c',vietnam:'ệ e\u0323\u0302 e\u0302\u0323',cgj:'a\u034f\u0301',lone:'a\ud800\u0301b\udc00',astral:'\u{1d15e} \u{1d400}',indic:'\u09c7\u09be \u0bca',blocked:'a\u0315\u0300\u05ae\u0062',composeover:'a\u0327\u0301 \u0061\u0301\u0327',starter:'\u1100\u1161\u11a7 \u0c46\u0c56',ascii:'plain ASCII 123',empty:''};
for(const k in S)for(const f of F)T(k+' '+f,()=>X(S[k].normalize(f)));
T('default',()=>X('e\u0301'.normalize()));
T('undefined',()=>X('e\u0301'.normalize(undefined)));
T('bad',()=>'a'.normalize('nfc'));
T('null',()=>'a'.normalize(null));
T('object',()=>X('é'.normalize({toString(){return 'NFD'}})));
T('strip',()=>'Crème Brûlée à la façon'.normalize('NFD').replace(/[\u0300-\u036f]/g,'').toLowerCase().replace(/[^a-z0-9]+/g,'-'));
T('strip2',()=>'Žluťoučký kůň'.normalize('NFD').replace(/\p{Diacritic}/gu,''));
T('equal',()=>'\u00e9'.normalize('NFD')==='e\u0301'.normalize('NFD'));
T('receiver',()=>String.prototype.normalize.call(null));
T('number',()=>String.prototype.normalize.call(12));
T('sort of marks',()=>X('a'+'\u0323\u0307'.repeat(20)).length+' '+X(('a'+'\u0307\u0323'.repeat(20)).normalize('NFD')));
T('long string',()=>{const s='が'.repeat(200000);const d=s.normalize('NFD');return d.length+' '+d.normalize('NFC').length});
T('same ascii',()=>{const s='x'.repeat(1000);return s.normalize()===s});
console.log('R END');
</script>
HTML

cat > "$work/expected" <<'TEXT'
R accent NFC = 72 e9 73 75 6d e9 20 c5 6e 67 73 74 72 f6 6d
R accent NFD = 72 65 301 73 75 6d 65 301 20 41 30a 6e 67 73 74 72 6f 308 6d
R accent NFKC = 72 e9 73 75 6d e9 20 c5 6e 67 73 74 72 f6 6d
R accent NFKD = 72 65 301 73 75 6d 65 301 20 41 30a 6e 67 73 74 72 6f 308 6d
R marks NFC = e9 20 71 323 307 20 71 323 307
R marks NFD = 65 301 20 71 323 307 20 71 323 307
R marks NFKC = e9 20 71 323 307 20 71 323 307
R marks NFKD = 65 301 20 71 323 307 20 71 323 307
R ga NFC = 304c 20 304c 20 30f4 20 3071
R ga NFD = 304b 3099 20 304b 3099 20 30a6 3099 20 306f 309a
R ga NFKC = 304c 20 304c 20 30f4 20 3071
R ga NFKD = 304b 3099 20 304b 3099 20 30a6 3099 20 306f 309a
R hangul NFC = d55c ae00 20 d55c 20 d558 20 ac01
R hangul NFD = 1112 1161 11ab 1100 1173 11af 20 1112 1161 11ab 20 1112 1161 20 1100 1161 11a8
R hangul NFKC = d55c ae00 20 d55c 20 d558 20 ac01
R hangul NFKD = 1112 1161 11ab 1100 1173 11af 20 1112 1161 11ab 20 1112 1161 20 1100 1161 11a8
R wide NFC = ff21 ff22 ff23 ff11 ff12 ff13 20 ff76 ff9e 20 ff8a ff9f 20 ffe5 20 3000
R wide NFD = ff21 ff22 ff23 ff11 ff12 ff13 20 ff76 ff9e 20 ff8a ff9f 20 ffe5 20 3000
R wide NFKC = 41 42 43 31 32 33 20 30ac 20 30d1 20 a5 20 20
R wide NFKD = 41 42 43 31 32 33 20 30ab 3099 20 30cf 309a 20 a5 20 20
R circled NFC = 2460 20 3231 20 337b 20 3314 20 32ff
R circled NFD = 2460 20 3231 20 337b 20 3314 20 32ff
R circled NFKC = 31 20 28 682a 29 20 5e73 6210 20 30ad 30ed 20 4ee4 548c
R circled NFKD = 31 20 28 682a 29 20 5e73 6210 20 30ad 30ed 20 4ee4 548c
R ligature NFC = fb01 20 fb00 20 149 20 1c6
R ligature NFD = fb01 20 fb00 20 149 20 1c6
R ligature NFKC = 66 69 20 66 66 20 2bc 6e 20 64 17e
R ligature NFKD = 66 69 20 66 66 20 2bc 6e 20 64 7a 30c
R super NFC = 78 b2 20 bd 20 aa 20 b5
R super NFD = 78 b2 20 bd 20 aa 20 b5
R super NFKC = 78 32 20 31 2044 32 20 61 20 3bc
R super NFKD = 78 32 20 31 2044 32 20 61 20 3bc
R ohm NFC = 3a9 20 4b 20 c5
R ohm NFD = 3a9 20 4b 20 41 30a
R ohm NFKC = 3a9 20 4b 20 c5
R ohm NFKD = 3a9 20 4b 20 41 30a
R compat NFC = 795e 20 585a 20 4e3d
R compat NFD = 795e 20 585a 20 4e3d
R compat NFKC = 795e 20 585a 20 4e3d
R compat NFKD = 795e 20 585a 20 4e3d
R exclusion NFC = 915 93c 20 5d9 5b4 20 2add 338
R exclusion NFD = 915 93c 20 5d9 5b4 20 2add 338
R exclusion NFKC = 915 93c 20 5d9 5b4 20 2add 338
R exclusion NFKD = 915 93c 20 5d9 5b4 20 2add 338
R long NFC = fdfa
R long NFD = fdfa
R long NFKC = 635 644 649 20 627 644 644 647 20 639 644 64a 647 20 648 633 644 645
R long NFKD = 635 644 649 20 627 644 644 647 20 639 644 64a 647 20 648 633 644 645
R space NFC = 61 a0 62 2003 63
R space NFD = 61 a0 62 2003 63
R space NFKC = 61 20 62 20 63
R space NFKD = 61 20 62 20 63
R vietnam NFC = 1ec7 20 1ec7 20 1ec7
R vietnam NFD = 65 323 302 20 65 323 302 20 65 323 302
R vietnam NFKC = 1ec7 20 1ec7 20 1ec7
R vietnam NFKD = 65 323 302 20 65 323 302 20 65 323 302
R cgj NFC = 61 34f 301
R cgj NFD = 61 34f 301
R cgj NFKC = 61 34f 301
R cgj NFKD = 61 34f 301
R lone NFC = 61 d800 301 62 dc00
R lone NFD = 61 d800 301 62 dc00
R lone NFKC = 61 d800 301 62 dc00
R lone NFKD = 61 d800 301 62 dc00
R astral NFC = 1d157 1d165 20 1d400
R astral NFD = 1d157 1d165 20 1d400
R astral NFKC = 1d157 1d165 20 41
R astral NFKD = 1d157 1d165 20 41
R indic NFC = 9cb 20 bca
R indic NFD = 9c7 9be 20 bc6 bbe
R indic NFKC = 9cb 20 bca
R indic NFKD = 9c7 9be 20 bc6 bbe
R blocked NFC = e0 5ae 315 62
R blocked NFD = 61 5ae 300 315 62
R blocked NFKC = e0 5ae 315 62
R blocked NFKD = 61 5ae 300 315 62
R composeover NFC = e1 327 20 e1 327
R composeover NFD = 61 327 301 20 61 327 301
R composeover NFKC = e1 327 20 e1 327
R composeover NFKD = 61 327 301 20 61 327 301
R starter NFC = ac00 11a7 20 c48
R starter NFD = 1100 1161 11a7 20 c46 c56
R starter NFKC = ac00 11a7 20 c48
R starter NFKD = 1100 1161 11a7 20 c46 c56
R ascii NFC = 70 6c 61 69 6e 20 41 53 43 49 49 20 31 32 33
R ascii NFD = 70 6c 61 69 6e 20 41 53 43 49 49 20 31 32 33
R ascii NFKC = 70 6c 61 69 6e 20 41 53 43 49 49 20 31 32 33
R ascii NFKD = 70 6c 61 69 6e 20 41 53 43 49 49 20 31 32 33
R empty NFC = 
R empty NFD = 
R empty NFKC = 
R empty NFKD = 
R default = e9
R undefined = e9
R bad = THROW RangeError
R null = THROW RangeError
R object = 65 301
R strip = creme-brulee-a-la-facon
R strip2 = Zlutoucky kun
R equal = true
R receiver = THROW TypeError
R number = 12
R sort of marks = 162 61 323 323 323 323 323 323 323 323 323 323 323 323 323 323 323 323 323 323 323 323 307 307 307 307 307 307 307 307 307 307 307 307 307 307 307 307 307 307 307 307
R long string = 400000 200000
R same ascii = true
R END
TEXT

# The conformance list of the Unicode Character Database, when the host has it (the forms of each of its lines).
list=/usr/share/unicode/NormalizationTest.txt.bz2
if [ -f "$list" ]; then
	{
		printf 'var L=`'
		bzcat "$list" | sed -n 's/^\([0-9A-F ]*;[0-9A-F ]*;[0-9A-F ]*;[0-9A-F ]*;[0-9A-F ]*\);.*/\1/p'
		cat <<'JS'
`.trim().split('\n'), bad = 0, i, c, k;
var D = function (s) { return s.split(' ').map(function (x) { return String.fromCodePoint(parseInt(x, 16)); }).join(''); };
for (i = 0; i < L.length; i++) {
  c = L[i].split(';').map(D);
  for (k = 0; k < 5; k++) {
    if (c[k].normalize('NFC') !== c[k < 3 ? 1 : 3] || c[k].normalize('NFD') !== c[k < 3 ? 2 : 4] ||
        c[k].normalize('NFKC') !== c[3] || c[k].normalize('NFKD') !== c[4]) { bad++; if (bad < 10) print('line ' + L[i]); break; }
  }
}
print('NORMALIZE ' + L.length + ' lines, ' + bad + ' wrong');
JS
	} > "$work/list.js"
	timeout 120 "$browser" --js "$work/list.js" > "$work/list.txt" 2>&1
	if ! grep -q '^NORMALIZE [1-9][0-9]* lines, 0 wrong$' "$work/list.txt"; then
		tail -12 "$work/list.txt" | cut -c1-300
		echo "$name: FAIL"
		exit 1
	fi
fi

timeout 60 "$browser" --render --settle-ms=800 --output="$work/page.ppm" --width=400 --height=300 "$work/page.html" 2>&1 |
	sed -n 's/^console: \(R .*\)$/\1/p' > "$work/got"
if diff "$work/expected" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
