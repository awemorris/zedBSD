# Drives the service console on a pseudo terminal and through a pipe.
#
#   python3 tests/service-console-host-test.py CONSOLE
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
import os
import pty
import subprocess
import sys
import termios

PROMPT = b"service> "

# What is typed, and what the console must say about it (init's request, or its own answer).
CASES = [
    ("plain", b"start abc\n", b"ASKED [abc]"),
    ("backspace DEL", b"start abx\x7fc\n", b"ASKED [abc]"),
    ("backspace BS", b"start abx\x08c\n", b"ASKED [abc]"),
    ("left and insert", b"start ac\x1b[Db\n", b"ASKED [abc]"),
    ("home and delete", b"xstart abc\x1b[H\x1b[3~\n", b"ASKED [abc]"),
    ("control-U", b"stop nothing\x15start abc\n", b"ASKED [abc]"),
    ("control-W", b"start other-name \x17abc\n", b"ASKED [abc]"),
    ("control-C", b"start other\x03start abc\n", b"ASKED [abc]"),
    ("history", b"\x1b[A\n", b"ASKED [abc]"),
    ("not ASCII", b"start \xc3\xa9\n", b"service: a command has printable ASCII characters only"),
    ("too long", b"start " + b"a" * 600 + b"\n", b"service: input line too long"),
    ("help", b"?\n", b"Commands:"),
]


def fail(what, output):
    print("service-console-host-test: FAIL (%s)" % what)
    print(repr(output[-600:]))
    sys.exit(1)


def read_until(master, text, what):
    output = b""
    while text not in output:
        try:
            piece = os.read(master, 4096)
        except OSError:
            piece = b""
        if not piece:
            fail(what, output)
        output += piece
    return output


console = sys.argv[1]

# Each line at the terminal: the prompt comes back only after the answer, so nothing is read too early.
child, master = pty.fork()
if child == 0:
    os.execv(console, [console])
read_until(master, PROMPT, "no prompt")
for name, keys, answer in CASES:
    os.write(master, keys)
    seen = read_until(master, answer, name)
    if b"command has printable" in seen and b"printable" not in answer:
        fail(name, seen)
    if PROMPT not in seen[seen.index(answer):]:
        read_until(master, PROMPT, name + ": no prompt after it")
    print("PASS %s" % name)

# Ctrl-D ends the console with success, and the terminal is back in canonical mode with echo.
os.write(master, b"\x04")
read_until(master, b"END 0", "control-D")
attributes = termios.tcgetattr(master)
if attributes[3] & (termios.ICANON | termios.ECHO) != termios.ICANON | termios.ECHO:
    fail("the terminal's modes", b"")
os.waitpid(child, 0)
print("PASS control-D")

# A pipe is read as it is: a control character is refused, and the next line is run.
result = subprocess.run([console], input=b"start a\x08b\nstart abc\n", capture_output=True, timeout=20)
if b"service: a command has printable ASCII characters only\n" not in result.stderr:
    fail("pipe: a control character", result.stderr)
if result.stdout.count(b"ASKED") != 1 or b"ASKED [abc]" not in result.stdout or b"END 0" not in result.stdout:
    fail("pipe: the next line", result.stdout)
print("PASS pipe")
print("service-console-host-test: ok")
