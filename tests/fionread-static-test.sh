#!/bin/sh
# Static check of how the FIONREAD request is answered by the regular file, the
# socket and the terminal code, which have no host test harness (the pipe's
# answer is tested by tests/pipe-ioctl-host-test.c; here only that the
# anonymous pipe's operations carry it).
#
#   sh tests/fionread-static-test.sh [ROOT]
#
# Environment: FILE_C, SOCKET_FILE_C, UNIX_SOCKET_C, TTY_C and PIPE_C name
# copies of src/kern/vfs/file.c, src/kern/net/socket-file.c,
# src/kern/net/unix-socket.c, src/kern/tty/tty.c and src/kern/vfs/pipe.c to
# check (the mutation check uses them).  A failed check prints a line starting
# with "FAIL:"; the last line is `fionread-static-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
FILE_C=${FILE_C:-$ROOT/src/kern/vfs/file.c}
SOCKET_FILE_C=${SOCKET_FILE_C:-$ROOT/src/kern/net/socket-file.c}
UNIX_SOCKET_C=${UNIX_SOCKET_C:-$ROOT/src/kern/net/unix-socket.c}
TTY_C=${TTY_C:-$ROOT/src/kern/tty/tty.c}
PIPE_C=${PIPE_C:-$ROOT/src/kern/vfs/pipe.c}
export FILE_C SOCKET_FILE_C UNIX_SOCKET_C TTY_C PIPE_C
exec /usr/bin/python3 -I - <<'PY'
import os
import sys

failed = 0


def check(ok, what):
    global failed
    if not ok:
        print("FAIL: " + what)
        failed = 1


def function_body(text, name):
    """The text of the function defined as `name(` at the start of a line."""
    begin = text.index("\n" + name + "(\n")
    return text[begin:text.index("\n}\n", begin)]


def before(body, first, second):
    """True when both are in the body and the first comes before the second."""
    a = body.find(first)
    b = body.find(second)
    return 0 <= a < b


# The anonymous pipe has the ioctl operation too; the FIFO is covered by the host test.
pipe_c = open(os.environ["PIPE_C"]).read()
anonymous = pipe_c[pipe_c.index("pipe_file_ops = {"):]
anonymous = anonymous[:anonymous.index("};")]
check(".ioctl = pipe_ioctl_file," in anonymous,
      "the anonymous pipe's file operations carry the ioctl")

# A regular file: counted from the offset, before the file's own ioctl is asked.
file_c = open(os.environ["FILE_C"]).read()
ioctl = function_body(file_c, "file_ioctl")
check(before(ioctl, "request == FIONREAD", "file->f_ops->ioctl == NULL"),
      "file_ioctl answers FIONREAD before it asks the file's own ioctl")
check("file->f_inode->i_type == INODE_REG" in ioctl[ioctl.find("request == FIONREAD"):][:200],
      "file_ioctl answers FIONREAD itself only for a regular file")
nread = function_body(file_c, "file_nread_ioctl")
check("size > offset" in nread and "remaining = size - offset;" in nread,
      "file_nread_ioctl counts the size less the offset, and none past the end")
check("remaining > INT32_MAX" in nread,
      "file_nread_ioctl cuts the count to an int")
check(before(nread, "mutex_lock(&file->f_lock)", "offset = file->f_offset;") and
      before(nread, "size = file->f_inode->i_size;", "mutex_unlock(&file->f_lock)"),
      "file_nread_ioctl reads the offset and the size under the file's lock")
check(before(nread, "mutex_unlock(&file->f_lock)", "copyout("),
      "file_nread_ioctl copies out after the lock is released")

# A socket: answered before the protocol's ioctl, which refuses it to a user.
socket_c = open(os.environ["SOCKET_FILE_C"]).read()
sioctl = function_body(socket_c, "socket_file_ioctl")
attached = sioctl[sioctl.index("The byte count is answered here"):]
check(before(attached, "request == FIONREAD", "socket->ops->ioctl == NULL") and
      before(attached, "request == FIONREAD", "socket->ops->ioctl(socket"),
      "socket_file_ioctl answers FIONREAD before the protocol's ioctl")
detached = sioctl[sioctl.index("socket == NULL"):sioctl.index("The byte count is answered here")]
check("request == FIONREAD" in detached and "count = 0;" in detached and
      before(detached, "count = 0;", "copyout(&count"),
      "socket_file_ioctl copies out 0 for FIONREAD on a socket that is not attached")
snread = function_body(socket_c, "socket_file_nread")
check("queued = socket->receive_bytes;" in snread,
      "socket_file_nread counts the receive queue's bytes for a protocol with no count of its own")
check("queued = socket->ops->readable_bytes(socket);" in snread and
      "socket->ops->readable_bytes != NULL" in snread and
      before(snread, "socket->ops->readable_bytes != NULL", "queued = socket->ops->readable_bytes(socket);") and
      before(snread, "queued = socket->ops->readable_bytes(socket);", "queued = socket->receive_bytes;"),
      "socket_file_nread asks the protocol's own count before the receive queue's")
check(before(snread, "spin_lock_irqsave(&socket->lock)", "queued = socket->ops->readable_bytes(socket);") and
      before(snread, "queued = socket->ops->readable_bytes(socket);", "spin_unlock_irqrestore(&socket->lock") and
      before(snread, "spin_lock_irqsave(&socket->lock)", "queued = socket->receive_bytes;") and
      before(snread, "queued = socket->receive_bytes;", "spin_unlock_irqrestore(&socket->lock") and
      before(snread, "spin_unlock_irqrestore(&socket->lock", "copyout("),
      "socket_file_nread counts under the socket's lock and copies out after it is released")
check("queued > (size_t)INT32_MAX" in snread,
      "socket_file_nread cuts the count to an int")

# A unix stream socket keeps its bytes in its own chunk queue, and reports them.
unix_c = open(os.environ["UNIX_SOCKET_C"]).read()
ureadable = function_body(unix_c, "unix_readable_bytes")
check("socket->type == SOCK_STREAM" in ureadable and
      before(ureadable, "socket->type == SOCK_STREAM", "return endpoint->stream_bytes;") and
      before(ureadable, "return endpoint->stream_bytes;", "return socket->receive_bytes;"),
      "unix_readable_bytes reports stream_bytes for a stream and the receive queue for a datagram")
check(".readable_bytes = unix_readable_bytes," in unix_c,
      "the unix socket's operations carry the byte count")

# A terminal: the completed lines in line mode, the queue otherwise; a pty
# master: the output the slave has queued.
tty_c = open(os.environ["TTY_C"]).read()
tioctl = function_body(tty_c, "tty_ioctl_instance")
case = tioctl[tioctl.index("case FIONREAD:"):]
case = case[:case.index("case TCGETS:")]
check("(tty->termios.c_lflag & ICANON) != 0" in case, "tty FIONREAD asks whether the terminal is in line mode")
check("readable_bytes = tty->line_used;" in case.split("else")[0] and
      "readable_bytes = tty->input_used;" in case.split("else")[1],
      "tty FIONREAD reports line_used in line mode and input_used otherwise")
check(before(case, "spin_lock_irqsave(&tty->lock)", "spin_unlock_irqrestore(&tty->lock") and
      before(case, "spin_unlock_irqrestore(&tty->lock", "copyout("),
      "tty FIONREAD copies out after the terminal's lock is released")
master = function_body(tty_c, "pty_master_ioctl")
check("case FIONREAD:" in master and
      before(master, "case FIONREAD:", "default:"),
      "pty_master_ioctl answers FIONREAD itself, before the default that asks the slave")
mcase = master[master.index("case FIONREAD:"):]
mcase = mcase[:mcase.index("case TIOCSPTLCK:")]
check("readable_bytes = pair->output_used;" in mcase,
      "pty_master_ioctl FIONREAD reports the output the slave has queued")
check(before(mcase, "spin_lock_irqsave(&pair->lock)", "pair->output_used") and
      before(mcase, "spin_unlock_irqrestore(&pair->lock", "copyout("),
      "pty_master_ioctl FIONREAD copies out after the pair's lock is released")

print("fionread-static-test: " + ("FAIL" if failed else "PASS"))
sys.exit(failed)
PY
