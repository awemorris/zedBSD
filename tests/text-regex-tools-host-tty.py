# Runs ed with a terminal as its standard input, types text input that ends with
# the end-of-file character and then commands, and writes what ed printed.
#
#   /usr/bin/python3 -I tests/text-regex-tools-host-tty.py PROGRAM [ARG...]
#
# The end-of-file character ends the input of a command only at a terminal,
# where ed is expected to read the commands that follow it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
import os
import subprocess
import sys
import termios

# "a", one line, the end-of-file character, then print that line and quit.
TYPED = b"a\none\n\x041p\nQ\n"

master, slave = os.openpty()

# Nothing is echoed, so the terminal holds nothing that is not read.
attributes = termios.tcgetattr(slave)
attributes[3] &= ~termios.ECHO
termios.tcsetattr(slave, termios.TCSANOW, attributes)

editor = subprocess.Popen(sys.argv[1:], stdin=slave, stdout=subprocess.PIPE)
os.close(slave)
os.write(master, TYPED)

try:
    output, _ = editor.communicate(timeout=10)
except subprocess.TimeoutExpired:
    editor.kill()
    output, _ = editor.communicate()
    sys.exit("the editor did not end")

sys.stdout.buffer.write(output)
