#!/bin/sh
# Checks Intl's named time zones: the offsets and names of zones across daylight
# saving time changes (north and south), a change of the past, a zone that gave
# up daylight saving time, the names in two languages, the identifiers
# resolvedOptions gives and supportedValuesOf lists.
# Last line: browser-intl-zones-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-intl-zones-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-intl-zones}
name=browser-intl-zones-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'EOT'
<!doctype html><meta charset="utf-8"><body><script>
function plain(s) { return s.replace(/\u202f/g, ' '); }
function at(locale, zone, t, style) {
  var f = new Intl.DateTimeFormat(locale, { timeZone: zone, hour: 'numeric', minute: '2-digit', timeZoneName: style || 'short' });
  return plain(f.format(t));
}
function line(label, value) { console.log('R ' + label + ' = ' + value); }
function ny(label, t) { line(label, at('en-US', 'America/New_York', t)); }
ny('ny-winter', Date.UTC(2024, 0, 15, 12, 0));
ny('ny-summer', Date.UTC(2024, 6, 15, 12, 0));
ny('ny-before-start', Date.UTC(2024, 2, 10, 6, 59));
ny('ny-start', Date.UTC(2024, 2, 10, 7, 0));
ny('ny-before-end', Date.UTC(2024, 10, 3, 5, 59));
ny('ny-end', Date.UTC(2024, 10, 3, 6, 0));
ny('ny-1974', Date.UTC(1974, 0, 15, 12, 0));
ny('ny-2040', Date.UTC(2040, 6, 15, 12, 0));
line('london-before', at('en-US', 'Europe/London', Date.UTC(2024, 2, 31, 0, 59)));
line('london-start', at('en-US', 'Europe/London', Date.UTC(2024, 2, 31, 1, 0)));
line('london-long', at('en-US', 'Europe/London', Date.UTC(2024, 6, 15, 12, 0), 'long'));
line('sydney-january', at('en-US', 'Australia/Sydney', Date.UTC(2024, 0, 15, 12, 0)));
line('sydney-july', at('en-US', 'australia/sydney', Date.UTC(2024, 6, 15, 12, 0)));
line('kolkata', at('en-US', 'Asia/Kolkata', Date.UTC(2024, 0, 15, 12, 0)));
line('mexico-2021', at('en-US', 'America/Mexico_City', Date.UTC(2021, 6, 15, 12, 0)));
line('mexico-2024', at('en-US', 'America/Mexico_City', Date.UTC(2024, 6, 15, 12, 0)));
line('paris', new Date(Date.UTC(2024, 6, 15, 12, 0)).toLocaleString('en-US', { timeZone: 'Europe/Paris' }).replace(/\u202f/g, ' '));
line('ja-tokyo', new Intl.DateTimeFormat('ja-JP', { timeZone: 'Japan', timeZoneName: 'short' }).formatToParts(0).filter(function (p) { return p.type === 'timeZoneName'; })[0].value);
line('ja-ny-long', new Intl.DateTimeFormat('ja-JP', { timeZone: 'US/Eastern', timeZoneName: 'long' }).formatToParts(0).filter(function (p) { return p.type === 'timeZoneName'; })[0].value);
function zoneOf(z) { try { return new Intl.DateTimeFormat('en', { timeZone: z }).resolvedOptions().timeZone; } catch (e) { return e.name; } }
line('ids', ['asia/kolkata', 'JAPAN', 'Asia/Calcutta', 'etc/utc', 'Mars/Olympus_Mons'].map(zoneOf).join(' '));
var zones = Intl.supportedValuesOf('timeZone');
line('list', ['America/New_York', 'Asia/Tokyo', 'UTC', 'Etc/UTC', 'Japan'].map(function (z) { return zones.indexOf(z) >= 0; }).join(' '));
line('sorted', zones.join() === zones.slice().sort().join());
</script>
EOT

cat > "$work/expected" <<'EOT'
R ny-winter = 7:00 AM EST
R ny-summer = 8:00 AM EDT
R ny-before-start = 1:59 AM EST
R ny-start = 3:00 AM EDT
R ny-before-end = 1:59 AM EDT
R ny-end = 1:00 AM EST
R ny-1974 = 8:00 AM EDT
R ny-2040 = 8:00 AM EDT
R london-before = 12:59 AM GMT
R london-start = 2:00 AM GMT+1
R london-long = 1:00 PM British Summer Time
R sydney-january = 11:00 PM GMT+11
R sydney-july = 10:00 PM GMT+10
R kolkata = 5:30 PM GMT+5:30
R mexico-2021 = 7:00 AM CDT
R mexico-2024 = 6:00 AM CST
R paris = 7/15/2024, 2:00:00 PM
R ja-tokyo = JST
R ja-ny-long = 米国東部標準時
R ids = Asia/Kolkata Japan Asia/Calcutta UTC RangeError
R list = true true true false false
R sorted = true
EOT

TZ=Asia/Tokyo timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
sed -n 's/^.*\(R [a-z0-9-]* = .*\)$/\1/p' "$work/test.out" > "$work/got"
if diff "$work/expected" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
