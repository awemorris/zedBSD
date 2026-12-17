#!/bin/sh
# Mutation check of tests/settings-slider-release-host-test.c.
#
#   sh tests/settings-slider-release-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of Settings' widgets.c or
# libkeiland's widgets.c; the test must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/settings-slider-release-mut}
D=userland/desktop
survived=0
n=0

# mutate ID FILE PERL-EXPRESSION: applies the expression to a copy of FILE (one of the two widgets.c) and runs the test on it.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/settings" "$dir/ui"
	ln -sfn "$ROOT/$D/artwork" "$dir/artwork"
	cp "$ROOT/$file" "$dir/copy.c"
	perl -0pi -e "$expr" "$dir/copy.c"
	if cmp -s "$ROOT/$file" "$dir/copy.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	case $file in
	*settings/widgets.c)
		mv "$dir/copy.c" "$dir/settings/widgets.c"
		se=$dir/settings/widgets.c
		kl=$ROOT/$D/libkeiland/ui/widgets.c
		;;
	*)
		mv "$dir/copy.c" "$dir/ui/widgets.c"
		se=$ROOT/$D/settings/widgets.c
		kl=$dir/ui/widgets.c
		;;
	esac
	if ! (cd "$ROOT" && SE_WIDGETS_C=$se KL_WIDGETS_C=$kl sh tests/settings-slider-release-host-test.sh "$dir/out") >"$dir/run.log" 2>&1; then
		if grep -q '^FAIL (build)' "$dir/run.log"; then
			echo "$id: DID NOT BUILD"
			survived=$((survived + 1))
		else
			echo "$id: KILLED ($(grep -c '^FAIL: ' "$dir/run.log") checks failed)"
		fi
	else
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	fi
}

# M1: Settings draws its sliders without KL_SLIDER_HELD (the knob follows the pointer).
mutate M1 $D/settings/widgets.c 's/flags = KL_SLIDER_HELD;/flags = 0U;/'
# M2: libkeiland's slider moves the value to the pointer though KL_SLIDER_HELD is set.
mutate M2 $D/libkeiland/ui/widgets.c 's/if \(!held && \(state/if ((state/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
