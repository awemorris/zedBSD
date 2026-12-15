#!/bin/sh
# Breaks userland/base/compress/main.c on purpose and checks that compress-host-test.sh notices.
#
#   sh tests/compress-host-test-mutations.sh
#
# Each mutant is a copy of main.c with one line changed by sed, built and run by the test
# script through COMPRESS_SOURCE.  A mutant that the test passes is a hole in the test.
# The copies are left in build/tmp/ws432-host/compress-mutants.  The last line is
# "compress mutations: PASS" when every mutant failed the test.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
SOURCE=userland/base/compress/main.c
MUTANTS=$ROOT/build/tmp/ws432-host/compress-mutants
mkdir -p "$MUTANTS"

SURVIVORS=0

# Runs one mutant: $1 is its name, $2 the sed script that makes it.
mutate() {
	name=$1
	script=$2
	file=$MUTANTS/$name.c
	sed "$script" "$SOURCE" > "$file"
	if cmp -s "$SOURCE" "$file"; then
		echo "mutant $name: the change did not apply"
		SURVIVORS=$((SURVIVORS + 1))
		return
	fi
	if COMPRESS_SOURCE=$file sh tests/compress-host-test.sh > "$MUTANTS/$name.log" 2>&1; then
		echo "mutant $name: SURVIVED"
		SURVIVORS=$((SURVIVORS + 1))
	elif grep -q '^FAIL case' "$MUTANTS/$name.log"; then
		echo "mutant $name: killed"
	else
		echo "mutant $name: did not build or run (see $MUTANTS/$name.log)"
		SURVIVORS=$((SURVIVORS + 1))
	fi
}

# The report of a file that would grow is lost, as when only status 1 was counted.
mutate exit2 's/else if (result == 2 \&\& status == 0)/else if (result == 99 \&\& status == 0)/'

# The default gzip level becomes 9.
mutate level9 's/options->bits = COMPRESS_LEVEL_DEFAULT;/options->bits = 9;/'

# The input's times are not copied to the output.
mutate times 's/error = futimens(output, times);/error = futimens(output, times[0].tv_nsec >= 0 ? NULL : times);/'

# The input's mode is not copied to the output.
mutate mode 's/error = fchmod(output, input_stat->st_mode \& 07777);/error = 0;/'

# A failed unlink of the input keeps the output even without -f.
mutate keepoutput 's/^\tunlink(output_path);$/\terror_path(output_path);/'

# The format of an expansion is taken as lzw whatever the first bytes say.
mutate format 's/if (prefix\[1\] == 0x8b)/if (prefix[1] == 0x00)/'

# -g is ignored.
mutate gflag 's/options.algorithm = COMPRESS_ALGORITHM_GZIP;$/options.algorithm = options.algorithm;/'

# An existing output is overwritten without asking.
mutate overwrite 's/if (exists == 0 \&\& !options->force) {/if (exists == 0 \&\& options->force) {/'

if [ "$SURVIVORS" -eq 0 ]; then
	echo "compress mutations: PASS"
	exit 0
fi
echo "compress mutations: FAIL ($SURVIVORS survived)"
exit 1
