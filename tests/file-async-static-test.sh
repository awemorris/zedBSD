#!/bin/sh
# Static check of how asynchronous notification (O_ASYNC, FIOASYNC) is wired
# through the kernel's files, which have no host harness here (the registry
# itself is tested by tests/file-async-host-test.c): the values in the uapi
# headers, where a readiness change calls the registry, what close, fcntl,
# ioctl and open do about it, and which object a pipe and a socket follow.
#
#   sh tests/file-async-static-test.sh [ROOT]
#
# Environment: POLL_C, FILE_C, SYSCALL_C, SOCKET_FILE_C, PIPE_C, PROCESS_C,
# SIGNAL_C, ENTRY_C, TCP_C, KERNEL_MK, FCNTL_H and IOCTL_H name copies of the
# sources to check (the mutation check uses them).  A failed check prints a line starting with
# "FAIL:"; the last line is `file-async-static-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
POLL_C=${POLL_C:-$ROOT/src/kern/vfs/poll.c}
FILE_C=${FILE_C:-$ROOT/src/kern/vfs/file.c}
SYSCALL_C=${SYSCALL_C:-$ROOT/src/kern/syscall.c}
SOCKET_FILE_C=${SOCKET_FILE_C:-$ROOT/src/kern/net/socket-file.c}
PIPE_C=${PIPE_C:-$ROOT/src/kern/vfs/pipe.c}
PROCESS_C=${PROCESS_C:-$ROOT/src/kern/proc/process.c}
SIGNAL_C=${SIGNAL_C:-$ROOT/src/kern/proc/signal.c}
ENTRY_C=${ENTRY_C:-$ROOT/src/kern/entry.c}
TCP_C=${TCP_C:-$ROOT/src/kern/net/tcp.c}
KERNEL_MK=${KERNEL_MK:-$ROOT/mk/kernel.mk}
FCNTL_H=${FCNTL_H:-$ROOT/include/uapi/fcntl.h}
IOCTL_H=${IOCTL_H:-$ROOT/include/uapi/ioctl.h}
export POLL_C FILE_C SYSCALL_C SOCKET_FILE_C PIPE_C PROCESS_C SIGNAL_C ENTRY_C TCP_C KERNEL_MK FCNTL_H IOCTL_H
exec /usr/bin/python3 -I - <<'PY'
import os
import re
import sys

failed = 0


def check(ok, what):
    global failed
    if not ok:
        print("FAIL: " + what)
        failed = 1


def read(name):
    return open(os.environ[name]).read()


def function_body(text, name):
    """The text of the function defined as `name(` at the start of a line."""
    begin = text.index("\n" + name + "(\n")
    return text[begin:text.index("\n}\n", begin)]


def before(body, first, second):
    """True when both are in the body and the first comes before the second."""
    a = body.find(first)
    b = body.find(second)
    return 0 <= a < b


# The values: the same as BSD's.
fcntl_h = read("FCNTL_H")
check(re.search(r"^#define O_ASYNC\s+0x0040$", fcntl_h, re.M) is not None,
      "O_ASYNC is 0x0040")
ioctl_h = read("IOCTL_H")
check(re.search(r"^#define FIOASYNC\s+_IOW\('f', 125, int\)$", ioctl_h, re.M) is not None,
      "FIOASYNC is _IOW('f', 125, int)")

# A readiness change of one object calls the registry; a change of no object does not.
poll_c = read("POLL_C")
notify_object = function_body(poll_c, "poll_notify_object")
check(before(notify_object, "spin_unlock_irqrestore(&channel.lock, irq);", "file_async_notify(object);"),
      "poll_notify_object calls file_async_notify after the poll channel is unlocked")
check("file_async_notify" not in function_body(poll_c, "poll_notify"),
      "poll_notify, which names no object, does not call file_async_notify")

# The last close forgets the file before its backend closes.
file_c = read("FILE_C")
close = function_body(file_c, "file_close")
check(before(close, "file_async_forget(file);", "file->f_ops->close(file)"),
      "file_close forgets the file before the backend closes")
check("(file_status_flags_get(file) & O_ASYNC) != 0 || file->f_signal_cred != NULL" in close[:close.find("file_async_forget(file);")],
      "file_close forgets a file that has O_ASYNC set or keeps its owner's credential, and no other")

# ioctl, fcntl and open.
syscall_c = read("SYSCALL_C")
ioctl = function_body(syscall_c, "sys_ioctl_call")
check(before(ioctl, "args[1] == FIONBIO", "args[1] == FIOASYNC") and
      before(ioctl, "args[1] == FIOASYNC", "file_ioctl(file, args[1], args[2])"),
      "sys_ioctl_call answers FIOASYNC itself, before the file's own ioctl")
check("file_async_set(file, asynchronous != 0)" in ioctl,
      "sys_ioctl_call turns notification on for a nonzero argument")
setfl = syscall_c[syscall_c.index("case F_SETFL:"):]
setfl = setfl[:setfl.index("case F_GETOWN:")]
check("file_async_set(file, ((int)args[2] & O_ASYNC) != 0)" in setfl,
      "F_SETFL turns notification on or off by O_ASYNC")
check("error != 0 && error != ENOTTY" in setfl,
      "F_SETFL ignores a file that cannot be followed and reports any other error")
check(before(setfl, "file_async_set(", "file_status_flags_update("),
      "F_SETFL changes notification before the other status flags")
check("flags & ~(O_CLOEXEC | O_CLOFORK | O_ASYNC)" in function_body(syscall_c, "sys_open_call"),
      "open ignores O_ASYNC")
check("file_async_init();" in function_body(syscall_c, "syscall_init"),
      "syscall_init initializes the registry")

# F_SETOWN keeps the credential and which process the owner is, through the registry.
setown = syscall_c[syscall_c.index("case F_SETOWN:"):]
setown = setown[:setown.index("case F_GETLK:")]
check("generation = target->generation;" in setown and
      before(setown, "generation = target->generation;", "process_release(target);"),
      "F_SETOWN reads the generation of the process it names while it holds it")
check("file_async_set_owner(file, owner, generation)" in setown,
      "F_SETOWN stores the owner, the generation and the caller's credential together")
check("f_signal_owner" not in setown,
      "F_SETOWN does not store the owner by itself")

# The worker starts at boot, after the reaper and before the network, and a log says if it fails.
entry_c = read("ENTRY_C")
check(before(entry_c, "process_reaper_start()", "file_async_start()") and
      before(entry_c, "file_async_start()", "net_init()"),
      "the SIGIO worker is started after the reaper and before the network")
check(before(entry_c, "file_async_start()", "kern_logf(\"file-async:"),
      "a worker that does not start is logged")

# The objects the files follow: the pipe and the socket their polls name.
pipe_c = read("PIPE_C")
key = function_body(pipe_c, "pipe_async_key")
check("return file->f_data;" in key, "a pipe end follows the pipe")
check(pipe_c.count(".async_key = pipe_async_key,") == 2,
      "the anonymous pipe and the FIFO both carry the key")
socket_c = read("SOCKET_FILE_C")
skey = function_body(socket_c, "socket_file_async_key")
check(before(skey, "socket_poll_watch(socket);", "return socket;"),
      "a socket follows itself, after it is marked watched")
check(".async_key = socket_file_async_key," in socket_c,
      "the socket's file operations carry the key")

# A group is told of a change whatever its session, but only the members its credential may signal.
process_c = read("PROCESS_C")
group = function_body(process_c, "process_signal_pgrp_id")
check("member->pgrp == pgrp" in group and "signal_send_process(member, signo)" in group,
      "process_signal_pgrp_id signals the members of the group")
check(before(group, "signal_cred_may_send(sender_cred, member)", "signal_send_process(member, signo)"),
      "process_signal_pgrp_id asks, for each member, whether the credential may signal it")
check("const struct ucred *sender_cred" in group,
      "process_signal_pgrp_id takes the credential to send under")

# A process is told apart from a later one of its number by the generation taken with the number.
tree_part = process_c[process_c.index("process->pid = assigned;"):]
tree_part = tree_part[:tree_part.index("spin_unlock_irqrestore(&process_tree_lock, tree_irq);")]
check("process->generation = next_generation;" in tree_part and "next_generation++;" in tree_part,
      "a process takes the next generation with its number, under the process tree lock")

# The permission is kill's, and kill uses the same comparison.
signal_c = read("SIGNAL_C")
may_send = function_body(signal_c, "signal_cred_may_send")
check("target == &process0" in may_send and "signal_cred_matches(sender_cred, target_cred)" in may_send,
      "signal_cred_may_send refuses the kernel process and compares the credentials")
matches = function_body(signal_c, "signal_cred_matches")
check("cred_is_superuser(sender_cred)" in matches and
      "sender_cred->ruid == target_cred->ruid" in matches and
      "sender_cred->euid == target_cred->ruid" in matches and
      "sender_cred->ruid == target_cred->suid" in matches and
      "sender_cred->euid == target_cred->suid" in matches,
      "the credential comparison is the superuser, or a real or effective user against a real or saved one")
check(matches.count("return 1;") == 5,
      "the credential comparison permits in no other case")
check("signal_cred_matches(sender_cred, target_cred)" in function_body(signal_c, "signal_permitted"),
      "kill(2)'s permission uses the same comparison")

# A listener and a connecting socket tell the owners of their changes.
tcp_c = read("TCP_C")
check("socket_poll_notify(&listener->tcp.inet.socket);" in tcp_c,
      "an arrival on the accept queue names the listener")
check("socket_poll_notify(socket);" in function_body(tcp_c, "tcp_connect_cancel_locked"),
      "a connect that failed names the socket")
check("socket_poll_notify(&endpoint->tcp.inet.socket);" in tcp_c,
      "a connect that succeeded names the socket")

# The registry is built into the kernel.
check("src/kern/vfs/file-async.c" in read("KERNEL_MK"),
      "mk/kernel.mk builds the registry")

print("file-async-static-test: " + ("FAIL" if failed else "PASS"))
sys.exit(failed)
PY
