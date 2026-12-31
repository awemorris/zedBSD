# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""The Secure PIN as /usr/sbin/passkey handles it, run by
tests/passkey-secure-pin-host-test.sh with its test directory.

The directory holds three passkeys: passkey-real runs the whole passkey-tpm
against the false chip served on the socket "chip", passkey-script runs the
script "tpm-script" that a case writes, and passkey-none has no program there.
The script keeps the request it got and a line for each time it was started.

Each case writes the accounts, /etc/passkey and the count of wrong PINs,
gives the request on passkey's standard input and compares its one line of
answer, its exit status, the count, the lines of the file and whether the
program was started.
"""

import glob
import importlib.util
import os
import subprocess
import sys

# The served chip, whose file name is not a module's name.
_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "passkey-tpm-chip.py")
_spec = importlib.util.spec_from_file_location("passkey_tpm_chip", _path)
served = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(served)

UID, PIN, WRONG, NEW_PIN, HASH_PIN = 1000, "123456", "000000", "654321", "4321"
PASSWORD = "secret123"
HEADER = "# zedBSD passkey 1\n"
FIDO_LINE = "awe:1000:fido2:AAAA:BBBB:0:zedbsd.login:Key:2026-10-05"
RECOVERY_LINE = "awe:1000:recovery:$6$salt$recovery"
COMMENT = "# a comment"
UNJUDGED = ("chip-gone", "chip-changed", "chip-locked", "chip-owned", "device", "busy")


def crypt_hash(text, salt):
    done = subprocess.run(["openssl", "passwd", "-6", "-salt", salt, text], stdout=subprocess.PIPE, check=True)
    return done.stdout.decode("ascii").strip()


class Test:
    def __init__(self, directory):
        self.directory = directory
        self.server = served.Server(os.path.join(directory, "chip"))
        self.failed = 0
        self.problems = []
        self.marks = 0
        os.mkdir(self.path("tries"), 0o700)
        self.write("accounts",
                   "awe 1000 %s -1\n" % crypt_hash(PASSWORD, "securepinsalt") +
                   "pk 1003 *passkey -1\n" +
                   "_passkey 71 - -1\n")
        self.write("tpm-script",
                   "#!/bin/sh\n"
                   "cat > \"%(d)s/tpm-request\"\n"
                   "echo started >> \"%(d)s/tpm-started\"\n"
                   ". \"%(d)s/tpm-behaviour\"\n" % {"d": directory}, 0o755)
        self.behave("exit 0")
        self.reset()

    def path(self, name):
        return os.path.join(self.directory, name)

    def write(self, name, text, mode=0o600):
        path = self.path(name)
        if os.path.exists(path):
            os.chmod(path, 0o600)
        with open(path, "w") as file:
            file.write(text)
        os.chmod(path, mode)

    def read(self, name):
        path = self.path(name)
        if not os.path.exists(path):
            return None
        with open(path, "rb") as file:
            return file.read().decode("ascii", "replace")

    def passkey(self, *lines):
        self.write("passkey", HEADER + "".join(line + "\n" for line in lines))

    def behave(self, shell):
        self.write("tpm-behaviour", shell + "\n")

    def tries(self, text):
        """Sets awe's count of wrong PINs; "" is a count just made."""
        self.write("tries/1000", text)

    def count(self):
        return self.read("tries/1000")

    def reset(self):
        """No program started, no request kept, no wrong PIN counted."""
        self.write("tpm-started", "")
        self.write("tpm-request", "")
        self.tries("")

    def started(self):
        return len(self.read("tpm-started").splitlines())

    def chip(self):
        """A new chip holding the key of awe's line, which is in /etc/passkey."""
        chip = served.ServedChip()
        chip.line = served.enrolled_line(chip, "awe", UID, PIN)
        self.server.chip = chip
        self.passkey(chip.line)
        return chip

    def empty_chip(self):
        chip = served.ServedChip()
        self.server.chip = chip
        return chip

    def run(self, program, request):
        process = subprocess.run([self.path("passkey-" + program)], input=request.encode("ascii"),
                                 stdout=subprocess.PIPE, timeout=60)
        return process.stdout.decode("ascii", "replace"), process.returncode

    def check(self, label, good):
        if not good:
            self.problems.append(label)

    def expect(self, label, program, request, answer, status=None):
        output, code = self.run(program, request)
        if status is None:
            status = 0 if answer.startswith("ok ") else 1
        self.check("%s: answer %r status %d" % (label, output[:200], code), output == answer and code == status)

    def counted(self, label, text):
        self.check("%s: count %r, wanted %r" % (label, self.count(), text), self.count() == text)

    def launched(self, label, times):
        self.check("%s: started %d times, wanted %d" % (label, self.started(), times), self.started() == times)

    def row(self, title):
        if self.server.errors:
            self.problems.append("server %r" % self.server.errors)
            del self.server.errors[:]
        if self.problems:
            self.failed += 1
            print("FAIL: %s" % title)
            for problem in self.problems:
                print("      %s" % problem)
        else:
            print("ok: %s" % title)
        sys.stdout.flush()
        self.problems = []

    def die_after_rename(self, on):
        if on:
            self.write("die-after-rename", "")
        else:
            self.marks += 1
            os.rename(self.path("die-after-rename"), self.path("die-after-rename.%d" % self.marks))


def auth(name="awe", secret=PIN):
    return "auth\n%s\npin\n%s\n" % (name, secret)


def ask(operation, name="awe"):
    return "%s\n%s\n" % (operation, name)


def enroll(name="awe", secret=NEW_PIN, chip="same"):
    return "enroll-tpm\n%s\n%s\n%s\n" % (name, secret, chip)


def make_line(name="carol", uid="1005", secret=PIN):
    return "make-line\n%s\n%s\n%s\n" % (name, uid, secret)


OK = "ok uid=%d\n" % UID


def fail(word):
    return "fail %s\n" % word


def state_facts(word, key, lockout, limit, interval):
    return ("ok uid=%d chip=%s key=%s owner-auth=0 lockout-auth=%d weak=0 tries=0 max=%d interval=%d\n" %
            (UID, word, key, lockout, limit, interval))


def hash_pin_line():
    return "awe:1000:pin:%s" % crypt_hash(HASH_PIN, "hashpinsalt")


def right_pin(test):
    test.chip()
    test.reset()
    test.expect("right", "real", auth(), OK)
    test.counted("right", "0\n")
    test.row("1: the right Secure PIN signs in, and the count starts again")


def wrong_pin(test):
    test.chip()
    test.reset()
    test.expect("wrong", "real", auth(secret=WRONG), fail("bad-secret"))
    test.counted("wrong", "1\n")
    test.row("2: a wrong Secure PIN is counted")


def off_after_five(test):
    test.passkey(served.enrolled_line(served.ServedChip(), "awe", UID, PIN))
    test.reset()
    test.behave("echo 'fail bad-secret'")
    for attempt in range(5):
        test.expect("wrong %d" % attempt, "script", auth(secret=WRONG), fail("bad-secret"))
    test.check("request %r" % test.read("tpm-request"), test.read("tpm-request") == auth(secret=WRONG))
    test.behave("echo 'ok uid=1000'")
    test.expect("sixth", "script", auth(), fail("pin-off"))
    test.counted("sixth", "5\n")
    test.launched("sixth", 5)
    test.row("3: five wrong PINs turn it off: the sixth asks the program nothing")


def not_judged(test):
    test.passkey(served.enrolled_line(served.ServedChip(), "awe", UID, PIN))
    test.reset()
    times = 0
    for word in UNJUDGED:
        for before, after in (("4\n", "4\n"), ("", "0\n")):
            test.tries(before)
            test.behave("echo 'fail %s'" % word)
            test.expect("%s from %r" % (word, before), "script", auth(), fail(word))
            test.counted("%s from %r" % (word, before), after)
            times += 1
    test.launched("unjudged", times)
    test.row("4: a PIN the chip did not judge is not counted")


def judged(test):
    test.passkey(served.enrolled_line(served.ServedChip(), "awe", UID, PIN))
    test.reset()
    cases = (("internal", "echo 'fail internal'", "internal"),
             ("silent", "exit 0", "internal"),
             ("killed", "kill -9 $$", "internal"),
             ("unknown word", "echo 'fail frobnicate'", "frobnicate"),
             ("two lines", "printf 'fail busy\\nfail busy\\n'", "internal"),
             ("no line end", "printf 'fail device'", "internal"),
             ("neither", "echo 'maybe'", "internal"),
             ("too long", "printf 'ok '; head -c 5000 /dev/zero | tr '\\0' a; echo", "internal"),
             ("another's ok", "echo 'ok uid=1001'", "internal"),
             ("ok and more", "echo 'ok uid=1000 more'", "internal"))
    for label, shell, word in cases:
        test.tries("2\n")
        test.behave(shell)
        test.expect(label, "script", auth(), fail(word))
        test.counted(label, "3\n")
    test.row("5: an answer of no judged word, none at all, and a killed program count")


def no_program(test):
    test.passkey(served.enrolled_line(served.ServedChip(), "awe", UID, PIN))
    test.reset()
    test.tries("2\n")
    before = test.read("passkey")
    test.expect("auth", "none", auth(), fail("chip-gone"))
    test.expect("enroll-tpm", "none", enroll(), fail("chip-none"))
    test.expect("make-line", "none", make_line(), fail("chip-none"))
    test.expect("chip-state", "none", ask("chip-state"), state_facts("none", "none", 0, 0, 0))
    test.counted("no program", "2\n")
    test.check("file changed", test.read("passkey") == before)
    test.row("6: without passkey-tpm: chip-gone, chip-none, chip=none; nothing counted or changed")


def both_lines(test):
    test.passkey(hash_pin_line(), served.enrolled_line(served.ServedChip(), "awe", UID, PIN))
    test.reset()
    test.behave("echo 'ok uid=1000'")
    test.expect("hash PIN", "script", auth(secret=HASH_PIN), OK)
    test.expect("chip PIN", "script", auth(), fail("bad-secret"))
    test.expect("styles", "script", ask("styles"), "ok uid=1000 styles=password,pin\n")
    test.launched("both", 0)
    test.row("7: with a pin line beside a tpm line, the pin line alone counts")


def enroll_new(test):
    chip = test.empty_chip()
    test.passkey(RECOVERY_LINE)
    test.reset()
    test.tries("3\n")
    test.expect("enroll", "real", enroll(), OK)
    test.counted("enroll", "0\n")
    lines = test.read("passkey").splitlines()
    # The key's line takes the place of the PIN's lines; the others stay.
    test.check("lines %r" % [l[:30] for l in lines],
               len(lines) == 3 and lines[1] == RECOVERY_LINE and lines[2].startswith("awe:1000:tpm:1:o:"))
    test.expect("sign in", "real", auth(secret=NEW_PIN), OK)
    test.check("claims %d" % chip.claims, chip.claims == 2)
    test.reset()
    test.tries("3\n")
    test.behave("echo 'fail chip-changed'")
    test.expect("refused", "script", enroll(chip="changed"), fail("chip-changed"))
    test.counted("refused", "3\n")
    test.check("request %r" % test.read("tpm-request"), test.read("tpm-request") == enroll(chip="changed"))
    test.behave("echo 'ok uid=1000'")
    test.expect("accepted", "script", enroll(), OK)
    test.counted("accepted", "0\n")
    test.expect("unknown name", "script", enroll(name="nobody"), fail("no-such-user"))
    test.launched("enroll", 2)
    test.row("8: enroll-tpm: passkey-tpm's answer; only an ok starts the count again")


def made_line(test):
    test.empty_chip()
    test.passkey(FIDO_LINE)
    test.reset()
    test.tries("3\n")
    before = test.read("passkey")
    output, code = test.run("real", make_line())
    test.check("answer %r status %d" % (output[:60], code),
               code == 0 and output.startswith("ok line=carol:1005:tpm:1:o:") and output.count("\n") == 1)
    test.counted("make-line", "3\n")
    test.check("file changed", test.read("passkey") == before)
    test.behave("echo 'ok line=something'")
    test.expect("passed on", "script", make_line(), "ok line=something\n")
    test.check("request %r" % test.read("tpm-request"), test.read("tpm-request") == make_line())
    test.row("9: make-line for a name this system does not have: the answer, and nothing changes")


def chip_state(test):
    test.chip()
    test.reset()
    test.tries("3\n")
    test.expect("match", "real", ask("chip-state"), state_facts("ready", "match", 1, 32, 7200))
    test.expect("unknown name", "real", ask("chip-state", "nobody"), fail("no-such-user"))
    test.counted("chip-state", "3\n")
    test.row("10: chip-state: passkey-tpm's answer, the count as it was")


def styles(test):
    line = served.enrolled_line(served.ServedChip(), "awe", UID, PIN)
    test.reset()
    test.passkey(line)
    test.expect("tpm", "script", ask("styles"), "ok uid=1000 secure-pin=1 styles=password,pin\n")
    test.passkey(hash_pin_line())
    test.expect("hash", "script", ask("styles"), "ok uid=1000 styles=password,pin\n")
    test.passkey()
    test.expect("none", "script", ask("styles"), "ok uid=1000 styles=password\n")
    test.passkey(served.enrolled_line(served.ServedChip(), "pk", 1003, PIN))
    test.expect("no password", "script", ask("styles", "pk"), "ok uid=1003 secure-pin=1 styles=pin\n")
    test.launched("styles", 0)
    test.row("11: styles: secure-pin=1 before styles= for a Secure PIN only")


def enrolled(test):
    line = served.enrolled_line(served.ServedChip(), "awe", UID, PIN)
    listed = "ok uid=1000 pin=%d fido2=0 key-pin=1 key-touch=1 methods=7\n"
    test.reset()
    test.passkey()
    test.expect("none", "script", ask("enrolled"), listed % 0)
    test.passkey(hash_pin_line())
    test.expect("hash", "script", ask("enrolled"), listed % 1)
    test.passkey(line)
    test.expect("tpm", "script", ask("enrolled"), listed % 3)
    test.passkey(line, hash_pin_line())
    test.expect("both", "script", ask("enrolled"), listed % 1)
    test.launched("enrolled", 0)
    test.row("12: enrolled: pin=0, 1 for a hash, 3 for a Secure PIN")


def method_off(test):
    test.passkey(served.enrolled_line(served.ServedChip(), "awe", UID, PIN))
    test.reset()
    test.expect("set-methods", "script", "set-methods\nawe\n%s\npassword,fido2\n" % PASSWORD, OK)
    test.tries("2\n")
    test.behave("echo 'ok uid=1000'")
    test.expect("auth", "script", auth(), fail("style-off"))
    test.counted("style-off", "2\n")
    test.launched("style-off", 0)
    test.row("13: a Secure PIN turned off by the sign-in methods: style-off, nothing asked")


def enroll_pin(test):
    line = served.enrolled_line(served.ServedChip(), "awe", UID, PIN)
    test.reset()
    kept = HEADER + FIDO_LINE + "\n" + COMMENT + "\n"
    test.passkey(hash_pin_line(), FIDO_LINE, line, RECOVERY_LINE, COMMENT)
    test.tries("3\n")

    # The process ends right after the first change of the file: all of it must be in that one.
    test.die_after_rename(True)
    output, code = test.run("none", "enroll-pin\nawe\n%s\n%s\n" % (PASSWORD, HASH_PIN))
    test.die_after_rename(False)
    written = test.read("passkey")
    test.check("died: %r status %d" % (output, code), output == "" and code == 9)
    test.check("one write %r" % written,
               written.startswith(kept) and written[len(kept):].startswith("awe:1000:pin:$6$") and
               written[len(kept):].count("\n") == 1)

    test.passkey(hash_pin_line(), FIDO_LINE, line, RECOVERY_LINE, COMMENT)
    test.expect("enroll-pin", "none", "enroll-pin\nawe\n%s\n%s\n" % (PASSWORD, HASH_PIN), OK)
    written = test.read("passkey")
    test.check("file %r" % written,
               written.startswith(kept) and written[len(kept):].startswith("awe:1000:pin:$6$") and
               written[len(kept):].count("\n") == 1)
    test.counted("enroll-pin", "0\n")
    test.expect("new PIN", "none", auth(secret=HASH_PIN), OK)
    test.row("14: enroll-pin drops the pin, tpm and recovery lines and adds one pin line, in one write")


def remove_pin(test):
    line = served.enrolled_line(served.ServedChip(), "awe", UID, PIN)
    test.reset()
    kept = HEADER + RECOVERY_LINE + "\n" + COMMENT + "\n"
    test.passkey(hash_pin_line(), line, RECOVERY_LINE, COMMENT)
    test.tries("3\n")
    test.die_after_rename(True)
    output, code = test.run("none", "remove-pin\nawe\n%s\n" % PASSWORD)
    test.die_after_rename(False)
    test.check("died: %r status %d" % (output, code), output == "" and code == 9)
    test.check("one write %r" % test.read("passkey"), test.read("passkey") == kept)

    test.passkey(hash_pin_line(), line, RECOVERY_LINE, COMMENT)
    test.expect("remove-pin", "none", "remove-pin\nawe\n%s\n" % PASSWORD, OK)
    test.check("file %r" % test.read("passkey"), test.read("passkey") == kept)
    test.counted("remove-pin", "0\n")
    test.row("15: remove-pin drops the pin and tpm lines; the recovery line stays")


def count_broken(test):
    test.passkey(served.enrolled_line(served.ServedChip(), "awe", UID, PIN))
    test.reset()
    test.behave("echo 'ok uid=1000'")
    test.tries("x\n")
    test.expect("damaged", "script", auth(), fail("pin-off"))
    test.tries("0\n")
    os.chmod(test.path("tries/1000"), 0o400)
    test.expect("unwritable", "script", auth(), fail("pin-off"))
    os.chmod(test.path("tries/1000"), 0o600)
    test.launched("broken", 0)
    test.row("18: a count that is damaged or cannot be written: pin-off, nothing asked")


CASES = (right_pin, wrong_pin, off_after_five, not_judged, judged, no_program, both_lines, enroll_new,
         made_line, chip_state, styles, enrolled, method_off, enroll_pin, remove_pin, count_broken)


def main():
    test = Test(sys.argv[1])
    for case in CASES:
        case(test)
    for report in glob.glob(os.path.join(test.directory, "sanitizer.[0-9]*")):
        with open(report) as file:
            test.problems.append("%s: %s" % (report, file.read()[:2000]))
    test.row("no report of the sanitizers")
    if test.failed:
        print("passkey-secure-pin-host-test: %d failed" % test.failed)
        return 1
    print("passkey-secure-pin-host-test: all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
