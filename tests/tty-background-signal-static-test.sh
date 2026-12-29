#!/bin/sh
# Static check of how tty_background() takes a deliverable signal: the shape of
# the code in tty.c, which has no host test harness.  The function returns
# EINTR when a signal is already deliverable, before the group is stopped and
# again after the stop, so that the signal reaches user mode instead of the
# thread stopping once more.  It counts the SIGCONTs before it reads the
# foreground group, so that a SIGCONT that comes after ends the stop.  The
# branch for a caught stop signal asks for no deliverable signal, or the call
# would be noted as told of one and run again.
#
#   sh tests/tty-background-signal-static-test.sh [ROOT [TTY.C]]
#
# The optional TTY.C names a copy of src/kern/tty/tty.c to check (the mutation
# check uses it).  A failed check prints a line starting with "FAIL:"; the last
# line is `tty-background-signal-static-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
TTY=${2:-$ROOT/src/kern/tty/tty.c}
exec /usr/bin/python3 -I - "$TTY" <<'PY'
import sys

failed = 0


def check(ok, what):
    global failed
    if not ok:
        print("FAIL: " + what)
        failed = 1


tty = open(sys.argv[1]).read()
begin = tty.index("\ntty_background(\n")
body = tty[begin:tty.index("\n}\n", begin)]

pending = "signal_pending_unblocked(thread_current())"
check(body.count(pending) == 2,
      "tty_background has two checks for a deliverable signal")
check(body.count("signal_fatal_pending(") == 2,
      "tty_background has two fatal checks")

fatal_before = body.find("signal_fatal_pending(")
fatal_after = body.rfind("signal_fatal_pending(")
group = body.find("process_signal_pgrp_except(")
stop = body.find("signal_job_stop_current(")
before = body.find(pending)
after = body.rfind(pending)
end = len(body)

# The SIGCONTs are counted before the foreground group is read.
noted = body.find("sequence = process_continue_sequence(process);")
read = body.find("foreground = tty->foreground_pgrp;")
check(0 <= noted < read,
      "tty_background: the SIGCONTs are counted before the foreground group "
      "is read")

# The first check follows the fatal check and precedes the signal to the group.
check(0 <= fatal_before < before < group,
      "tty_background: the check for a deliverable signal before the stop "
      "follows the fatal check and precedes the signal to the group")
# The second follows the stop and its fatal check, and ends the loop.
check(0 <= stop < fatal_after < after < end,
      "tty_background: the check for a deliverable signal after the stop "
      "follows the stop and its fatal check")
# The caught branch returns its decision with no check for a deliverable
# signal.
caught = body.find("if (decision != 0) {")
caught_end = body.find("return decision;", caught)
check(0 <= caught < caught_end and
      "signal_pending_unblocked" not in body[caught:caught_end],
      "tty_background: the caught branch has no check for a deliverable "
      "signal")

# Each check ends the call with EINTR.
for name, at in (("before", before), ("after", after)):
    if at >= 0:
        tail = body[at:].split("\n")
        check(len(tail) > 1 and tail[1].strip() == "return EINTR;",
              "tty_background: the check " + name + " the stop returns EINTR")

# The stop goes through signal_job_stop_current(), which tells a tracer of the
# signal; a direct stop call would hide it from the tracer.  An INTERRUPT
# answer (the tracer chose a signal, or a kill arrived) ends the call with
# EINTR.
check("process_stop_current(" not in body and
      "process_stop_for_signal(" not in body,
      "tty_background does not stop the process directly")
check(body.count("signal_job_stop_current(") == 1,
      "tty_background stops through signal_job_stop_current() once")
interrupt = body.find("SIGNAL_JOB_STOP_INTERRUPT")
check(0 <= group < stop < interrupt < fatal_after,
      "tty_background: the answer of the stop is checked after the stop and "
      "before the fatal check")
if interrupt >= 0:
    tail = body[interrupt:].split("\n")
    check(len(tail) > 1 and tail[1].strip() == "return EINTR;",
          "tty_background: an interrupted stop returns EINTR")

print("tty-background-signal-static-test: " + ("FAIL" if failed else "PASS"))
sys.exit(failed)
PY
