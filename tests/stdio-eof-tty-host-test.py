# Types ends of file at the questions of ex, mailx and pax on a pseudo-terminal,
# and interrupts at those of mailx.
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
INTERRUPT = "\x03"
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


def run(work, program, arguments, typed, start="/dev/null"):
    """Runs a program on a terminal and types each text once it is quiet.

    start is the start-up file of mailx.  Gives what it wrote, how many texts
    were typed before it ended, and its exit status, or None for a program that
    had to be stopped.
    """
    environment = {"HOME": work, "MAILRC": start, "DEAD": os.path.join(work, "dead"), "TMPDIR": work, "TERM": "dumb", "PATH": "/usr/bin:/bin", "LC_ALL": "C"}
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


def test_mailx_interrupt(work):
    """The interrupt key at the questions mailx asks after the body."""
    box = os.path.join(work, "box")
    start = os.path.join(work, "start")
    delivered = os.path.join(work, "delivered")
    dead = os.path.join(work, "dead")
    user = subprocess.run(["id", "-un"], capture_output=True, text=True).stdout.strip()
    write(box, "From a@b Thu Dec 24 12:00:00 2026\nSubject: s\n\nhello\n\n")
    once = "(Interrupt -- one more to kill letter)\n"
    body = ["the subject\n", "the body\n"]
    twice = body + [END, INTERRUPT, INTERRUPT]
    name = user + "\n"

    # Each case: its name, the start-up file, what is typed, whether the message is
    # sent, whether it has a copy, whether it is saved, and a text that is written
    # with the number of times.
    cases = [
        ("twice at Cc", "set askcc\n", twice, False, False, True, once, 1),
        ("twice at Bcc", "set askbcc\n", twice, False, False, True, once, 1),
        ("twice at Cc before Bcc", "set askcc\nset askbcc\n", twice, False, False, True, "Bcc: ", 0),
        ("twice at Cc, not saved", "set askcc\nset nosave\n", twice, False, False, False, once, 1),
        ("once at Cc", "set askcc\n", body + [END, INTERRUPT, name], True, True, False, once, 1),
        ("once at Cc and once at Bcc", "set askcc\nset askbcc\n",
         body + [END, INTERRUPT, "\n", INTERRUPT, "\n"], True, False, False, once, 2),
        ("once in the body and once at Cc", "set askcc\n",
         body + [INTERRUPT, END, INTERRUPT, name], True, True, False, once, 2),
        ("an end at Cc", "set askcc\n", body + [END, END], True, False, False, once, 0),
        ("ignored at Cc", "set askcc\nset ignore\n",
         body + [END, INTERRUPT, INTERRUPT, name], True, True, False, "@\nCc: ", 2),
        ("once at a question of ~h", "", body + ["~h\n", "\n", "\n", INTERRUPT, "\n", END], True, False, False, once, 0),
        ("twice at Subject", "set asksub\n", [INTERRUPT, INTERRUPT], False, False, False, once, 1),
        ("once at Subject", "set asksub\n", [INTERRUPT, "the subject\n", "the body\n", END], True, False, False, once, 1),
        ("ignored at Subject", "set asksub\nset ignore\n",
         [INTERRUPT, INTERRUPT, "the subject\n", "the body\n", END], True, False, False, "@\nSubject: ", 2),
    ]
    for mode in ("receive", "send"):
        for what, variables, answers, is_sent, has_copy, is_saved, text, times in cases:
            case = "mailx, %s mode, %s" % (mode, what)
            write(start, variables)
            write(delivered, "")
            write(dead, "old\n")
            if mode == "receive":
                arguments = ["-n", "-f", box]
                typed = ["mail %s\n" % user] + answers + ["echo STILL-$((1+1))\n", "x\n"]
                expected = 0
            else:
                arguments = ["-n", user]
                typed = answers
                expected = 0 if is_sent else 1
            output, count, code = run(work, "mailx", arguments, typed, start)
            with open(delivered) as message:
                sent = message.read()
            with open(dead) as message:
                saved = message.read()
            check(count == len(typed), case, "ended after %d of %d texts" % (count, len(typed)), output)
            check(code == expected, case, "status %s" % code, output)
            check(("the body" in sent) == is_sent, case, "sent or not", output + sent)
            check(("Cc: " + user in sent) == has_copy, case, "the copy", output + sent)
            check(("the body" in saved) == is_saved, case, "saved or not", output + saved)
            check(is_saved or saved == "old\n", case, "the dead letter changed", saved)
            check(output.count(text) == times, case, "%r not written %d times" % (text, times), output)
            check(mode == "send" or "\nSTILL-" in output, case, "the prompt did not come back", output)

    # The option i does what the variable ignore does.
    write(start, "set askcc\n")
    write(delivered, "")
    typed = body + [END, INTERRUPT, INTERRUPT, name]
    output, count, code = run(work, "mailx", ["-n", "-i", user], typed, start)
    with open(delivered) as message:
        sent = message.read()
    check(code == 0 and "Cc: " + user in sent, "mailx -i", "status %s" % code, output + sent)
    check(output.count("@\nCc: ") == 2, "mailx -i", "the question was not asked again", output)

    write(start, "set asksub\n")
    write(delivered, "")
    typed = [INTERRUPT, INTERRUPT, "the subject\n", "the body\n", END]
    output, count, code = run(work, "mailx", ["-n", "-i", user], typed, start)
    with open(delivered) as message:
        sent = message.read()
    check(code == 0 and "Subject: the subject" in sent and "the body" in sent,
          "mailx -i at Subject", "status %s" % code, output + sent)
    check(output.count("@\nSubject: ") == 2, "mailx -i at Subject",
          "the subject question was not asked again", output)

    # A message given up at a question leaves the one it was written in as it was.
    case = "mailx, a message inside another given up at Cc"
    write(start, "set askcc\n")
    write(delivered, "")
    write(dead, "old\n")
    inner = ["~:mail %s\n" % user, "inner\n", "inside\n", END, INTERRUPT, INTERRUPT]
    typed = ["mail %s\n" % user] + body + inner + [END, name, "echo STILL-$((1+1))\n", "x\n"]
    output, count, code = run(work, "mailx", ["-n", "-f", box], typed, start)
    with open(delivered) as message:
        sent = message.read()
    with open(dead) as message:
        saved = message.read()
    check(count == len(typed) and code == 0, case, "%d of %d texts, status %s" % (count, len(typed), code), output)
    check("the body" in sent and "Cc: " + user in sent and "inside" not in sent, case, "the outer message", output + sent)
    check("inside" in saved, case, "the inner message was not saved", saved)
    check(output.count(once) == 1, case, "the end was taken for an interrupt", output)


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
    test_mailx_interrupt(work)
    test_pax(work)
    return 0 if failures == 0 else 1


sys.exit(main())
