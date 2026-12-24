# Runs an awk program on a pseudo terminal and types at it: a line, the end of
# input, another line and the end of input again.  Writes the lines awk printed
# that start with "1 " or "2 ", then its exit status, with | between them.
#
#   /usr/bin/python3 -I tests/text-regex-tools-host-awk-tty.py AWK PROGRAM
#
# Used by tests/text-regex-tools-host-test.sh.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import os
import pty
import select
import signal
import sys
import time

# The seconds the whole exchange may take.
LIMIT = 20


def main():
    awk = sys.argv[1]
    program = sys.argv[2]

    # The child is awk, with the pseudo terminal as its standard streams.
    child, terminal = pty.fork()
    if child == 0:
        os.execv(awk, ['awk', program])

    # The terminal hands the lines and the ends over one read at a time.
    os.write(terminal, b'a\n\x04b\n\x04')

    # Collects what comes back until the child closes the terminal.
    output = b''
    deadline = time.monotonic() + LIMIT
    while True:
        left = deadline - time.monotonic()
        if left <= 0:
            os.kill(child, signal.SIGKILL)
            break
        ready, _, _ = select.select([terminal], [], [], left)
        if not ready:
            continue
        try:
            data = os.read(terminal, 4096)
        except OSError:
            break
        if not data:
            break
        output += data

    # The lines of awk's two loops, without the echo of what was typed.
    _, status = os.waitpid(child, 0)
    lines = output.decode('utf-8', 'replace').replace('\r', '').split('\n')
    found = [line for line in lines if line.startswith(('1 ', '2 '))]
    found.append('exit %d' % os.waitstatus_to_exitcode(status))
    print('|'.join(found))


main()
