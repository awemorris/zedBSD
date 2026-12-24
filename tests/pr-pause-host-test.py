# Runs pr -p on a pseudo-terminal and answers its pauses.
#
#   pr-pause-host-test.py PR TEXT
#
# PR is the program and TEXT a file this script writes the input to.  pr rings
# the bell once for each pause, so the bells and the page headers seen after
# each answer say whether it waited.  The input is a file, a pipe or the
# terminal itself.  Exits 1 if a check failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
import os
import pty
import select
import sys
import time

PAGES = 4
BODY = 10  # the lines of text on a page of -l 20
END = b"\x04"
LINE = b"\n"


class Session:
    """One run of pr with its output on a pseudo-terminal."""

    def __init__(self, program, arguments, piped):
        self.seen = b""
        self.open = True
        self.pid, self.terminal = pty.fork()
        if self.pid == 0:
            if piped is not None:
                os.dup2(os.open(piped, os.O_RDONLY), 0)
            os.execv(program, ["pr", "-p", "-l", "20"] + arguments)

    def read(self, seconds):
        """Takes what comes within the time; gives False when nothing came."""
        ready, _, _ = select.select([self.terminal], [], [], seconds)
        if not ready:
            return False
        try:
            data = os.read(self.terminal, 65536)
        except OSError:
            data = b""
        if not data:
            self.open = False
            return False
        self.seen += data
        return True

    def settle(self, bells):
        """Waits for a number of bells, then until pr is quiet."""
        limit = time.monotonic() + 5
        while self.open and self.seen.count(b"\a") < bells and time.monotonic() < limit:
            self.read(0.1)
        while self.open and self.read(0.4):
            pass

    def state(self):
        """Gives the pauses and the page headers so far."""
        return self.seen.count(b"\a"), self.seen.count(b" Page ")


def answered(name, session, answers, before):
    """Answers each pause; before is the text of a page to type ahead of it, or None."""
    good = True
    for page, answer in enumerate(answers, 1):
        if before is not None:
            os.write(session.terminal, before)
        session.settle(page)
        if session.state() != (page, page - 1):
            print("FAIL %s: before answer %d: pauses and pages %s" % (name, page, session.state()))
            good = False
        if not session.open:
            break
        os.write(session.terminal, answer)
    if before is not None and session.open:
        session.settle(0)
        os.write(session.terminal, END)
    limit = time.monotonic() + 5
    while session.open and time.monotonic() < limit:
        session.read(0.1)
    if session.open or session.state() != (PAGES, PAGES):
        print("FAIL %s: at the end: pauses and pages %s, ended %s" % (name, session.state(), not session.open))
        good = False
    os.close(session.terminal)
    os.waitpid(session.pid, 0)
    return good


def main():
    program, text = sys.argv[1:]
    with open(text, "w") as output:
        for number in range(PAGES * BODY):
            output.write("line %d\n" % number)
    typed = b"".join(b"typed %d\n" % number for number in range(BODY))
    good = True
    for answers in ([END] * PAGES, [LINE] * PAGES, [END, LINE, END, LINE]):
        good &= answered("file", Session(program, [text], None), answers, None)
        good &= answered("standard input", Session(program, [], text), answers, None)
        good &= answered("typed input", Session(program, [], None), answers, typed)
    return 0 if good else 1


sys.exit(main())
