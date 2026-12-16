#!/bin/sh
# Mutation check of the FIONREAD tests: tests/pipe-ioctl-host-test.c (pipe.c)
# and tests/fionread-static-test.sh (pipe.c, file.c, socket-file.c, tty.c).
#
#   sh tests/fionread-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of one source; the test for that
# source, run on the copy, must FAIL.  Prints `Mn: KILLED` or `Mn: SURVIVED`
# and a last line with the count; exits 1 if any mutation survived, did not
# apply or did not build.  The unmutated sources must pass first.  The tree's
# sources are not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/fionread-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

PIPE=$ROOT/src/kern/vfs/pipe.c
FILE=$ROOT/src/kern/vfs/file.c
SOCKET=$ROOT/src/kern/net/socket-file.c
UNIXSOCKET=$ROOT/src/kern/net/unix-socket.c
TTY=$ROOT/src/kern/tty/tty.c

# apply SRC OUT OLD NEW [OLD2 NEW2]: writes a copy of SRC with the first OLD
# (an exact string) replaced by NEW, and then OLD2 by NEW2; fails if one is absent.
apply() {
	SRC=$1 OUT=$2 OLD=$3 NEW=$4 OLD2=${5-} NEW2=${6-} /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
s = s.replace(os.environ["OLD"], os.environ["NEW"], 1)
if os.environ["OLD2"]:
    if os.environ["OLD2"] not in s:
        raise SystemExit(1)
    s = s.replace(os.environ["OLD2"], os.environ["NEW2"], 1)
open(os.environ["OUT"], "w").write(s)
'
}

# build_pipe_test SOURCE OUTDIR: builds the pipe test against the given pipe.c.
build_pipe_test() {
	cc -std=c99 -O1 -Wall -Wextra -Werror -I"$ROOT/include" -I"$ROOT/src" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -DPIPE_IOCTL_TEST_PIPE_SOURCE="\"$1\"" \
	    "$ROOT/tests/pipe-ioctl-host-test.c" -o "$2/test" >"$2/build.log" 2>&1
}

# mutate_pipe ID OLD NEW [OLD2 NEW2]: mutates pipe.c and runs the host test.
mutate_pipe() {
	id=$1
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	if ! apply "$PIPE" "$WORK/$id/pipe.c" "$2" "$3" "${4-}" "${5-}"; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if ! build_pipe_test "$WORK/$id/pipe.c" "$WORK/$id"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# mutate_static VAR SOURCE ID OLD NEW [OLD2 NEW2]: mutates a source and runs
# the static test with VAR (FILE_C, SOCKET_FILE_C or TTY_C) naming the copy.
mutate_static() {
	var=$1
	src=$2
	id=$3
	n=$((n + 1))
	if ! apply "$src" "$WORK/$id.c" "$4" "$5" "${6-}" "${7-}"; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if env "$var=$WORK/$id.c" sh "$ROOT/tests/fionread-static-test.sh" "$ROOT" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^FAIL: ' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -m1 '^FAIL: ' "$WORK/$id.log"))"
	else
		echo "$id: FAILED WITHOUT A CHECK"
		survived=$((survived + 1))
	fi
}

# The unmutated sources pass.
mkdir -p "$WORK/base"
build_pipe_test "$PIPE" "$WORK/base" && "$WORK/base/test" >"$WORK/base/run.log" 2>&1 ||
	{ echo "unmutated pipe test fails"; cat "$WORK/base/build.log" "$WORK/base/run.log"; exit 1; }
sh "$ROOT/tests/fionread-static-test.sh" "$ROOT" >"$WORK/base.log" 2>&1 ||
	{ echo "unmutated static test fails"; cat "$WORK/base.log"; exit 1; }

# pipe.c
# M1: the count is the write position, not the bytes waiting.
mutate_pipe M1 'used = pipe->used;' 'used = pipe->write_pos;'
# M2: every request but FIONREAD is answered as FIONREAD.
mutate_pipe M2 'if (request != FIONREAD)' 'if (request == FIONREAD)'
# M3: a FIFO has no ioctl operation.
mutate_pipe M3 '	.open = fifo_open_file,
	.read = pipe_read_file,
	.write = pipe_write_file,
	.poll = pipe_poll_file,
	.ioctl = pipe_ioctl_file,' '	.open = fifo_open_file,
	.read = pipe_read_file,
	.write = pipe_write_file,
	.poll = pipe_poll_file,'
# M4: the count is copied out as one byte of the size.
mutate_pipe M4 'error = copyout(&count, argument, sizeof(count));' 'error = copyout(&count, argument, 1);'

# M17: the anonymous pipe has no ioctl operation.
mutate_static PIPE_C "$PIPE" M17 'static const struct file_ops pipe_file_ops = {
	.read = pipe_read_file,
	.write = pipe_write_file,
	.poll = pipe_poll_file,
	.ioctl = pipe_ioctl_file,' 'static const struct file_ops pipe_file_ops = {
	.read = pipe_read_file,
	.write = pipe_write_file,
	.poll = pipe_poll_file,'

# file.c
# M5: a regular file is no longer answered by the file layer.
mutate_static FILE_C "$FILE" M5 '	if (request == FIONREAD && file->f_inode != NULL &&' '	if (request == 0 && file->f_inode != NULL &&'
# M6: the count ignores the offset.
mutate_static FILE_C "$FILE" M6 'remaining = size - offset;' 'remaining = size;'
# M7: the count is not cut to an int.
mutate_static FILE_C "$FILE" M7 'if (remaining > INT32_MAX)' 'if (remaining > INT64_MAX)'
# M8: the offset is read before the lock is taken.
mutate_static FILE_C "$FILE" M8 '	mutex_lock(&file->f_lock);

	offset = file->f_offset;' '	offset = file->f_offset;
	mutex_lock(&file->f_lock);
'
# M9: any inode type is counted like a regular file.
mutate_static FILE_C "$FILE" M9 'file->f_inode->i_type == INODE_REG) {
		error = file_nread_ioctl' 'file->f_inode->i_type != INODE_DIR) {
		error = file_nread_ioctl'

# socket-file.c
# M10: the count is asked after the protocol's ioctl.
mutate_static SOCKET_FILE_C "$SOCKET" M10 'if (request == FIONREAD) {
		error = socket_file_nread' 'if (request == 0) {
		error = socket_file_nread' '	/* Forwards the request. */' '	if (request == FIONREAD)
		return socket_file_nread(socket, argument);

	/* Forwards the request. */'
# M11: the count is the number of packets.
mutate_static SOCKET_FILE_C "$SOCKET" M11 'queued = socket->receive_bytes;' 'queued = socket->receive_packets;'
# M12: the count is not cut to an int.
mutate_static SOCKET_FILE_C "$SOCKET" M12 'if (queued > (size_t)INT32_MAX)' 'if (queued > (size_t)-1)'

# socket-file.c: the protocol's own count
# M20: the protocol's own count is not asked.
mutate_static SOCKET_FILE_C "$SOCKET" M20 'if (socket->ops != NULL && socket->ops->readable_bytes != NULL)' 'if (0)'
# M21: the count is asked after the socket's lock is released.
mutate_static SOCKET_FILE_C "$SOCKET" M21 '	if (socket->ops != NULL && socket->ops->readable_bytes != NULL)
		queued = socket->ops->readable_bytes(socket);
	else
		queued = socket->receive_bytes;

	spin_unlock_irqrestore(&socket->lock, irq);
' '	queued = socket->receive_bytes;

	spin_unlock_irqrestore(&socket->lock, irq);
	if (socket->ops != NULL && socket->ops->readable_bytes != NULL)
		queued = socket->ops->readable_bytes(socket);
'
# M22: a socket that is not attached copies nothing out.
mutate_static SOCKET_FILE_C "$SOCKET" M22 '		if (request == FIONREAD) {
			count = 0;' '		if (request == 0) {
			count = 0;'

# unix-socket.c: the stream's own count
# M23: a stream reports the receive queue, which it never fills.
mutate_static UNIX_SOCKET_C "$UNIXSOCKET" M23 'return endpoint->stream_bytes;' 'return socket->receive_bytes;'
# M24: the unix socket carries no count of its own.
mutate_static UNIX_SOCKET_C "$UNIXSOCKET" M24 '	.readable_bytes = unix_readable_bytes,
' ''
# M25: a datagram socket reports the stream's count.
mutate_static UNIX_SOCKET_C "$UNIXSOCKET" M25 '	if (socket->type == SOCK_STREAM) {
		endpoint = unix_endpoint(socket);
		return endpoint->stream_bytes;
	}' '	endpoint = unix_endpoint(socket);
	if (endpoint != NULL)
		return endpoint->stream_bytes;'

# tty.c
# M13: the terminal reports the queue where it should report the lines, and the reverse.
mutate_static TTY_C "$TTY" M13 'readable_bytes = tty->line_used;
		else
			readable_bytes = tty->input_used;' 'readable_bytes = tty->input_used;
		else
			readable_bytes = tty->line_used;'
# M14: the master has no request of its own and asks the slave.
mutate_static TTY_C "$TTY" M14 'case FIONREAD:
		/* Counts the slave'"'"'s output' 'case FIONBIO:
		/* Counts the slave'"'"'s output'
# M15: the master reports the slave'"'"'s input queue.
mutate_static TTY_C "$TTY" M15 'readable_bytes = pair->output_used;' 'readable_bytes = pair->slave.input_used;'
# M16: the terminal never asks for line mode.
mutate_static TTY_C "$TTY" M16 'if ((tty->termios.c_lflag & ICANON) != 0)
			readable_bytes = tty->line_used;' 'if (1)
			readable_bytes = tty->line_used;'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
