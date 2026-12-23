# Drives the shell under test on a pseudo terminal (job control is on only on a
# terminal) and prints one word for each thing it saw of a command started in
# the background with posix_spawn (BUG-849):
#
#   python3 -I tests/sh-background-spawn-host-test.py SHELL
#
# The command leads a process group of its own, is not given the terminal
# (it is not in the foreground group), is listed by jobs, comes to the
# foreground with fg, and wait gives its status; a job stopped with ^Z is
# reported Stopped.  A background command that reads the terminal is stopped
# while job control is on, and reads /dev/null while it is off.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import os
import pty
import re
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


def since(mark):
    """What the shell wrote after mark."""
    return seen[mark:].decode(errors="replace")


read_for(1.0)
words = []

# A spawned job leads a group of its own, and that group is not the terminal's.
mark = len(seen)
send("/bin/sleep 30 &\n", 0.7)
send("echo pid=$! pgid=$(ps -o pgid= -p $!) shellpgid=$(ps -o pgid= -p $$)\n", 1.0)
send("echo tpgid=$(ps -o tpgid= -p $$)\n", 1.0)
text = since(mark)
found = re.search(r"pid=(\d+) pgid=\s*(\d+) shellpgid=\s*(\d+)", text)
if found and found.group(1) == found.group(2) and found.group(2) != found.group(3):
    words.append("spawned-leads-group")
terminal = re.search(r"tpgid=\s*(\d+)", text)
if found and terminal and terminal.group(1) == found.group(3) and terminal.group(1) != found.group(1):
    words.append("not-foreground")

# jobs lists it as running.
mark = len(seen)
send("jobs\n", 0.7)
if "Running" in since(mark) and "sleep 30" in since(mark):
    words.append("jobs-lists-it")

# fg brings it to the foreground; ^Z stops it; the shell says Stopped.
mark = len(seen)
send("fg %1\n", 0.7)
send("\x1a", 1.0)
if "Stopped" in since(mark):
    words.append("fg-brings-it")
    words.append("stopped-reported")
send("kill -9 %1\n", 1.0)

# wait gives the status of a spawned job that has ended.
mark = len(seen)
send("/bin/sh -c 'exit 4' & wait $!; echo rc=$?\n", 2.0)
if "rc=4" in since(mark):
    words.append("wait-status-4")

# With job control a background command that reads the terminal is stopped,
# whether it is spawned or runs in a copy of the shell: it does not read
# /dev/null and end.
readers = [
    ("spawned-reader-stops", "/bin/cat &"),
    ("redirected-reader-stops", "/bin/cat > /dev/null &"),
    ("pipeline-reader-stops", "/bin/cat | /bin/cat > /dev/null &"),
    ("group-reader-stops", "{ /bin/cat; } > /dev/null &"),
    ("builtin-reader-stops", "read line &"),
]
for word, command in readers:
    send(command + "\n", 1.0)
    mark = len(seen)
    send("jobs\n", 0.7)
    if "Stopped" in since(mark):
        words.append(word)
    send("kill -9 %%\n", 0.7)
    send("wait\n", 0.7)

# A stopped reader brought to the foreground reads what is typed.
send("/bin/cat > typed.out &\n", 1.0)
send("fg\n", 0.7)
send("typed-line\n", 0.5)
send("\x04", 0.7)
mark = len(seen)
send("echo got=$(/bin/cat typed.out)\n", 0.7)
if "got=typed-line" in since(mark):
    words.append("reader-continues")

# A redirection of the input stands: that command ends.
mark = len(seen)
send("/bin/cat < /dev/null > /dev/null & wait $!; echo own=$?\n", 1.0)
if "own=0" in since(mark):
    words.append("own-input-ends")

# Without job control the input is /dev/null, and the reader ends.
send("set +m\n", 0.5)
for word, command in [("null-input-ends", "/bin/cat > /dev/null &"),
                      ("null-pipeline-ends", "/bin/cat | /bin/cat > /dev/null &")]:
    mark = len(seen)
    send(command + " wait $!; echo null=$?\n", 1.0)
    if "null=0" in since(mark):
        words.append(word)

send("exit\n", 0.5)
os.close(master)

order = ["spawned-leads-group", "not-foreground", "jobs-lists-it", "fg-brings-it",
         "wait-status-4", "stopped-reported", "spawned-reader-stops",
         "redirected-reader-stops", "pipeline-reader-stops", "group-reader-stops",
         "builtin-reader-stops", "reader-continues", "own-input-ends",
         "null-input-ends", "null-pipeline-ends"]
print("\n".join(w for w in order if w in words))
