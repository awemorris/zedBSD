#!/bin/sh
# Static checks of how a pending kill ends a stop: the shape of the code in
# the files that have no host test harness (syscall.c and tty.c), and the
# place of the checks and of the acknowledgement in process_stop_current().
#
#   sh tests/stop-kill-static-test.sh [ROOT]
#
# The last line is `stop-kill-static-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
exec /usr/bin/python3 -I - "$ROOT" <<'PY'
import sys

root = sys.argv[1]
failed = 0


def check(ok, what):
    global failed
    if not ok:
        print("FAIL: " + what)
        failed = 1


def indent(line):
    return len(line) - len(line.lstrip("\t"))


# syscall.c: after the stop of an interrupted call, a fatal request ends the
# call, outside the test of the stop request.
syscall = open(root + "/src/kern/syscall.c").read().split("\n")
start = None
for number, line in enumerate(syscall):
    if line.strip() == "thread->stop_interrupted = 0;":
        start = number
        break
check(start is not None, "syscall.c clears stop_interrupted")
if start is not None:
    when = None
    stop = None
    fatal = None
    prepare = None
    for number in range(start + 1, min(start + 40, len(syscall))):
        text = syscall[number].strip()
        if when is None and text == "if (process_stop_requested(thread))":
            when = number
        elif when is not None and stop is None and \
                text == "process_stop_current(0);":
            stop = number
        elif stop is not None and fatal is None and \
                "signal_fatal_pending(thread) != SIGNAL_FATAL_NONE)" in text:
            fatal = number
        elif text == "syscall_restart_prepare_stop(thread);":
            prepare = number
            break
    check(when is not None and stop == when + 1,
          "syscall.c: the stop is the one statement of the test of the request")
    check(fatal is not None and prepare is not None and fatal < prepare,
          "syscall.c: the fatal check comes before the redo")
    if when is not None and fatal is not None:
        check(syscall[fatal - 1].strip().startswith("if (result == -EINTR &&"),
              "syscall.c: the fatal check is part of an if on the result")
        check(indent(syscall[fatal - 1]) == indent(syscall[when]),
              "syscall.c: the fatal check is outside the test of the request")
        check(syscall[fatal + 1].strip() == "break;",
              "syscall.c: the fatal check ends the call")

# tty.c: tty_background looks for a fatal request before and after the stop.
tty = open(root + "/src/kern/tty/tty.c").read()
begin = tty.index("\ntty_background(\n")
body = tty[begin:tty.index("\n}\n", begin)]
check(body.count("signal_fatal_pending(") == 2,
      "tty_background has two fatal checks")
first = body.find("signal_fatal_pending(")
second = body.rfind("signal_fatal_pending(")
group = body.find("process_signal_pgrp_except(")
stop = body.find("process_stop_current(signo);")
check(0 <= first < group < stop < second,
      "tty_background: a fatal check before the signal to the group and "
      "one after the stop")

# process.c: process_stop_current() ends the stop at the entry and in the
# loop, and acknowledges inside the loop only.
process = open(root + "/src/kern/proc/process.c").read()
begin = process.index("\nprocess_stop_current(\n")
body = process[begin:process.index("\n}\n", begin)]
loop = body.find("while (process->stop_requested)")
check(loop >= 0, "process_stop_current has the loop")
check(body.count("signal_kill_pending_locked(curthread)") == 2,
      "process_stop_current has two kill checks")
entry = body.find("signal_kill_pending_locked(curthread)")
inside = body.rfind("signal_kill_pending_locked(curthread)")
first_block = body.find("if (!process->stop_requested) {")
check(0 <= entry < first_block < loop < inside,
      "process_stop_current: a kill check before the first arrival and one "
      "in the loop")
check(body.count("stop_ack_count++") == 1 and
      body.find("stop_ack_count++") > loop,
      "process_stop_current acknowledges only in the loop")

# process.c: the loop leaves for a thread that exec retires, after the kill
# check and before the acknowledgement, without ending the stop.
retire = body.find("curthread->terminate_requested", loop)
check(retire >= 0, "process_stop_current tests terminate_requested in the loop")
check(retire >= 0 and inside < retire < body.find("stop_ack_count++"),
      "process_stop_current: the retire check is after the kill check and "
      "before the acknowledgement")
if retire >= 0:
    after = body[retire:retire + 120].split("\n")
    check(after[1].strip() == "break;",
          "process_stop_current: a retired thread breaks out of the loop")

# signal.c: a thread that exec retires takes only a kill in the delivery, and
# exits after it in the return-to-user handler.
signal = open(root + "/src/kern/proc/signal.c").read()
begin = signal.index("\nsignal_deliver_on_user_return(\n")
body = signal[begin:signal.index("\n}\n", begin)]
label = body.find("\nretry:\n")
guard = body.find("thread->terminate_requested &&", label)
gather = body.find("pending = (thread->signal_pending", label)
check(label >= 0 and 0 <= label < guard < gather,
      "signal_deliver_on_user_return: the retire guard is between retry and "
      "the gathering of pending signals")
if guard >= 0:
    check("!signal_kill_pending_locked(thread)" in body[guard:guard + 80],
          "signal_deliver_on_user_return: the retire guard lets a kill pass")
    check("return;" in body[guard:gather],
          "signal_deliver_on_user_return: the retire guard returns")

begin = signal.index("\nkernel_user_return_handler(\n")
body = signal[begin:signal.index("\n}\n", begin)]
deliver = body.find("signal_deliver_on_user_return();")
exit_at = body.find("thread_exit(0);", deliver)
close = body.find("hal_irq_disable()", deliver)
check(deliver >= 0 and deliver < exit_at < close,
      "kernel_user_return_handler: a retired thread exits after the delivery")
check("curthread->terminate_requested" in body[deliver:exit_at],
      "kernel_user_return_handler: the exit is for a retired thread")

print("stop-kill-static-test: " + ("FAIL" if failed else "PASS"))
sys.exit(failed)
PY
