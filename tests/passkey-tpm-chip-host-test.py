# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""The sign-in, enrolment and chip-state cases of passkey-tpm's helper, run by
tests/passkey-tpm-chip-host-test.sh with the program of
tests/passkey-tpm-chip-host-test.c and a socket's path.

Every case serves a new false chip (tests/passkey-tpm-chip.py) holding the key
of an account's line, runs the program and compares the records it printed,
the commands the chip saw, its count of wrong tries and what it still held
when the claim ended.
"""

import base64
import errno
import importlib.util
import os
import subprocess
import sys
import threading

# The served chip, whose file name is not a module's name.
_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "passkey-tpm-chip.py")
_spec = importlib.util.spec_from_file_location("passkey_tpm_chip", _path)
served = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(served)

# The record kinds and the reasons of tpm.h.
PARENT, MADE, SIGNED, STATE, FAIL, SIGNING = 1, 3, 4, 5, 6, 7
BAD_SECRET, INTERNAL, CHIP_GONE, CHIP_CHANGED = 1, 2, 3, 4
CHIP_LOCKED, CHIP_OWNED, CHIP_UNFIT, DEVICE, AGAIN = 5, 6, 7, 10, 12

# The commands of the chip.
CREATE_PRIMARY, CREATE, LOAD, SIGN = 0x131, 0x153, 0x157, 0x15d
FLUSH, START, CAPABILITY = 0x165, 0x176, 0x17a

# The commands that carry anything that comes from the line or the PIN.
SECRET_COMMANDS = (START, CREATE, LOAD, SIGN)

UID, PIN, VALUE = 1000, "1234", served.secret_value(1000, "1234")
NOT_SIGNED = [(SIGNING, 0), (FAIL, INTERNAL)]


class Run:
    def __init__(self):
        self.records = []
        self.others = []
        self.parent = None
        self.made = None
        self.flushes = []
        self.status = None


class Test:
    def __init__(self, program, path):
        self.program = program
        self.server = served.Server(path)
        self.answered = threading.Event()
        self.failed = 0
        self.problems = []
        # What broke a rule that holds in every case.
        self.every = []

    def chip(self):
        chip = served.ServedChip()
        chip.line = served.enrolled_line(chip, "alice", UID, PIN)
        return chip

    def run(self, chip, value=VALUE, milliseconds=5000, close=False, order=False, enrol=None, kind="1", line=None):
        run = Run()
        self.server.chip = chip
        self.answered.clear()
        if order:
            # A flush that the chip sees before the answer arrived is noted as False.
            chip.hooks[FLUSH] = lambda: run.flushes.append(self.answered.wait(2.0))
        if enrol is None:
            arguments = [self.program, kind, value.hex(), line or chip.line, str(milliseconds)]
        else:
            arguments = [self.program, "2", value.hex(), "-", str(milliseconds), enrol]
        if close:
            arguments.append("close")
        process = subprocess.Popen(arguments, stdout=subprocess.PIPE, text=True)
        for text in process.stdout:
            words = text.split()
            if words[0] == "record":
                run.records.append((int(words[1]), int(words[2])))
                # A chip-state's parent record is its last; an enrolment's is not.
                last = (MADE, SIGNED, FAIL, PARENT) if kind == "3" else (MADE, SIGNED, FAIL)
                if int(words[1]) in last:
                    self.answered.set()
            elif words[0] == "parent":
                run.parent = bytes.fromhex(words[1])
                # A chip-state's cases compare the digest with their other lines.
                if kind == "3":
                    run.others.append(text.strip())
            elif words[0] == "made":
                run.made = (bytes.fromhex(words[1]), bytes.fromhex(words[2]))
            else:
                run.others.append(text.strip())
        run.status = process.wait(timeout=30)
        if not self.server.settle(chip, chip.claims):
            run.others.append("claim not released")
        return run

    def expect(self, label, chip, run, records, left=0, others=None, never=(), answered=True):
        """Notes what of a run is not as expected; left None is not looked at."""
        if others is None:
            others = ["good"] if (SIGNED, 0) in records or (MADE, 0) in records else []
        if run.records != records:
            self.problems.append("%s: records %r" % (label, run.records))
        if run.others != others or run.status != 0:
            self.problems.append("%s: output %r status %r" % (label, run.others, run.status))
        if records:
            answers = [r for r in run.records if r[0] in (MADE, SIGNED, FAIL)]
            if len(answers) != (1 if answered else 0) or (answered and run.records[-1:] != answers):
                self.problems.append("%s: not one answer at the end" % label)
                self.every.append(self.problems[-1])
        if left is not None and chip.left != [left]:
            self.problems.append("%s: left %r" % (label, chip.left))
            self.every.append(self.problems[-1])
        for code in never:
            if code in chip.codes:
                self.problems.append("%s: command 0x%x was sent" % (label, code))
        if self.server.errors:
            self.problems.append("%s: server %r" % (label, self.server.errors))
            del self.server.errors[:]

    def check(self, label, good):
        if not good:
            self.problems.append(label)

    def row(self, title):
        if self.problems:
            self.failed += 1
            print("FAIL: %s" % title)
            for problem in self.problems:
                print("      %s" % problem)
        else:
            print("ok: %s" % title)
        sys.stdout.flush()
        self.problems = []


def right_value(test):
    chip = test.chip()
    run = test.run(chip, order=True)
    test.expect("right", chip, run, [(SIGNING, 0), (SIGNED, 0)])
    test.check("tries %d" % chip.tries, chip.tries == 0)
    test.check("flushes after the answer %r" % run.flushes, run.flushes == [True, True])

    # One try left before the reserve.
    chip = test.chip()
    chip.tries = 23
    run = test.run(chip)
    test.expect("one left", chip, run, [(SIGNING, 0), (SIGNED, 0)])
    test.row("right value: SIGNING, SIGNED, the signature holds, the count unchanged, answered before unloading")


def wrong_value(test):
    chip = test.chip()
    run = test.run(chip, value=served.secret_value(UID, "0000"))
    test.expect("wrong", chip, run, [(SIGNING, 0), (FAIL, BAD_SECRET)])
    test.check("tries %d" % chip.tries, chip.tries == 1)
    test.row("wrong value: SIGNING, FAIL bad-secret, the count one more")


def locked(test):
    for tries in (24, 32, 40):
        chip = test.chip()
        chip.tries = tries
        run = test.run(chip)
        test.expect("tries %d" % tries, chip, run, [(FAIL, CHIP_LOCKED)])
        test.check("codes %r" % chip.codes, chip.codes == [CAPABILITY, CAPABILITY])
    test.row("no try left: FAIL chip-locked, only GetCapability")


def changed(test):
    chip = test.chip()
    chip.make_parent_key(False)
    run = test.run(chip, order=True)
    test.expect("changed", chip, run, [(FAIL, CHIP_CHANGED)], never=SECRET_COMMANDS)
    test.check("flushes after the answer %r" % run.flushes, run.flushes == [True])
    test.row("another parent: FAIL chip-changed, no session, Load or Sign")


def owned(test):
    for mode in ("owned-auth", "hierarchy"):
        chip = test.chip()
        chip.mode = mode
        run = test.run(chip)
        test.expect(mode, chip, run, [(FAIL, CHIP_OWNED)], never=SECRET_COMMANDS)
    test.row("the owner locked: FAIL chip-owned, no session, Load or Sign")


def gone(test):
    chip = test.chip()
    chip.blobs.clear()
    run = test.run(chip)
    test.expect("integrity", chip, run, [(FAIL, CHIP_GONE)], never=(SIGN,))
    chip = test.chip()
    chip.mode = "binding"
    run = test.run(chip)
    test.expect("binding", chip, run, [(FAIL, CHIP_GONE)], never=(SIGN,))
    test.row("a key that does not open: FAIL chip-gone, no Sign")


def broken(test):
    for mode in ("cap-error", "cap-short", "cap-other", "cap-capability", "cap-extra", "cap-tag",
                 "cut", "bad-public"):
        chip = test.chip()
        chip.mode = mode
        run = test.run(chip)
        test.expect(mode, chip, run, [(FAIL, DEVICE)], never=(SIGN,))

    # A Load whose answer does not check leaves the key until the claim ends.
    chip = test.chip()
    chip.hooks[LOAD] = lambda: setattr(chip, "mode", "hmac-bit")
    run = test.run(chip)
    test.expect("load hmac", chip, run, [(FAIL, DEVICE)], left=1, never=(SIGN,))
    test.row("broken GetCapability, CreatePrimary or Load answer: FAIL device, no Sign")


def again(test):
    for code, number in ((CAPABILITY, errno.EAGAIN), (CREATE_PRIMARY, errno.ESTALE),
                         (START, errno.EAGAIN), (LOAD, errno.ESTALE)):
        chip = test.chip()
        chip.errnos[code] = [number]
        run = test.run(chip)
        test.expect("0x%x %d" % (code, number), chip, run, [(FAIL, AGAIN)], never=(SIGN,))
    test.row("EAGAIN or ESTALE before Sign: FAIL again")


def no_time(test):
    chip = test.chip()
    run = test.run(chip, milliseconds=300)
    test.expect("short", chip, run, [(FAIL, DEVICE)], never=(SIGN,))
    test.check("codes %r" % chip.codes, LOAD in chip.codes)
    test.row("less than the spare time at Sign: FAIL device, no SIGNING, no Sign")


def after_sign(test):
    modes = ("hmac-bit", "lockout", "failure")
    for mode in modes:
        chip = test.chip()
        chip.hooks[SIGN] = lambda chip=chip, mode=mode: setattr(chip, "mode", mode)
        run = test.run(chip)
        test.expect(mode, chip, run, NOT_SIGNED)
    chip = test.chip()
    chip.hooks[SIGN] = lambda: setattr(chip, "tries", chip.max_tries)
    run = test.run(chip)
    test.expect("lockout count", chip, run, NOT_SIGNED)
    for number in (errno.EIO, errno.EAGAIN, errno.ESTALE):
        chip = test.chip()
        chip.errnos[SIGN] = [number]
        run = test.run(chip)
        test.expect("errno %d" % number, chip, run, NOT_SIGNED)

    # A chip that does not answer keeps what was loaded until the claim ends.
    chip = test.chip()
    chip.silent.add(SIGN)
    run = test.run(chip, milliseconds=1500)
    test.expect("silent", chip, run, NOT_SIGNED, left=None)
    test.row("Sign with a bad HMAC, no answer, an errno or a lockout: SIGNING, FAIL internal")


def silent_before(test):
    for code, left in ((CAPABILITY, 0), (CREATE_PRIMARY, 0), (LOAD, None)):
        chip = test.chip()
        chip.silent.add(code)
        run = test.run(chip, milliseconds=1000)
        test.expect("silent 0x%x" % code, chip, run, [(FAIL, DEVICE)], left=left, never=(SIGN,))
    chip = test.chip()
    chip.errnos[CREATE_PRIMARY] = [errno.EIO]
    run = test.run(chip)
    test.expect("EIO", chip, run, [(FAIL, DEVICE)], never=(SIGN,))
    test.row("no answer before Sign: FAIL device")


def closed_pipe(test):
    chip = test.chip()
    run = test.run(chip, close=True)
    test.expect("closed", chip, run, [], never=(SIGN,))
    test.check("codes %r" % chip.codes, LOAD in chip.codes)
    test.check("tries %d" % chip.tries, chip.tries == 0)
    test.row("the reading end closed before SIGNING: no record, no Sign, nothing left")


def enrolled(test):
    chip = test.chip()
    run = test.run(chip, order=True, enrol="go")
    test.expect("enrol", chip, run, [(PARENT, 0), (MADE, 0)])
    test.check("parent %r" % run.parent, run.parent == chip.query("name")[2:])
    test.check("tries %d" % chip.tries, chip.tries == 0)
    test.check("flushes after the answer %r" % run.flushes, run.flushes == [True, True])
    codes = [CAPABILITY, CAPABILITY, CREATE_PRIMARY, START, CREATE, LOAD, SIGN, FLUSH, FLUSH]
    test.check("codes %r" % chip.codes, chip.codes == codes)

    # The two parts are those of the chip's new key, opened by the value given.
    public, private = run.made if run.made else (b"", b"")
    made = chip.blobs.get(private[2:])
    test.check("made key not the chip's", made is not None)
    if made is not None:
        test.check("made key's value", made[1] == VALUE)
        test.check("made key's public part", public[2:] == made[2])
        test.check("sizes", served.fake.sized(private[2:]) == private and served.fake.sized(public[2:]) == public)
    test.row("enrolment: PARENT, then on the go MADE with a key of the value, signed, answered before unloading")


def enrol_waits(test):
    for word in ("stop", "other", "junk", "cut"):
        chip = test.chip()
        run = test.run(chip, enrol=word)
        test.expect(word, chip, run, [(PARENT, 0)], never=(START, CREATE, LOAD, SIGN), answered=False)
    chip = test.chip()
    run = test.run(chip, enrol="close")
    test.expect("closed", chip, run, [], never=(START, CREATE, LOAD, SIGN))
    test.row("enrolment without the go: no further record, no session, Create or Sign, nothing left")


def enrol_refused(test):
    chip = test.chip()
    chip.interval = 0
    run = test.run(chip, enrol="go")
    test.expect("interval 0", chip, run, [(FAIL, CHIP_UNFIT)])
    test.check("codes %r" % chip.codes, chip.codes == [CAPABILITY, CAPABILITY])
    chip = test.chip()
    chip.tries = 24
    run = test.run(chip, enrol="go")
    test.expect("no try left", chip, run, [(FAIL, CHIP_LOCKED)])
    test.check("codes %r" % chip.codes, chip.codes == [CAPABILITY, CAPABILITY])
    chip = test.chip()
    chip.mode = "owned-auth"
    run = test.run(chip, enrol="go")
    test.expect("owned", chip, run, [(FAIL, CHIP_OWNED)], never=(START, CREATE))
    chip = test.chip()
    chip.mode = "unfit"
    run = test.run(chip, enrol="go")
    test.expect("unfit", chip, run, [(PARENT, 0), (FAIL, CHIP_UNFIT)], never=(LOAD, SIGN))
    test.row("enrolment refused: a weak or full count, an owner locked, a chip that cannot make the key")


def enrol_broken(test):
    chip = test.chip()
    chip.mode = "public-bad"
    run = test.run(chip, enrol="go")
    test.expect("public", chip, run, [(PARENT, 0), (FAIL, DEVICE)], never=(LOAD, SIGN))
    for code, left in ((CREATE, 0), (LOAD, 1), (SIGN, 0)):
        chip = test.chip()
        chip.hooks[code] = lambda chip=chip: setattr(chip, "mode", "hmac-bit")
        run = test.run(chip, enrol="go")
        test.expect("hmac 0x%x" % code, chip, run, [(PARENT, 0), (FAIL, DEVICE)], left=left)
    chip = test.chip()
    chip.errnos[SIGN] = [errno.EIO]
    run = test.run(chip, enrol="go")
    test.expect("Sign EIO", chip, run, [(PARENT, 0), (FAIL, DEVICE)])
    for code in (CREATE, LOAD):
        chip = test.chip()
        chip.errnos[code] = [errno.EAGAIN]
        run = test.run(chip, enrol="go")
        test.expect("EAGAIN 0x%x" % code, chip, run, [(PARENT, 0), (FAIL, AGAIN)])
    test.row("enrolment with a broken answer: FAIL device, or again after EAGAIN")


# chip-state: the job has no value from a PIN, and a line only when a parent key is to be made.

# The chip's count and settings as the new false chip has them: no wrong try, at
# most 32, one forgotten in 7200 s, the owner's authorization not set, the
# lockout's set, the owner's keys enabled.
NUMBERS = "state 0 32 7200 0 1 1"

# The commands that a chip-state may send.
STATE_COMMANDS = {CAPABILITY, CREATE_PRIMARY, FLUSH}


def line_parent(line):
    """The parent's digest of an account's line, in hex."""
    text = line.split(":")[5]
    return base64.urlsafe_b64decode(text + "=" * (-len(text) % 4)).hex()


def parent_of(chip):
    """The digest of the chip's own parent key, in hex."""
    return chip.query("name")[2:].hex()


def state_run(test, label, chip, records, others, line=True, tries=0, **arguments):
    """Runs a chip-state job and notes what is not as expected."""
    run = test.run(chip, value=bytes(32), kind="3", line=None if line else "-", **arguments)
    test.check("%s: records %r" % (label, run.records), run.records == records)
    test.check("%s: output %r status %r" % (label, run.others, run.status),
               run.others == others and run.status == 0)
    test.check("%s: tries %d" % (label, chip.tries), chip.tries == tries)
    test.check("%s: codes %r" % (label, chip.codes), set(chip.codes) <= STATE_COMMANDS)
    test.check("%s: left %r" % (label, chip.left), chip.left == [0])
    if test.server.errors:
        test.problems.append("%s: server %r" % (label, test.server.errors))
        del test.server.errors[:]
    return run


def state_numbers(test):
    chip = test.chip()
    state_run(test, "no line", chip, [(STATE, 0)], [NUMBERS], line=False)
    test.check("codes %r" % chip.codes, chip.codes == [CAPABILITY, CAPABILITY])
    test.row("chip-state without a line: STATE only, no parent key is made")


def state_parent(test):
    chip = test.chip()
    run = state_run(test, "line", chip, [(STATE, 0), (PARENT, 0)],
                    [NUMBERS, "parent " + line_parent(chip.line)], order=True)
    test.check("codes %r" % chip.codes, chip.codes == [CAPABILITY, CAPABILITY, CREATE_PRIMARY, FLUSH])
    test.check("flushes after the answer %r" % run.flushes, run.flushes == [True])

    chip = test.chip()
    chip.make_parent_key(False)
    test.check("the parents are the same", parent_of(chip) != line_parent(chip.line))
    state_run(test, "another chip", chip, [(STATE, 0), (PARENT, 0)], [NUMBERS, "parent " + parent_of(chip)])

    # The owner's mark and a count at zedBSD's limit stop nothing: a parent key costs no try.
    chip = test.chip()
    chip.permanent = 0x405
    chip.tries = 24
    state_run(test, "marked and locked", chip, [(STATE, 0), (PARENT, 0)],
              ["state 24 32 7200 1 1 1", "parent " + line_parent(chip.line)], tries=24)
    test.row("chip-state with a line: STATE, then PARENT with the chip's digest, answered before unloading")


def state_failures(test):
    chip = test.chip()
    chip.mode = "owned-auth"
    state_run(test, "owned", chip, [(STATE, 0), (FAIL, CHIP_OWNED)], [NUMBERS])

    chip = test.chip()
    chip.mode = "cap-error"
    state_run(test, "no numbers", chip, [(FAIL, DEVICE)], [])
    test.check("codes %r" % chip.codes, chip.codes == [CAPABILITY])

    chip = test.chip()
    chip.errnos[CAPABILITY] = [errno.EAGAIN]
    state_run(test, "sleep", chip, [(FAIL, AGAIN)], [])

    chip = test.chip()
    chip.silent.add(CREATE_PRIMARY)
    state_run(test, "silent", chip, [(STATE, 0), (FAIL, DEVICE)], [NUMBERS], milliseconds=1000)
    test.row("chip-state failures: the reason's FAIL, after STATE when the numbers were read")


def main():
    test = Test(sys.argv[1], sys.argv[2])
    for case in (right_value, wrong_value, locked, changed, owned, gone, broken, again, no_time,
                 after_sign, silent_before, closed_pipe, enrolled, enrol_waits, enrol_refused, enrol_broken):
        case(test)
    for case in (state_numbers, state_parent, state_failures):
        case(test)
    test.problems = test.every
    test.row("every case: one MADE, SIGNED or FAIL, last; nothing left loaded but by a silent chip or an unread handle")
    if test.failed:
        print("passkey-tpm-chip-host-test: %d failed" % test.failed)
        return 1
    print("passkey-tpm-chip-host-test: all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
