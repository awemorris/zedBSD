#!/bin/sh
# Mutation suite for tests/userfs-channel-host-test.c against src/kern/fs/userfs-channel.c.
#
#   sh tests/userfs-channel-host-test-mutations.sh
#
# Applies each targeted defect to a copy of src/kern/fs/userfs-channel.c,
# builds tests/userfs-channel-host-test.c with ASan/UBSan and TSan, and
# verifies that the test fails.  Any mutation whose pattern does not match,
# fails to build, or survives fails the script.
#
# Second-to-last line: "checks: <N>"
# Last line: "userfs-channel-host-test-mutations.sh: PASS" or ": FAIL"
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/userfs-channel-mut.XXXXXX") || exit 1
echo "work directory: $WORK"

total=0
killed=0
failed=0

finish()
{
	echo "checks: $total"
	if [ "$failed" -ne 0 ] || [ "$total" -eq 0 ] || [ "$killed" -ne "$total" ]; then
		echo "userfs-channel-host-test-mutations.sh: FAIL"
		exit 1
	fi
	echo "userfs-channel-host-test-mutations.sh: PASS"
	exit 0
}

CC=
for cand in clang gcc; do
	if command -v "$cand" >/dev/null 2>&1; then
		CC=$cand
		break
	fi
done
if [ -z "$CC" ]; then
	echo "no host compiler found"
	failed=1
	finish
fi

for f in src/kern/fs/userfs-channel.c src/kern/fs/userfs-internal.h \
    src/kern/fs/userfs-check.c src/kern/fs/userfs-queue.c \
    tests/userfs-host-stubs.c tests/userfs-host-stubs.h \
    tests/userfs-channel-host-test.c; do
	if [ ! -f "$f" ]; then
		echo "missing source: $f"
		failed=1
		finish
	fi
done

SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"

# Compile shared objects once for fast mutation iterations.
for pair in \
    "check:src/kern/fs/userfs-check.c" \
    "queue:src/kern/fs/userfs-queue.c" \
    "stubs:tests/userfs-host-stubs.c"; do
	name=${pair%%:*}
	src=${pair#*:}
	if ! "$CC" -std=c11 -pedantic -O1 -g -pthread -Wall -Wextra -Werror \
	    -DUSERFS_HOST_TEST -DO_EXEC=0x0003 $SAN \
	    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
	    -c "$ROOT/$src" -o "$WORK/$name.o" >"$WORK/build-$name.log" 2>&1; then
		echo "shared compile failed: $src"
		failed=1
		finish
	fi
done

run_mut()
{
	id=$1
	old_text=$2
	new_text=$3

	total=$((total + 1))
	mdir="$WORK/$id"
	mkdir -p "$mdir" || { failed=1; return; }
	mut_src="$mdir/userfs-channel.c"

	if ! MUT_SRC="$ROOT/src/kern/fs/userfs-channel.c" MUT_DST="$mut_src" \
	    MUT_OLD="$old_text" MUT_NEW="$new_text" /usr/bin/python3 -I - <<'PY'
import os, sys

src = open(os.environ["MUT_SRC"], "r").read()
old = os.environ["MUT_OLD"]
new = os.environ["MUT_NEW"]
if old not in src:
    sys.stderr.write("pattern not found\n")
    sys.exit(2)
out = src.replace(old, new, 1)
if out == src:
    sys.stderr.write("replacement made no change\n")
    sys.exit(3)
open(os.environ["MUT_DST"], "w").write(out)
PY
	then
		echo "$id: FAIL (pattern not found)"
		failed=1
		return
	fi

	if ! timeout 120 "$CC" -std=c11 -pedantic -O1 -g -pthread -Wall -Wextra -Werror \
	    -DUSERFS_HOST_TEST -DO_EXEC=0x0003 \
	    -DUSERFS_CHANNEL_SOURCE="\"$mut_src\"" $SAN \
	    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
	    -c "$ROOT/tests/userfs-channel-host-test.c" -o "$mdir/test.o" \
	    >"$mdir/build.log" 2>&1; then
		echo "$id: FAIL (compile error, see $mdir/build.log)"
		failed=1
		return
	fi

	if ! timeout 120 "$CC" -pthread $SAN \
	    "$WORK/check.o" "$WORK/queue.o" "$WORK/stubs.o" "$mdir/test.o" \
	    -o "$mdir/test" >>"$mdir/build.log" 2>&1; then
		echo "$id: FAIL (link error, see $mdir/build.log)"
		failed=1
		return
	fi

	if timeout 30 "$mdir/test" >"$mdir/run.log" 2>&1 </dev/null; then
		echo "$id: SURVIVED (see $mdir/run.log)"
		failed=1
	else
		killed=$((killed + 1))
		reason=$(grep -m1 -E '^FAIL|^LEAK|ERROR|runtime error' "$mdir/run.log")
		echo "$id: KILLED (${reason:-exit nonzero})"
	fi
}

# M1: wakes DONE waiter after releasing conn->lock in userfs_ioctl_reply.
run_mut M1 '	if (finish_rc == 0) {
		/* Wakes the live waiter inside the lock and never touches pending afterward. */
		waitq_wake_all(&pending->waitq);

		spin_unlock_irqrestore(&conn->lock, irq);

		userfs_connection_release(conn);
		return 0;
	}' '	if (finish_rc == 0) {
		spin_unlock_irqrestore(&conn->lock, irq);
		waitq_wake_all(&pending->waitq);
		userfs_connection_release(conn);
		return 0;
	}'

# M2: releases conn->lock mid-drain in userfs_connection_gone_locked.
run_mut M2 '	for (;;) {
		event = userfs_queue_drain(&conn->queue);
		if (event == NULL)
			break;' '	for (;;) {
		event = userfs_queue_drain(&conn->queue);
		if (event == NULL)
			break;
		spin_unlock_irqrestore(&conn->lock, 1UL);
		(void)spin_lock_irqsave(&conn->lock);'

# M3: omits arrival/poll wakeup when untake restores an event (untake_rc == 0).
run_mut M3 '			if (untake_rc == 0) {
				/* Restored to waiting: wake RECEIVE and poll waiters. */
				waitq_wake_all(&conn->arrival);
				poll_notify_object(conn);
			}' '			if (untake_rc == 0) {
				(void)untake_rc;
			}'

# M4: ignores copying notices when checking UNMOUNTED termination in poll and RECEIVE.
run_mut M4 '			if (conn->state == USERFS_CONNECTION_UNMOUNTED &&
			    userfs_queue_has_waiting(&conn->queue) == 0 &&
			    userfs_queue_has_notices(&conn->queue) == 0) {' '			if (conn->state == USERFS_CONNECTION_UNMOUNTED &&
			    userfs_queue_has_waiting(&conn->queue) == 0) {'

# M5: frees abandoned pending header inside userfs_call when DELIVERED -> ABANDONED.
run_mut M5 '	/* Request transitioned DELIVERED -> ABANDONED: free body now and leave header queued. */
	free_body = pending->body;
	pending->body = NULL;

	spin_unlock_irqrestore(&connection->lock, irq);

	if (free_body != NULL)
		kern_free(free_body);' '	free_body = pending->body;
	pending->body = NULL;
	spin_unlock_irqrestore(&connection->lock, irq);
	if (free_body != NULL)
		kern_free(free_body);
	kern_free(pending);'

# M6: moves COPYING event into taken before copyout in userfs_ioctl_receive.
run_mut M6 '		spin_unlock_irqrestore(&conn->lock, irq);

		/* Copies the request bytes and updated length to userspace unlocked. */
		copy_error = copyout(tmp_buf, (uintptr_t)buf.address, copy_size);' '		(void)userfs_queue_finish_take(&conn->queue, event);
		spin_unlock_irqrestore(&conn->lock, irq);
		copy_error = copyout(tmp_buf, (uintptr_t)buf.address, copy_size);'

# M7: skips room wakeup for ABANDONED finish in userfs_ioctl_reply.
run_mut M7 '	/* Wakes room waiters whenever an outstanding request slot is freed. */
	waitq_wake_all(&conn->room);' '	if (finish_rc == 0)
		waitq_wake_all(&conn->room);'

# M8: moves LIVE state check outside connection->lock in userfs_call.
run_mut M8 '		/* Enqueues under connection->lock when state is LIVE and queue is healthy. */
		irq = spin_lock_irqsave(&connection->lock);

		if (connection->state != USERFS_CONNECTION_LIVE) {
			spin_unlock_irqrestore(&connection->lock, irq);
			kern_free(body);
			kern_free(pending);
			return EIO;
		}' '		if (connection->state != USERFS_CONNECTION_LIVE) {
			kern_free(body);
			kern_free(pending);
			return EIO;
		}
		irq = spin_lock_irqsave(&connection->lock);'

# M9: finishes request on REPLY EBADF instead of leaving it queued.
run_mut M9 '			if (reply_file == NULL) {
				userfs_connection_release(conn);
				return EBADF;
			}' '			if (reply_file == NULL) {
				irq = spin_lock_irqsave(&conn->lock);
				event = userfs_queue_find(&conn->queue, reply.id);
				if (event != NULL)
					(void)userfs_queue_finish(&conn->queue, event, EBADF);
				spin_unlock_irqrestore(&conn->lock, irq);
				userfs_connection_release(conn);
				return EBADF;
			}'

# M10: omits closing reply_file when REPLY loses the final race.
run_mut M10 '	if (event == NULL) {
		spin_unlock_irqrestore(&conn->lock, irq);
		if (reply_file != NULL)
			(void)file_close(reply_file);
		userfs_connection_release(conn);
		return ENOENT;
	}' '	if (event == NULL) {
		spin_unlock_irqrestore(&conn->lock, irq);
		userfs_connection_release(conn);
		return ENOENT;
	}'

# M11: drops notice instead of calling untake on copyout EFAULT.
run_mut M11 '		} else {
			untake_rc = userfs_queue_untake(&conn->queue, event);' '		} else if (event->id == 0ULL) {
			(void)userfs_queue_finish_take(&conn->queue, event);
			untake_rc = -1;
		} else {
			untake_rc = userfs_queue_untake(&conn->queue, event);'

# M12: drains notices as well during userfs_connection_unmount.
run_mut M12 '	for (;;) {
		event = userfs_queue_drain_requests(&connection->queue);
		if (event == NULL)
			break;' '	for (;;) {
		event = userfs_queue_drain(&connection->queue);
		if (event == NULL)
			break;'

# M13: ignores signal_fatal_pending in userfs_wait.
run_mut M13 '		if (thread != NULL) {
			fatal = signal_fatal_pending(thread);
			terminating = signal_terminating_pending(thread);
			if (fatal != SIGNAL_FATAL_NONE || terminating != 0)
				return EINTR;
		}' '		if (thread != NULL) {
			terminating = signal_terminating_pending(thread);
			if (terminating != 0)
				return EINTR;
		}'

# M14: checks signal_fatal_pending while holding condition_lock in userfs_wait.
run_mut M14 '		/* Evaluates completion, deadline and next 250 ms sleep slice under condition_lock. */
		irq = spin_lock_irqsave(waiting->condition_lock);

		done_error = 0;' '		/* Evaluates completion, deadline and next 250 ms sleep slice under condition_lock. */
		irq = spin_lock_irqsave(waiting->condition_lock);
		if (curthread != NULL && signal_fatal_pending(curthread) != SIGNAL_FATAL_NONE) {
			spin_unlock_irqrestore(waiting->condition_lock, irq);
			return EINTR;
		}

		done_error = 0;'

# M15: skips channel_generation check in userfs_channel_poll.
run_mut M15 '	if (generation != conn->channel_generation ||
	    conn->state == USERFS_CONNECTION_GONE) {
		revents = POLLHUP;' '	(void)generation;
	if (conn->state == USERFS_CONNECTION_GONE) {
		revents = POLLHUP;'

# M16: omits external_wait_refused check in userfs_call.
run_mut M16 '	/* Refuses daemon waits while the thread holds an external-wait guard. */
	thread = curthread;
	if (thread != NULL && thread->external_wait_refused != 0U)
		return EACCES;' '	thread = curthread;'

finish
