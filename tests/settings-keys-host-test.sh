#!/bin/sh
# Drives Settings' pages with the keyboard alone, with the host renderer:
# Tab and Shift+Tab round a page's controls, Space and Enter press the one
# ringed, Left and Right step a slider, and Esc, a press and another page
# drop the ring.  The expected values come from the settings' ranges and the
# Power page's tables of times.  Last line: settings-keys-host-test: PASS or FAIL.
#
#   sh tests/settings-keys-host-test.sh [OUTPUT]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."
top="$(pwd -P)"
base="${1:-$top/build/tmp/settings-keys}"
mkdir -p "$base"
out="$(mktemp -d "$base/run-XXXXXX")"

SANITIZE=address,undefined sh tests/settings-host-build.sh "$out/build" > "$out/build.log" 2>&1 || {
	cat "$out/build.log" >&2
	echo "settings-keys-host-test: FAIL (build)"
	exit 1
}

status=0

# run NAME PAGE ACTION...: the actions on the page, its own home, the log in NAME.log, its keyboard's lines in NAME.got.
run() {
	name=$1
	page=$2
	shift 2
	mkdir -p "$out/$name-home"
	if ! ASAN_OPTIONS=detect_leaks=0 HOST_HOME="$out/$name-home" timeout 60 \
		"$out/build/settings-render" --page="$page" "$@" \
		> "$out/$name.stdout" 2> "$out/$name.log"; then
		echo "$name: settings-render exited with an error"
		tail -20 "$out/$name.log"
		status=1
	fi
	sed -n -e 's/^ZSETTINGS \(KEYS .*\)$/\1/p' -e 's/^ZSETTINGS LOOK set \(.*\) error=0$/\1/p' "$out/$name.log" > "$out/$name.got"
}

# check NAME: the keyboard's lines are those expected on the standard input.
check() {
	cat > "$out/$1.want"
	if ! diff -u "$out/$1.want" "$out/$1.got"; then
		echo "$1: FAIL"
		status=1
	fi
}

# Tab is 15 (Shift 1, Ctrl 2), Space 57, Enter 28, Esc 1, Left 105, Right 106, Down 108.
# The Keyboard page: the repeat rate (4; 5 to 60, 25) and delay (5; 150 to 1000 by 10, 400), the two swaps (10, 11) and the layouts (12 to 17).
run keyboard keyboard \
	key=15 key=106 key=105 key=105 \
	key=15 key=106 key=105 \
	key=15 key=106 key=57 key=28 repeat=57 \
	key=15:1 key=1 key=57 \
	key=15:1 hits key=15 \
	click=600,30 key=57 \
	key=15 key=15:2 key=108 key=57
check keyboard <<'END'
KEYS control=4
key=keyboard.repeat.rate value=26
key=keyboard.repeat.rate value=25
key=keyboard.repeat.rate value=24
KEYS control=5
key=keyboard.repeat.delay value=410
key=keyboard.repeat.delay value=400
KEYS control=10
key=keyboard.swap.ctrl_caps value=1
key=keyboard.swap.ctrl_caps value=0
KEYS control=5
KEYS control=17
KEYS control=4
KEYS control=4
END

# The last control lies below the window at first; Shift+Tab to it scrolls it into sight.
if ! awk '$2 == "kind=5" && $3 == "index=17" { split($5, y, "="); split($7, h, "="); if (y[2] >= 0 && y[2] + h[2] <= 800) seen = 1 } END { exit !seen }' "$out/keyboard.stdout"; then
	echo "keyboard: the control reached is not in sight"
	status=1
fi

# The slider's ends: 20 steps down from 25 reach 5, and one more stays.
lefts=""
i=0
while [ "$i" -lt 21 ]; do
	lefts="$lefts key=105"
	i=$((i + 1))
done
# shellcheck disable=SC2086
run ends keyboard key=15 $lefts
if [ "$(tail -2 "$out/ends.got" | tr '\n' ' ')" != "key=keyboard.repeat.rate value=5 key=keyboard.repeat.rate value=5 " ]; then
	echo "ends: FAIL: $(tail -2 "$out/ends.got")"
	status=1
fi

# The Power page's sliders step through their times: sleep is Never, 5, 10...; the lock's is Never, 1...
run power power \
	key=15 key=106 key=106 key=105 key=105 key=105 \
	key=15 key=15 key=106
check power <<'END'
KEYS control=2
key=power.sleep.ac value=5
key=power.sleep.ac value=10
key=power.sleep.ac value=5
key=power.sleep.ac value=0
key=power.sleep.ac value=0
KEYS control=3
KEYS control=4
key=power.lock value=1
END

# The Appearance page: the dark switch (2), the eight accent swatches (90 to 97), the look (4) and opacity (1) controls; opacity 85 to 100 starts at 100.
run appearance appearance \
	key=15 key=15 key=15 key=57 \
	key=15 key=15 key=15 key=15 key=15 key=15 key=15 key=15 key=105 key=105 key=106
check appearance <<'END'
KEYS control=2
KEYS control=90
KEYS control=91
key=appearance.accent value=1
KEYS control=92
KEYS control=93
KEYS control=94
KEYS control=95
KEYS control=96
KEYS control=97
KEYS control=4
KEYS control=1
key=window.opacity value=99
key=window.opacity value=98
key=window.opacity value=99
END

# The Touchpad page: the speed (7), acceleration (8), scroll speed (18) and natural (9) controls; the scroll speed (25 to 300
# by 5, 100) is sent while its slider moves and again when it is let go.
run touchpad touchpad \
	key=15 key=15 key=15 key=106 key=105 key=15
check touchpad <<'END'
KEYS control=7
KEYS control=8
KEYS control=18
key=touchpad.scroll-speed value=105
key=touchpad.scroll-speed value=105
key=touchpad.scroll-speed value=100
key=touchpad.scroll-speed value=100
KEYS control=9
END

# Home has no control of its own: Tab does nothing.
run home home key=15 key=57 key=106
check home </dev/null

if [ "$status" -ne 0 ]; then
	echo "settings-keys-host-test: FAIL"
	exit 1
fi
echo "settings-keys-host-test: PASS"
