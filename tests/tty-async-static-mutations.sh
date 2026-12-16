#!/bin/sh
# Mutation check of tests/tty-async-static-test.sh.
#
#   sh tests/tty-async-static-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of one source; the static test, run
# with that copy, must FAIL (its log holds a "FAIL:" line).  Prints `Tn: KILLED`
# or `Tn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived or did not apply.  The unmutated sources must pass first.  The
# tree's sources are not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/tty-async-static-mut}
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
	if env "$var=$WORK/$id.copy" sh "$ROOT/tests/tty-async-static-test.sh" "$ROOT" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^FAIL: ' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -m1 '^FAIL: ' "$WORK/$id.log"))"
	else
		echo "$id: FAILED WITHOUT A CHECK"
		survived=$((survived + 1))
	fi
}

sh "$ROOT/tests/tty-async-static-test.sh" "$ROOT" >"$WORK/base.log" 2>&1 ||
	{ echo "unmutated sources fail"; cat "$WORK/base.log"; exit 1; }

TTY=$ROOT/src/kern/tty/tty.c
CONSOLE=$ROOT/src/kern/tty/console-device.c
CDEV=$ROOT/src/kern/dev/cdev.c

# T1: a byte fed to a terminal does not name the terminal.
mutate TTY_C "$TTY" T1 '		poll_notify();
		file_async_notify(tty);
	}

	/* Shows the echo' '		poll_notify();
	}

	/* Shows the echo'
# T2: a key sequence of the console does not name the terminal.
mutate TTY_C "$TTY" T2 '			poll_notify();
			file_async_notify(tty);
		}
		return;' '			poll_notify();
		}
		return;'
# T3: a byte the master writes does not name the slave.
mutate TTY_C "$TTY" T3 '		poll_notify();
		file_async_notify(tty);
	}

	/* Echoes back' '		poll_notify();
	}

	/* Echoes back'
# T4: slave output queued for the master does not name the pair.
mutate TTY_C "$TTY" T4 '			file_async_notify(pair);
' ''
# T5: a slave follows the pair, which only the master names.
mutate TTY_C "$TTY" T5 'return &handle->pair->slave;' 'return handle->pair;'
# T6: a master follows the slave, which only the slave's input names.
mutate TTY_C "$TTY" T6 'return handle->pair;' 'return &handle->pair->slave;'
# T7: a serial port follows the port, not its terminal.
mutate TTY_C "$TTY" T7 'return &handle->tp->tty;' 'return handle->tp;'
# T8: a console follows nothing.
mutate TTY_C "$TTY" T8 'return &console_ttys[vt];' 'return NULL;'
# T9: /dev/tty follows the terminal its first caller had.
mutate CONSOLE_DEVICE_C "$CONSOLE" T9 '	.poll = tty_controlling_poll,
};' '	.poll = tty_controlling_poll,
	.async_key = vt_async_key,
};'
# T10: the pty master has no key.
mutate TTY_C "$TTY" T10 '	.async_key = pty_master_async_key,
' ''
# T11: the console's file has no key.
mutate CONSOLE_DEVICE_C "$CONSOLE" T11 '	.async_key = console_async_key,
' ''
# T12: the console always follows the first terminal.
mutate CONSOLE_DEVICE_C "$CONSOLE" T12 '	vt = console_file_vt(file);

	/* Reports the terminal that the input paths name. */' '	vt = 0;

	/* Reports the terminal that the input paths name. */'
# T13: the device layer does not carry the key.
mutate CDEV_C "$CDEV" T13 '	.async_key = cdev_async_key_file,
' ''
# T14: the device operations have no key.
mutate CDEV_H "$ROOT/include/kern/cdev.h" T14 '	const void *(*async_key)(struct file *);
' ''
# T15: the terminal is named before its lock is given up.
mutate TTY_C "$TTY" T15 '	spin_unlock_irqrestore(&tty->lock, irq);

	/*
	 * Tells the end that carries' '	file_async_notify(tty);
	spin_unlock_irqrestore(&tty->lock, irq);

	/*
	 * Tells the end that carries'
# T16: a hangup does not name the terminal.
mutate TTY_C "$TTY" T16 '	/* Tells the owners that asked to be told, since a hung-up terminal reads as ended. */
	file_async_notify(tty);

' ''
# T17: the terminal is named while its lock is still held.
mutate TTY_C "$TTY" T17 '	waitq_wake_all(&tty->write_waitq);

	spin_unlock_irqrestore(&tty->lock, irq);

	/* Tells the owners that asked to be told, since a hung-up terminal reads as ended. */
	file_async_notify(tty);
' '	waitq_wake_all(&tty->write_waitq);
	file_async_notify(tty);

	spin_unlock_irqrestore(&tty->lock, irq);
'
# T18: the close of the last slave does not name the pair.
mutate TTY_C "$TTY" T18 '	file_async_notify(pair);

	if (deactivate) {' '	if (deactivate) {'
# T19: the close of the last slave names the pair after the pair is made inactive.
mutate TTY_C "$TTY" T19 '	file_async_notify(pair);

	if (deactivate) {
		irq = spin_lock_irqsave(&pty_registry_lock);
		pair->active = 0;
		spin_unlock_irqrestore(&pty_registry_lock, irq);
	}

	kern_free(handle);
	file->f_data = NULL;
	poll_notify();
	return 0;' '	if (deactivate) {
		irq = spin_lock_irqsave(&pty_registry_lock);
		pair->active = 0;
		spin_unlock_irqrestore(&pty_registry_lock, irq);
	}

	kern_free(handle);
	file->f_data = NULL;
	poll_notify();
	file_async_notify(pair);
	return 0;'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
