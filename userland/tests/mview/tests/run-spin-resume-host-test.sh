#!/bin/sh
# Host test of the mview spin clock across a time the window was not seen
# (main_spin_turn and main_spin_resume cut out of main.c).
# Last line: mview-spin-resume-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

root=$(cd "$(dirname "$0")/../../../.." && pwd)
mview="$root/userland/tests/mview"
work="$root/build/tmp/mview-spin-resume-host"
mkdir -p "$work" || exit 1

# Cut the spin's rate, record and functions out of main.c, in file order.
awk '
	/^#define[[:space:]]+MAIN_SPIN_RATE[[:space:]]/ { print; next }
	/^struct main_spin \{$/ { record = 1 }
	record { print; if ($0 == "};") record = 0; next }
	{ lines[NR] = $0 }
	END {
		for (i = 1; i <= NR; i++) {
			if (index(lines[i], "main_seconds(") == 1 ||
			    index(lines[i], "main_spin_turn(") == 1 ||
			    index(lines[i], "main_spin_resume(") == 1 ||
			    index(lines[i], "main_time_add(") == 1) {
				for (j = i - 1; j <= NR; j++) {
					print lines[j]
					if (lines[j] == "}")
						break
				}
			}
		}
	}' "$mview/main.c" >"$work/mview-spin.inc"

for name in MAIN_SPIN_RATE "struct main_spin" "main_seconds(" "main_spin_turn(" "main_spin_resume(" "main_time_add("; do
	if ! grep -q "$name" "$work/mview-spin.inc"; then
		echo "mview-spin-resume-host-test: FAIL (extract $name)"
		exit 1
	fi
done

if ! ${CC:-cc} -std=c99 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$work" "$mview/tests/spin-resume-host-test.c" \
    -o "$work/spin-resume-host-test"; then
	echo "mview-spin-resume-host-test: FAIL (build)"
	exit 1
fi

timeout 60 "$work/spin-resume-host-test"
