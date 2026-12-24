#!/bin/sh
# Breaks userland/base/ed/main.c on purpose and checks that text-regex-tools-host-test.sh notices.
#
#   sh tests/text-regex-tools-host-test-mutations.sh
#
# Each mutant is a copy of main.c with one place changed by sed, built and run
# by the test script through ED_SOURCE.  A mutant that the test passes is a
# hole in the test.  The copies are left in build/tmp/text-regex-tools-mutants.
# It is not to be run by root, as some cases are left out for root.  The last
# line is "ed mutations: PASS" when every mutant failed the test.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
SOURCE=userland/base/ed/main.c
MUTANTS=$ROOT/build/tmp/text-regex-tools-mutants
mkdir -p "$MUTANTS"

SURVIVORS=0

# Runs one mutant: $1 is its name, $2 the sed script that makes it.
mutate() {
	name=$1
	script=$2
	file=$MUTANTS/$name.c
	sed "$script" "$SOURCE" >"$file"
	if cmp -s "$SOURCE" "$file"; then
		echo "mutant $name: the change did not apply"
		SURVIVORS=$((SURVIVORS + 1))
		return
	fi
	if ED_SOURCE=$file sh tests/text-regex-tools-host-test.sh "$MUTANTS/$name" >"$MUTANTS/$name.log" 2>&1; then
		echo "mutant $name: SURVIVED"
		SURVIVORS=$((SURVIVORS + 1))
	elif grep -q '^DIFF ' "$MUTANTS/$name.log"; then
		echo "mutant $name: killed"
	else
		echo "mutant $name: did not build or run (see $MUTANTS/$name.log)"
		SURVIVORS=$((SURVIVORS + 1))
	fi
}

# A failed write leaves the buffer counted as unchanged.
mutate failed-unmarked '/The buffer may now hold the only copy/,/errno = saved;/s/editor->modified = 1;/;/'

# What was printed stays behind what is written to the same place.
mutate no-flush 's/(void)fflush(stdout);$/;/'

# The old contents go at the open, before anything is held back.
mutate open-truncates 's/O_WRONLY | O_CREAT, 0666/O_WRONLY | O_CREAT | O_TRUNC, 0666/'

# SIGINT, SIGHUP or SIGTERM does not wait for the file to be whole.
mutate int-not-held 's/(void)sigaddset(&blocked, SIGINT);/;/'
mutate hup-not-held 's/(void)sigaddset(&blocked, SIGHUP);/;/'
mutate term-not-held 's/(void)sigaddset(&blocked, SIGTERM);/;/'

# A device and a FIFO hold the signals back too.
mutate device-held '/sigemptyset(&blocked);/,/sigprocmask(SIG_BLOCK/s/if (regular) {$/if (1) {/'

# The signals stay held back after the write.
mutate mask-kept 's/(void)sigprocmask(SIG_SETMASK, &previous_mask, NULL);/;/'

# A pipe without a reader ends ed, and SIGPIPE stays ignored after a write.
mutate pipe-kills 's/(void)sigaction(SIGPIPE, &ignore, &previous_pipe);/(void)sigaction(SIGPIPE, NULL, \&previous_pipe);/'
mutate pipe-kept-ignored 's/(void)sigaction(SIGPIPE, &previous_pipe, NULL);/;/'

# The limit of the file size ends ed.
mutate size-kills 's/(void)sigaction(SIGXFSZ, &ignore, &previous_size);/(void)sigaction(SIGXFSZ, NULL, \&previous_size);/'

# A descriptor that is held already is emptied as one opened afresh, or an
# appending one at its start is.
mutate held-emptied 's/if (fresh)$/if (regular)/'
mutate append-emptied 's/else if ((flags & O_APPEND) == 0)$/else/'

# A failure of the close is not reported.
mutate close-lost 's/if (closed != 0 && error == 0) {/if (0) {/'

# The end of a terminal's input stays, and ed ends at the next command.
mutate end-kept 's/clearerr(stream);$/;/'

# wq writes to a file named q.
mutate wq-writes "s/if (command == 'w' && \\*cursor == 'q') {/if (0) {/"

# A global command that matched no line forgets earlier changes.
mutate global-forgets 's/if (count != 0)$/editor->modified = count != 0; if (0)/'

# A read that failed does not close its file.
mutate read-left-open 's/closed = fclose(stream);/closed = status == 0 ? fclose(stream) : 0;/'

# The lines of a read that failed part way do not count as a change.
mutate read-unmarked '/The line stays in the buffer also/{
n
s/editor->modified = 1;/;/
}'

if [ "$SURVIVORS" -eq 0 ]; then
	echo "ed mutations: PASS"
	exit 0
fi
echo "ed mutations: FAIL ($SURVIVORS survived)"
exit 1
