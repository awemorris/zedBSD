# Drives the shell under test on a pseudo terminal (job control is on only on a
# terminal) and prints one word for each thing it saw:
#
#   python3 -I tests/sh-job-reap-host-test.py SHELL
#
# A background job that ends is reported Done once at the next prompt, a job
# stopped with ^Z is reported Stopped, a job killed is reported Terminated, and
# wait gives the status of a job that has ended.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import os
import pty
import select
import sys
import time

shell = sys.argv[1]
child, master = pty.fork()
if child == 0:
    os.environ["TERM"] = "dumb"
    os.execv(shell, [shell, "-i", "-m"])

seen = b""


def read_for(seconds):
    """Collects what the shell writes for the given time."""
    global seen
    end = time.time() + seconds
    while time.time() < end:
        ready, _, _ = select.select([master], [], [], 0.1)
        if not ready:
            continue
        try:
            data = os.read(master, 4096)
        except OSError:
            return
        seen += data


def send(text, seconds):
    """Types text and reads for a while."""
    os.write(master, text.encode())
    read_for(seconds)


read_for(1.0)

# A background job ends while a foreground one runs; the next prompt says Done.
send("sleep 1 &\n", 0.5)
mark = len(seen)
send("sleep 2\n", 3.0)
done_text = seen[mark:]
words = []
if b"Done" in done_text and b"sleep 1" in done_text:
    words.append("done-reported")

# A job stopped from the terminal is listed as Stopped.
send("sleep 30\n", 0.5)
mark = len(seen)
send("\x1a", 1.0)
if b"Stopped" in seen[mark:]:
    words.append("stopped-reported")

# It continues in the background and a kill ends it.
send("bg\n", 0.5)
mark = len(seen)
send("kill %1\n", 1.0)
send("jobs\n", 0.5)
if b"Terminated" in seen[mark:]:
    words.append("terminated-reported")

# wait gives the status of a job that has already ended.
mark = len(seen)
send("(exit 3) & sleep 0.5; wait %1; echo rc=$?\n", 2.0)
if b"rc=3" in seen[mark:]:
    words.append("wait-status-3")

send("exit\n", 0.5)
os.close(master)
print("\n".join(words))
