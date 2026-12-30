# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Types at bc on a pseudo terminal: an interrupt during an endless loop ends
# that line, and the next line is answered.  Writes ok, or what was read.
# Run by tests/bc-language-host-test.sh.

import os
import pty
import select
import signal
import sys
import time

program = sys.argv[1]
pid, master = pty.fork()
if pid == 0:
    os.execv(program, [program])

seen = b""


def read_until(wanted, seconds):
    """Reads the terminal until wanted shows or the time is up."""
    global seen
    deadline = time.time() + seconds
    while wanted not in seen:
        left = deadline - time.time()
        if left <= 0:
            return False
        ready, _, _ = select.select([master], [], [], left)
        if not ready:
            return False
        try:
            block = os.read(master, 4096)
        except OSError:
            return False
        if not block:
            return False
        seen += block
    return True


os.write(master, b"1+1\n")
answered = read_until(b"\r\n2\r\n", 10)
os.write(master, b"while(1){}\n")
time.sleep(1)
os.write(master, b"\x03")
interrupted = read_until(b"interrupted", 10)
os.write(master, b"20+3\n")
resumed = read_until(b"\r\n23\r\n", 10)
os.write(master, b"quit\n")
deadline = time.time() + 10
status = None
while status is None and time.time() < deadline:
    done, result = os.waitpid(pid, os.WNOHANG)
    if done:
        status = result
    else:
        read_until(b"never", 0.1)
if status is None:
    os.kill(pid, signal.SIGKILL)
    os.waitpid(pid, 0)
if answered and interrupted and resumed and status is not None:
    print("ok")
else:
    print("answered %s, interrupted %s, resumed %s, status %s: %r"
          % (answered, interrupted, resumed, status, seen))
