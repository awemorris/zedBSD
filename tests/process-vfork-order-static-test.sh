#!/bin/sh
# Static checks of the vfork wait: the order of the tie to the wait in
# fork_process(), the borrowing mark it sets, the owner of the System V segments, and the exec's clearing
# of the borrowing mark.
#
#   sh tests/process-vfork-order-static-test.sh [ROOT]
#
# The last line is `process-vfork-order-static-test: PASS` or `FAIL`.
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


process = open(root + "/src/kern/proc/process.c").read()
sysv = open(root + "/src/kern/ipc/sysv-ipc.c").read()
exec_c = open(root + "/src/kern/exec/exec.c").read()

# The tie is made after thread_fork() and before thread_start(), in
# fork_process().
start = process.index("\nfork_process(\n")
end = process.index("\n}\n", start)
body = process[start:end]
fork_at = body.find("thread_fork(")
bind_at = body.find("vfork_wait_bind(")
begin_at = body.find("thread_start(")
check(fork_at >= 0 and bind_at >= 0 and begin_at >= 0,
      "fork_process names thread_fork, vfork_wait_bind and thread_start")
check(fork_at < bind_at < begin_at,
      "vfork_wait_bind comes after thread_fork and before thread_start")

# The tie is made after the last way out of the failure path, so a failure
# leaves nothing tied; the last `goto fail` is before it.
fail_at = body.rfind("goto fail")
check(fail_at >= 0 and fail_at < bind_at,
      "vfork_wait_bind comes after the last goto fail of fork_process")

# A vfork child marks that it borrows the parent's address space, in the
# branch that takes the reference to it.
share_at = body.find("vmspace_ref(parent->vmspace)")
share_end = body.find("} else {", share_at) if share_at >= 0 else -1
check(share_at >= 0 and share_end > share_at and
      "vfork_borrowing = 1" in body[share_at:share_end],
      "fork_process sets vfork_borrowing = 1 where a vfork child shares the space")

# The System V code does not look at the wait.
check("vfork_wait" not in sysv, "sysv-ipc.c has no vfork_wait")

# exec clears the mark in the same process->lock section that replaces the
# address space.
swap = exec_c.index("process->vmspace = new_vm;")
mark = exec_c.find("vfork_borrowing = 0", swap - 400)
check(mark >= 0, "exec.c clears vfork_borrowing")
lock_at = exec_c.rfind("spin_lock_irqsave(&process->lock)", 0, swap)
unlock_at = exec_c.find("spin_unlock_irqrestore(&process->lock", swap)
check(lock_at >= 0 and unlock_at >= 0 and lock_at < mark < unlock_at,
      "the mark is cleared in the section that replaces the address space")

# No development tag is left in the source.
check("ws160-p001" not in process, "process.c has no ws160-p001")

print("process-vfork-order-static-test: " + ("FAIL" if failed else "PASS"))
sys.exit(failed)
PY
