# Drives the shell under test on a pseudo terminal for
# tests/sh-terminal-return-host-test.sh, one new shell for each case:
#
#   python3 -I tests/sh-terminal-return-host-test.py SHELL READ_FAILS_LIBRARY
#
# Each case prints PASS or FAIL; the exit status is 1 when any failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import os
import pty
import select
import signal
import sys
import time

shell = sys.argv[1]
library = sys.argv[2]
failures = 0


class Session:
    """One shell on a pseudo terminal of its own."""

    def __init__(self, environment=None):
        self.seen = b""
        self.ended = False
        self.child, self.master = pty.fork()
        if self.child == 0:
            os.environ["TERM"] = "dumb"
            os.environ["PS1"] = "ready> "
            os.environ["HISTFILE"] = "/dev/null"
            os.environ.update(environment or {})
            os.execv(shell, [shell, "-i"])
        self.wait_for(b"ready> ", 0)

    def wait_for(self, text, mark, seconds=10.0):
        """Reads until text comes after mark, the shell ends, or time is up."""
        end = time.time() + seconds
        while time.time() < end and text not in self.seen[mark:]:
            ready, _, _ = select.select([self.master], [], [], 0.1)
            if not ready:
                continue
            try:
                data = os.read(self.master, 4096)
            except OSError:
                self.ended = True
                break
            self.seen += data
        return text in self.seen[mark:]

    def send(self, text):
        """Types text; returns where the answer starts."""
        mark = len(self.seen)
        try:
            os.write(self.master, text)
        except OSError:
            self.ended = True
        return mark

    def close(self):
        """Ends the shell this case started."""
        os.close(self.master)
        try:
            os.kill(self.child, signal.SIGKILL)
        except ProcessLookupError:
            pass
        os.waitpid(self.child, 0)


def report(name, passed, session):
    """Prints the result of a case, with what the terminal showed on failure."""
    global failures
    if passed:
        print("PASS " + name)
    else:
        print("FAIL " + name + ": " + repr(session.seen[-300:]))
        failures += 1
    sys.stdout.flush()


with open("input.txt", "w") as stream:
    stream.write("one\ntwo\n")

# Prints whether its own group has the terminal.
with open("holder.py", "w") as stream:
    stream.write("import os\n"
                 "t = os.open('/dev/tty', os.O_RDWR)\n"
                 "print('front' if os.tcgetpgrp(t) == os.getpgrp() else 'back')\n")

# Takes the terminal for its own group and ends without giving it back.
with open("thief.py", "w") as stream:
    stream.write("import os, signal\n"
                 "signal.signal(signal.SIGTTOU, signal.SIG_IGN)\n"
                 "t = os.open('/dev/tty', os.O_RDWR)\n"
                 "os.tcsetpgrp(t, os.getpgrp())\n"
                 "print('stolen-' + 'now')\n")

# The shell reads its next line after a foreground command of each form.
for name, line in [
        ("input from a file", b"/bin/cat < input.txt > /dev/null"),
        ("input from a file, forked", b"X=1 /bin/cat < input.txt > /dev/null"),
        ("input closed", b"/bin/true <&-"),
        ("input from a here-document", b"/bin/cat <<E > /dev/null\nx\nE"),
        ("pipeline with input from a file", b"/bin/cat < input.txt | /bin/cat > /dev/null"),
        ("command in a redirected group", b"{ /bin/cat; /bin/true; } < input.txt > /dev/null"),
        ("subshell in a redirected group", b"{ (/bin/cat); } < input.txt > /dev/null"),
        ("commands in a redirected loop", b"while read l; do /bin/true; done < input.txt"),
        ("ended by a signal", b"/bin/sh -c 'kill -9 $$' < input.txt")]:
    session = Session()
    session.send(line + b"; echo first-$((40+2))\n" if b"<<" not in line else line + b"\n")
    if b"<<" not in line:
        session.wait_for(b"first-42", 0)
    time.sleep(0.3)
    mark = session.send(b"echo second-$((40+2))\n")
    report(name, session.wait_for(b"second-42", mark, 5.0), session)
    session.close()

# The command has the terminal, whatever its standard input is.
for name, line in [
        ("foreground with input from a file", b"/usr/bin/python3 -I holder.py < input.txt"),
        ("foreground, forked", b"X=1 /usr/bin/python3 -I holder.py < input.txt"),
        ("foreground in a redirected loop", b"while read l; do /usr/bin/python3 -I holder.py; done < input.txt")]:
    session = Session()
    mark = session.send(line + b"; echo done-$((40+2))\n")
    session.wait_for(b"done-42", mark)
    text = session.seen[mark:]
    report(name, b"\nfront" in text and b"\nback" not in text, session)
    session.close()

# Job control goes on after set ran while standard input was redirected.
for name, line in [
        ("job control after set in a redirected loop", b"while read l; do set -- $l; done < input.txt"),
        ("job control turned on in a redirected group", b"set +m; { set -m; } < input.txt")]:
    session = Session()
    mark = session.send(line + b"; echo done-$((40+2))\n")
    session.wait_for(b"done-42", mark)
    session.send(b"/bin/sleep 1 &\n")
    mark = session.send(b"fg; echo status-$?\n")
    report(name, session.wait_for(b"status-0", mark, 5.0) and b"no job control" not in session.seen[mark:], session)
    session.close()

# A background command that takes the terminal does not end the shell.
session = Session()
mark = session.send(b"/usr/bin/python3 -I thief.py &\n")
session.wait_for(b"stolen-now", mark)
time.sleep(0.3)
session.send(b"\n")
time.sleep(0.3)
mark = session.send(b"echo second-$((40+2))\n")
report("terminal taken by a background command", session.wait_for(b"second-42", mark, 5.0), session)
session.close()

# A shell put in the background leaves the terminal to the shell that put it there.
session = Session()
mark = session.send(b"PS1='inner> ' " + shell.encode() + b" -i\n")
session.wait_for(b"inner> ", mark)
mark = session.send(b"kill -STOP $$\n")
session.wait_for(b"ready> ", mark)
session.send(b"bg\n")
time.sleep(1.0)
mark = session.send(b"echo second-$((40+2))\n")
passed = session.wait_for(b"second-42", mark, 5.0)
mark = session.send(b"echo third-$((40+2))\n")
passed = session.wait_for(b"third-42", mark, 5.0) and passed
report("a shell in the background does not take the terminal", passed, session)
session.close()

# A shell that starts job control late is not stopped by its own terminal: it
# keeps the trap it had, and its commands get the stops at their default.
with open("stops.py", "w") as stream:
    stream.write("import signal\n"
                 "stops = [signal.SIGTSTP, signal.SIGTTIN, signal.SIGTTOU]\n"
                 "print('default-%d' % sum(signal.getsignal(s) == signal.SIG_DFL for s in stops))\n")
session = Session()
mark = session.send(b"PS1='inner> ' " + shell.encode() + b" -i &\n")
# It has started without the terminal once reading its first line has stopped it.
stopped = False
for attempt in range(40):
    session.send(b"jobs\n")
    stopped = session.wait_for(b"Stopped", mark, 0.25)
    if stopped:
        break
mark = session.send(b"fg\n")
session.wait_for(b"\ninner> ", mark)
late = mark
session.send(b"trap 'echo caught-$((40+2))' TSTP; set -m\n")
mark = session.send(b"/usr/bin/python3 -I stops.py\n")
passed = session.wait_for(b"default-3", mark, 5.0) and stopped
mark = session.send(b"/bin/true; X=1 /bin/true; kill -TSTP $$; echo second-$((40+2))\n")
passed = session.wait_for(b"second-42", mark, 5.0) and passed
passed = b"caught-42" in session.seen[mark:] and b"Stopped" not in session.seen[late:] and passed
report("job control started late", passed, session)
session.close()

# A shell that had SIGTTOU reset or trapped still gives and retakes the
# terminal without being stopped by SIGTTOU, and Ctrl-Z followed by fg works.
for name, line in [
        ("trap reset on TTOU then foreground command", b"trap '' TTOU; trap - TTOU; /bin/true; echo ok-$((40+2))"),
        ("trap handler on TTOU then foreground command", b"trap 'echo t' TTOU; /bin/true; echo ok-$((40+2))")]:
    session = Session()
    mark = session.send(line + b"\n")
    passed = session.wait_for(b"ok-42", mark, 3.0)
    if passed:
        mark2 = session.send(b"echo after-$((40+2))\n")
        passed = session.wait_for(b"after-42", mark2, 3.0)
    report(name, passed, session)
    session.close()

session = Session()
mark = session.send(b"/bin/sleep 100\n")
time.sleep(0.3)
session.send(b"\x1a")
stopped = session.wait_for(b"ready> ", mark, 5.0)
mark2 = session.send(b"fg\n")
time.sleep(0.3)
session.send(b"\x03")
resumed = session.wait_for(b"ready> ", mark2, 5.0)
mark3 = session.send(b"echo fg-ok-$((40+2))\n")
passed = stopped and resumed and session.wait_for(b"fg-ok-42", mark3, 5.0)
report("sleep 100 Ctrl-Z then fg", passed, session)
session.close()

# A read that fails ends the shell, which says why.
if os.path.exists("fails"):
    os.rename("fails", "fails.old")
session = Session({"LD_PRELOAD": library, "READ_FAILS": os.path.abspath("fails")})
open("fails", "w").close()
mark = session.send(b"\n")
session.wait_for(b"never", mark, 3.0)
report("failed read says why", session.ended and b"No such device or address" in session.seen[mark:], session)
session.close()

# Ctrl-D ends the shell and says nothing.
session = Session()
mark = session.send(b"\x04")
session.wait_for(b"never", mark, 3.0)
report("end of input is quiet", session.ended and session.seen[mark:].strip() == b"", session)
session.close()

sys.exit(1 if failures else 0)
