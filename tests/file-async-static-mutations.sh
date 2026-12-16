#!/bin/sh
# Mutation check of tests/file-async-static-test.sh.
#
#   sh tests/file-async-static-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of one source; the static test, run
# with that copy, must FAIL (its log holds a "FAIL:" line).  Prints `Sn: KILLED`
# or `Sn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived or did not apply.  The unmutated sources must pass first.  The
# tree's sources are not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/file-async-static-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# mutate VAR SOURCE ID OLD NEW: replaces the first OLD (an exact string) with
# NEW in a copy of SOURCE and runs the static test with VAR naming the copy.
mutate() {
	var=$1
	src=$2
	id=$3
	n=$((n + 1))
	if ! SRC=$src OUT=$WORK/$id.copy OLD=$4 NEW=$5 /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(s.replace(os.environ["OLD"], os.environ["NEW"], 1))
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if env "$var=$WORK/$id.copy" sh "$ROOT/tests/file-async-static-test.sh" "$ROOT" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^FAIL: ' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -m1 '^FAIL: ' "$WORK/$id.log"))"
	else
		echo "$id: FAILED WITHOUT A CHECK"
		survived=$((survived + 1))
	fi
}

sh "$ROOT/tests/file-async-static-test.sh" "$ROOT" >"$WORK/base.log" 2>&1 ||
	{ echo "unmutated sources fail"; cat "$WORK/base.log"; exit 1; }

POLL=$ROOT/src/kern/vfs/poll.c
FILE=$ROOT/src/kern/vfs/file.c
SYSCALL=$ROOT/src/kern/syscall.c
SOCKET=$ROOT/src/kern/net/socket-file.c
PIPE=$ROOT/src/kern/vfs/pipe.c
PROCESS=$ROOT/src/kern/proc/process.c

# S1: a change of an object does not call the registry.
mutate POLL_C "$POLL" S1 '	file_async_notify(object);' '	(void)object;'
# S2: the registry is called with the poll channel still locked.
mutate POLL_C "$POLL" S2 '	spin_unlock_irqrestore(&channel.lock, irq);

	/* Tells the owners of the files that follow this object, once no lock is held here. */
	file_async_notify(object);' '	file_async_notify(object);

	spin_unlock_irqrestore(&channel.lock, irq);'
# S3: a file that is closed is not forgotten.
mutate FILE_C "$FILE" S3 '		file_async_forget(file);' '		(void)file;'
# S4: every closed file is forgotten, with the registry taking its lock for each.
mutate FILE_C "$FILE" S4 '	if ((file_status_flags_get(file) & O_ASYNC) != 0)
		file_async_forget(file);' '	file_async_forget(file);'
# S5: FIOASYNC is not answered by the system call layer.
mutate SYSCALL_C "$SYSCALL" S5 'if (args[1] == FIOASYNC) {' 'if (args[1] == 0) {'
# S6: F_SETFL fails for a file that cannot be followed.
mutate SYSCALL_C "$SYSCALL" S6 'error != 0 && error != ENOTTY' 'error != 0'
# S7: open does not ignore O_ASYNC.
mutate SYSCALL_C "$SYSCALL" S7 'flags & ~(O_CLOEXEC | O_CLOFORK | O_ASYNC)' 'flags & ~(O_CLOEXEC | O_CLOFORK)'
# S8: the registry is never initialized.
mutate SYSCALL_C "$SYSCALL" S8 '	file_async_init();
' ''
# S9: a pipe end follows nothing.
mutate PIPE_C "$PIPE" S9 '	/* Reports the pipe the end belongs to. */
	return file->f_data;' '	/* Reports the pipe the end belongs to. */
	return NULL;'
# S10: a FIFO has no key.
mutate PIPE_C "$PIPE" S10 '	.async_key = pipe_async_key,
	.close = pipe_close_file,
};

/*
 * Tests whether' '	.close = pipe_close_file,
};

/*
 * Tests whether'
# S11: a socket is followed without being marked watched.
mutate SOCKET_FILE_C "$SOCKET" S11 '	socket_poll_watch(socket);

	/* Reports the socket, which the poll and the wake-ups name. */' '	/* Reports the socket, which the poll and the wake-ups name. */'
# S12: a socket has no key.
mutate SOCKET_FILE_C "$SOCKET" S12 '	.async_key = socket_file_async_key,
' ''
# S13: a group is looked up by session as well.
mutate PROCESS_C "$PROCESS" S13 'member->pgrp == pgrp) {
			(void)signal_send_process(member, signo);
			found = 1;
		}

		process_release(member);
		member = process_find_next_ref(cursor);
	}

	/* Reports an empty group as ESRCH. */
	if (!found)
		return ESRCH;

	/* Succeeded: every member was signaled. */' 'member->pgrp == pgrp && member->session != 0) {
			(void)signal_send_process(member, signo);
			found = 1;
		}

		process_release(member);
		member = process_find_next_ref(cursor);
	}

	/* Reports an empty group as ESRCH. */
	if (!found)
		return ESRCH;

	/* Succeeded: every member was signaled. */'
# S14: the registry is not built.
mutate KERNEL_MK "$ROOT/mk/kernel.mk" S14 '	src/kern/vfs/file-async.c \
' ''
# S15: O_ASYNC takes another value.
mutate FCNTL_H "$ROOT/include/uapi/fcntl.h" S15 '#define O_ASYNC     0x0040' '#define O_ASYNC     0x0020'
# S16: FIOASYNC takes another number.
mutate IOCTL_H "$ROOT/include/uapi/ioctl.h" S16 "_IOW('f', 125, int)" "_IOW('f', 124, int)"

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
