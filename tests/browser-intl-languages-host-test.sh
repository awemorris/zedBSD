#!/bin/sh
# Checks Intl in the desktop's languages beyond English and Japanese (French,
# Spanish, German and Chinese): dates, numbers, currencies, plural categories,
# relative times, lists and units; the units of the standard's list; and
# Intl.Locale.
# Last line: browser-intl-languages-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-intl-languages-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-intl-languages}
name=browser-intl-languages-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Spaces that do not break are written ~ (narrow) and _ in the lines.
cat > "$work/test.html" <<'EOT'
<!doctype html><meta charset="utf-8"><body><script>
function show(s) { return String(s).replace(/\u202f/g, '~').replace(/\u00a0/g, '_'); }
function line(k, v) { console.log('R ' + k + ' = ' + show(v)); }
var t = Date.UTC(2024, 8, 18, 21, 40, 0);
['fr', 'es', 'de', 'zh'].forEach(function (l) {
  line(l + '-date', new Intl.DateTimeFormat(l, { dateStyle: 'long', timeStyle: 'short' }).format(t));
  line(l + '-number', new Intl.NumberFormat(l).format(1234567.5));
  line(l + '-usd', new Intl.NumberFormat(l, { style: 'currency', currency: 'USD' }).format(1234.5));
  line(l + '-compact', new Intl.NumberFormat(l, { notation: 'compact', compactDisplay: 'long' }).format(2500000000));
  line(l + '-plural', [0, 1, 2, 1000000].map(function (v) { return new Intl.PluralRules(l).select(v); }).join());
  line(l + '-relative', new Intl.RelativeTimeFormat(l, { numeric: 'auto' }).format(-1, 'day') + ' ; ' + new Intl.RelativeTimeFormat(l).format(5, 'hour'));
  line(l + '-list', new Intl.ListFormat(l).format(['a', 'b', 'c']) + ' ; ' + new Intl.ListFormat(l, { type: 'disjunction' }).format(['a', 'b']));
  line(l + '-unit', new Intl.NumberFormat(l, { style: 'unit', unit: 'kilometer-per-hour', unitDisplay: 'long' }).format(5));
});
line('es-e', new Intl.ListFormat('es').format(['padres', 'hijos']) + ' ; ' + new Intl.ListFormat('es').format(['agua', 'hielo']) + ' ; ' + new Intl.ListFormat('es', { type: 'disjunction' }).format(['siete', 'ocho']));
line('en-units', ['kilometer', 'day', 'celsius', 'percent'].map(function (u) { return new Intl.NumberFormat('en', { style: 'unit', unit: u }).format(-2); }).join(' ; '));
line('en-compound', new Intl.NumberFormat('en', { style: 'unit', unit: 'megabyte-per-second' }).format(3) + ' ; ' + new Intl.NumberFormat('en', { style: 'unit', unit: 'liter-per-kilometer', unitDisplay: 'long' }).format(1));
line('ja-unit', new Intl.NumberFormat('ja', { style: 'unit', unit: 'kilometer-per-hour', unitDisplay: 'long' }).formatToParts(-3).map(function (p) { return p.type + ':' + p.value; }).join('|'));
line('unit-list', Intl.supportedValuesOf('unit').length);
function thrown(f) { try { f(); return 'none'; } catch (e) { return e.name; } }
line('errors', thrown(function () { new Intl.NumberFormat('en', { style: 'unit', unit: 'furlong' }); }) + ' ' + thrown(function () { new Intl.ListFormat('en').format([1]); }));
var loc = new Intl.Locale('zh-TW', { hourCycle: 'h12' });
line('locale', [loc.toString(), loc.baseName, loc.language, loc.region, loc.hourCycle, loc.maximize().baseName].join(' '));
line('locale-max', new Intl.Locale('en').maximize() + ' ' + new Intl.Locale('ja-Jpan-JP').minimize() + ' ' + Intl.getCanonicalLocales([new Intl.Locale('fr-fr')]));
</script>
EOT

cat > "$work/expected" <<'EOT'
R fr-date = 19 septembre 2024 à 06:40
R fr-number = 1~234~567,5
R fr-usd = 1~234,50_$US
R fr-compact = 2,5 milliards
R fr-plural = one,one,other,many
R fr-relative = hier ; dans 5 heures
R fr-list = a, b et c ; a ou b
R fr-unit = 5_kilomètres par heure
R es-date = 19 de septiembre de 2024 a las 6:40
R es-number = 1.234.567,5
R es-usd = 1234,50_US$
R es-compact = 2,5 mil millones
R es-plural = other,one,other,many
R es-relative = ayer ; dentro de 5 horas
R es-list = a, b y c ; a o b
R es-unit = 5 kilómetros por hora
R de-date = 19. September 2024 um 06:40
R de-number = 1.234.567,5
R de-usd = 1.234,50_$
R de-compact = 2,5 Milliarden
R de-plural = other,one,other,other
R de-relative = gestern ; in 5 Stunden
R de-list = a, b und c ; a oder b
R de-unit = 5 Kilometer pro Stunde
R zh-date = 2024年9月19日 06:40
R zh-number = 1,234,567.5
R zh-usd = US$1,234.50
R zh-compact = 25亿
R zh-plural = other,other,other,other
R zh-relative = 昨天 ; 5小时后
R zh-list = a、b和c ; a或b
R zh-unit = 每小时5公里
R es-e = padres e hijos ; agua y hielo ; siete u ocho
R en-units = -2 km ; -2 days ; -2°C ; -2%
R en-compound = 3 MB/s ; 1 liter per kilometer
R ja-unit = unit:時速|literal: |minusSign:-|integer:3|literal: |unit:キロメートル
R unit-list = 45
R errors = RangeError TypeError
R locale = zh-TW-u-hc-h12 zh-TW zh TW h12 zh-Hant-TW
R locale-max = en-Latn-US ja fr-FR
EOT

TZ=Asia/Tokyo timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
sed -n 's/^.*\(R [a-z0-9-]* = .*\)$/\1/p' "$work/test.out" > "$work/got"
if diff "$work/expected" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
