# Types ends of file at the questions of ex, mailx and pax on a pseudo-terminal.
#
#   stdio-eof-tty-host-test.py WORKDIR
#
# WORKDIR holds the programs ex, mailx and pax and the script deliver, which
# keeps in WORKDIR/delivered the message mailx gives it.  Exits 1 if a check
# failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
import os
import pty
import select
import subprocess
import sys
import time

END = "\x04"
failures = 0


def check(good, case, what, output=""):
    """Counts a check that failed and shows what the program wrote."""
    global failures
    if not good:
        failures += 1
        print("FAIL %s: %s\n%s" % (case, what, output))


def write(path, text):
    with open(path, "w") as output:
        output.write(text)


def run(work, program, arguments, typed):
    """Runs a program on a terminal and types each text once it is quiet.

    Gives what it wrote, how many texts were typed before it ended, and its
    exit status, or None for a program that had to be stopped.
    """
    environment = {"HOME": work, "MAILRC": "/dev/null", "TERM": "dumb", "PATH": "/usr/bin:/bin", "LC_ALL": "C"}
    pid, terminal = pty.fork()
    if pid == 0:
        os.chdir(work)
        os.execve(os.path.join(work, program), [program] + arguments, environment)
    output = b""
    alive = True
    count = 0
    for text in list(typed) + [None]:
        # The last round, with nothing to type, waits for the end.
        quiet = 3.0 if text is None else 0.4
        while alive and select.select([terminal], [], [], quiet)[0]:
            try:
                data = os.read(terminal, 65536)
            except OSError:
                data = b""
            alive = len(data) > 0
            output += data
        if not alive or text is None:
            break
        os.write(terminal, text.encode())
        count += 1
    os.close(terminal)

    # A program that did not end loses its terminal, and is stopped if that is not enough.
    limit = time.monotonic() + 3
    ended, status = os.waitpid(pid, os.WNOHANG)
    while ended == 0 and time.monotonic() < limit:
        time.sleep(0.05)
        ended, status = os.waitpid(pid, os.WNOHANG)
    if ended == 0:
        os.kill(pid, 9)
        os.waitpid(pid, 0)
    code = None if alive or ended == 0 else os.waitstatus_to_exitcode(status)
    return output.decode(errors="replace").replace("\r", ""), count, code


def test_ex(work):
    """The three things ex reads besides commands, and the end of the commands themselves."""
    text = os.path.join(work, "text")
    start = ["-c", "set directory=" + work, text]
    cases = [
        ("ex, the text of an append", ["a\n", "three\n", END]),
        ("ex, an append with no newline at its end", ["a\n", "three", END, END]),
        ("ex, the answer of a confirmation", ["%s/a/X/c\n", "y\n", END]),
        ("ex, the next line of a replacement", ["s/a/X\\\n", END]),
        ("ex, the next line of a global command", ["g/a/p\\\n", END]),
    ]
    for case, typed in cases:
        write(text, "a one\na two\n")
        typed = typed + ["echo\n", "=\n", "q!\n"]
        output, count, code = run(work, "ex", start, typed)
        check(count == len(typed), case, "ended after %d of %d texts" % (count, len(typed)), output)
        check(code is not None, case, "q! did not end it", output)

    # One end is enough at the prompt.
    write(text, "a one\n")
    output, count, code = run(work, "ex", start, ["=\n", END])
    check(count == 2 and code == 0, "ex, the prompt", "one end did not end it: status %s" % code, output)


def test_ex_script(work):
    """ex -s on a pipe or a file that ends in the middle of something ends."""
    text = os.path.join(work, "text")
    scripts = {"commands": "=\n", "append": "a\nthree\n", "confirmation": "%s/a/X/c\ny\n", "replacement": "s/a/X\\\n"}
    for name, script in scripts.items():
        for source in ("pipe", "file"):
            case = "ex -s, %s from a %s" % (name, source)
            write(text, "a one\na two\n")
            write(os.path.join(work, "script"), script)
            command = [os.path.join(work, "ex"), "-s", "-c", "set directory=" + work, text]
            try:
                if source == "pipe":
                    subprocess.run(command, input=script.encode(), capture_output=True, timeout=5)
                else:
                    with open(os.path.join(work, "script")) as opened:
                        subprocess.run(command, stdin=opened, capture_output=True, timeout=5)
                check(True, case, "")
            except subprocess.TimeoutExpired:
                check(False, case, "does not end")


def test_mailx(work):
    """The answers mailx asks for around the body of a message, and the body."""
    box = os.path.join(work, "box")
    delivered = os.path.join(work, "delivered")
    user = subprocess.run(["id", "-un"], capture_output=True, text=True).stdout.strip()
    write(box, "From a@b Thu Dec 24 12:00:00 2026\nSubject: s\n\nhello\n\n")
    cases = [
        ("mailx, the end of the body", ["the subject\n", "the body\n", END], "the subject"),
        ("mailx, a subject with no newline", ["the subject", END, END, "the body\n", END], "the subject"),
        ("mailx, no subject", [END, "the body\n", END], None),
    ]
    for case, answers, subject in cases:
        write(delivered, "")
        typed = ["mail %s\n" % user] + answers + ["echo STILL-$((1+1))\n", "x\n"]
        output, count, code = run(work, "mailx", ["-n", "-f", box], typed)
        with open(delivered) as message:
            sent = message.read()
        check(count == len(typed), case, "ended after %d of %d texts" % (count, len(typed)), output)
        check(code == 0, case, "status %s" % code, output)
        check("the body" in sent, case, "the body was not sent", sent)
        if subject is not None:
            check("Subject: " + subject in sent, case, "the subject was not sent", sent)


def test_pax(work):
    """The new names pax -i asks for."""
    pax = os.path.join(work, "pax")
    archive = os.path.join(work, "archive")
    for name in ("one", "two"):
        write(os.path.join(work, name), name)
    arguments = ["-w", "-i", "-f", archive, "one", "two"]
    cases = [
        ("pax -i, a name with no newline", ["first", END, END, "second\n"], 0, "first\nsecond\n"),
        ("pax -i, no name", [END], 1, None),
    ]
    for case, typed, expected, names in cases:
        output, count, code = run(work, "pax", arguments, typed)
        check(count == len(typed), case, "ended after %d of %d texts" % (count, len(typed)), output)
        check(code == expected, case, "status %s" % code, output)
        if names is not None:
            listed = subprocess.run([pax, "-f", archive], capture_output=True, text=True, timeout=10).stdout
            check(listed == names, case, "the names in the archive", listed)


def main():
    work = sys.argv[1]
    test_ex(work)
    test_ex_script(work)
    test_mailx(work)
    test_pax(work)
    return 0 if failures == 0 else 1


sys.exit(main())
