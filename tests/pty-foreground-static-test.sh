#!/bin/sh
# Static check of how a pty master answers TIOCGPGRP in the kernel, which has
# no host test harness: the master answers it itself (the slave's own request
# refuses a process that does not control the terminal), takes the pair's lock
# and the slave's one after the other, and copies out after both are released.
#
#   sh tests/pty-foreground-static-test.sh [ROOT]
#
# Environment: TTY_C names a copy of src/kern/tty/tty.c to check.  A failed
# check prints a line starting with "FAIL:"; the last line is
# `pty-foreground-static-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
TTY_C=${TTY_C:-$ROOT/src/kern/tty/tty.c}
export TTY_C
exec /usr/bin/python3 -I - <<'PY'
import os
import sys

failed = 0


def check(ok, what):
    global failed
    if not ok:
        print("FAIL: " + what)
        failed = 1


def before(body, first, second):
    """True when both are in the body and the first comes before the second."""
    a = body.find(first)
    b = body.find(second)
    return 0 <= a < b


tty_c = open(os.environ["TTY_C"]).read()
begin = tty_c.index("\npty_master_ioctl(\n")
master = tty_c[begin:tty_c.index("\n}\n", begin)]
check("case TIOCGPGRP:" in master and before(master, "case TIOCGPGRP:", "default:"),
      "pty_master_ioctl answers TIOCGPGRP itself, before the default that asks the slave")
case = master[master.find("case TIOCGPGRP:"):] if "case TIOCGPGRP:" in master else ""
case = case[:case.find("case TIOCSPTLCK:")]
check(before(case, "spin_lock_irqsave(&pair->lock)", "pty_handle_valid_locked(handle)") and
      before(case, "pty_handle_valid_locked(handle)", "spin_unlock_irqrestore(&pair->lock"),
      "the handle is checked under the pair's lock")
check(before(case, "spin_unlock_irqrestore(&pair->lock", "spin_lock_irqsave(&pair->slave.lock)"),
      "the pair's lock is released before the slave's is taken")
check(before(case, "spin_lock_irqsave(&pair->slave.lock)", "pair->slave.foreground_pgrp") and
      before(case, "pair->slave.foreground_pgrp", "spin_unlock_irqrestore(&pair->slave.lock"),
      "the foreground group is read under the slave's lock")
check(before(case, "spin_unlock_irqrestore(&pair->slave.lock", "copyout("),
      "copied out after the lock is released")

print("pty-foreground-static-test: " + ("FAIL" if failed else "PASS"))
sys.exit(failed)
PY
