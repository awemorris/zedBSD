# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Signing in, chip-state and make-line with /usr/libexec/passkey-tpm, the
whole program, run by tests/passkey-tpm-host-test.sh with the program and its
test directory.

Every case serves a false chip (tests/passkey-tpm-chip.py) holding the key of
an account's line on the socket "chip" of the directory, writes the accounts
and /etc/passkey there, gives the program a request on its standard input and
compares its one line of answer, its exit status, the time it took, the chip's
claims and what the chip still held when each claim ended.  Every make-line
must also leave the two files as they were.  The expected answers are those of
the description of the request.
"""

import errno
import glob
import importlib.util
import os
import re
import socket
import struct
import subprocess
import sys
import time

# The served chip, whose file name is not a module's name.
_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "passkey-tpm-chip.py")
_spec = importlib.util.spec_from_file_location("passkey_tpm_chip", _path)
served = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(served)

# The commands of the chip that a program of this kind may send.
CREATE_PRIMARY, CREATE, LOAD, SIGN = 0x131, 0x153, 0x157, 0x15d
FLUSH, START, CAPABILITY = 0x165, 0x176, 0x17a
ALLOWED = {CREATE_PRIMARY, CREATE, LOAD, SIGN, FLUSH, START, CAPABILITY}

UID, PIN, WRONG = 1000, "123456", "000000"
HEADER = "# zedBSD passkey 1\n"

# The accounts: a person's, a locked one, an expired one, a system's, and the helper's.
ACCOUNTS = ("awe 1000 $6$salt$hash -1\n"
            "locked 1001 !$6$salt$hash -1\n"
            "expired 1002 $6$salt$hash 1\n"
            "system 999 $6$salt$hash -1\n"
            "_passkey 71 - -1\n")


class Test:
    def __init__(self, program, directory):
        self.program = program
        self.directory = directory
        self.server = served.Server(os.path.join(directory, "chip"))
        self.chips = []
        self.failed = 0
        self.problems = []
        self.write("accounts", ACCOUNTS)

    def write(self, name, text, mode=0o600):
        path = os.path.join(self.directory, name)
        if os.path.exists(path):
            os.chmod(path, 0o600)
        with open(path, "w") as file:
            file.write(text)
        os.chmod(path, mode)

    def passkey(self, *lines, mode=0o600):
        self.write("passkey", HEADER + "".join(line + "\n" for line in lines), mode)

    def chip(self):
        """A new chip holding the key of awe's line, which is in /etc/passkey."""
        chip = served.ServedChip()
        chip.line = served.enrolled_line(chip, "awe", UID, PIN)
        self.server.chip = chip
        self.chips.append(chip)
        self.passkey(chip.line)
        return chip

    def files(self):
        """The two files as they are: mode, time, inode and, where the test may read it, text."""
        found = []
        for name in ("accounts", "passkey"):
            path = os.path.join(self.directory, name)
            status = os.stat(path)
            text = None
            if status.st_mode & 0o400:
                with open(path, "rb") as file:
                    text = file.read()
            found.append((status.st_mode, status.st_mtime_ns, status.st_ino, text))
        return found

    def run(self, request):
        before = self.files()
        started = time.monotonic()
        process = subprocess.run([self.program], input=request.encode("ascii"), stdout=subprocess.PIPE,
                                 timeout=45)
        seconds = time.monotonic() - started
        if request.startswith("make-line\n"):
            self.check("make-line changed a file", self.files() == before)
        return process.stdout.decode("ascii", "replace"), process.returncode, seconds

    def check(self, label, good):
        if not good:
            self.problems.append(label)

    def expect(self, label, chip, request, answer, status=1, claims=None, left=True,
               least=0.0, most=30.0):
        """Runs a request and notes what is not as expected; left False is not looked at."""
        output, code, seconds = self.run(request)
        self.check("%s: answer %r status %d" % (label, output, code), output == answer and code == status)
        self.check("%s: took %.2f s" % (label, seconds), least <= seconds <= most)
        if not self.server.settle(chip, chip.claims, 8.0):
            self.problems.append("%s: claim not released" % label)
        if claims is not None:
            self.check("%s: claims %d" % (label, chip.claims), chip.claims == claims)
        if left:
            self.check("%s: left %r" % (label, chip.left), chip.left == [0] * chip.claims)
        if self.server.errors:
            self.problems.append("%s: server %r" % (label, self.server.errors))
            del self.server.errors[:]

    def row(self, title):
        for chip in self.chips:
            if not set(chip.codes) <= ALLOWED:
                self.problems.append("commands %r" % [hex(c) for c in chip.codes])
        self.chips = []
        if self.problems:
            self.failed += 1
            print("FAIL: %s" % title)
            for problem in self.problems:
                print("      %s" % problem)
        else:
            print("ok: %s" % title)
        sys.stdout.flush()
        self.problems = []


def auth(name="awe", kind="pin", secret=PIN):
    return "auth\n%s\n%s\n%s\n" % (name, kind, secret)


OK = "ok uid=%d\n" % UID


def fail(word):
    return "fail %s\n" % word


def right_pin(test):
    chip = test.chip()
    test.expect("first", chip, auth(), OK, status=0, claims=1)
    first = chip.plain
    test.expect("second", chip, auth(), OK, status=0, claims=2)
    test.check("tries %d" % chip.tries, chip.tries == 0)
    test.check("the same challenge twice", first != b"" and chip.plain != first)
    test.row("1: the right PIN: ok uid=1000, the challenge new each time")


def wrong_pin(test):
    chip = test.chip()
    test.expect("wrong", chip, auth(secret=WRONG), fail("bad-secret"), claims=1)
    test.check("tries %d" % chip.tries, chip.tries == 1)
    test.row("2: a wrong PIN: bad-secret, the chip's count one more")


def bad_request(test):
    chip = test.chip()
    requests = (auth(secret="123"), auth(secret="1234567"), auth(secret="12a4"), auth(secret=""),
                auth()[:-1], "auth\nawe\npin\n", auth() + "more\n", "",
                "bogus\nawe\n", "styles\nawe\n", auth(kind="password", secret="secret"),
                auth(kind="fido2", secret="1234"), auth(secret="1" * 5000))
    for request in requests:
        test.expect(repr(request[:40]), chip, request, fail("bad-request"), claims=0)
    test.row("3: a PIN that is none, a broken or unknown request, another secret: bad-request, no claim")


def no_user(test):
    chip = test.chip()
    test.expect("unknown", chip, auth(name="nobody"), fail("no-such-user"), claims=0)
    test.row("4: an unknown name: no-such-user, no claim")


def locked_account(test):
    chip = test.chip()
    for name in ("locked", "expired", "system"):
        test.expect(name, chip, auth(name=name), fail("locked-account"), claims=0)
    test.row("5: an account that may not sign in: locked-account, no claim")


def bad_file(test):
    chip = test.chip()
    test.passkey(chip.line, mode=0o644)
    test.expect("readable", chip, auth(), fail("internal"), claims=0)
    test.passkey(chip.line)
    test.write("owner-other", "1")
    test.expect("owner", chip, auth(), fail("internal"), claims=0)
    test.write("owner-other", "")
    test.passkey(chip.line, mode=0o000)
    test.expect("unreadable", chip, auth(), fail("internal"), claims=0)
    test.passkey(chip.line)
    test.row("6: /etc/passkey not root's alone or not readable: internal, no claim")


def not_enrolled(test):
    chip = test.chip()
    test.passkey()
    test.expect("no line", chip, auth(), fail("not-enrolled"), claims=0)
    test.passkey(chip.line, "awe:1000:pin:$6$salt$hash")
    test.expect("a PIN line too", chip, auth(), fail("not-enrolled"), claims=0)
    test.row("7: no line of kind tpm, or a later PIN: not-enrolled, no claim")


def bad_line(test):
    chip = test.chip()
    test.passkey("awe:1000:tpm:2:o:x:y:z:20000101")
    test.expect("version", chip, auth(), fail("chip-gone"), claims=0)
    test.passkey(chip.line, chip.line)
    test.expect("two lines", chip, auth(), fail("chip-gone"), claims=0)
    test.row("8: a line that does not read: chip-gone, no claim")


def no_node(test):
    chip = test.chip()
    chip.claim_errnos = [errno.ENODEV]
    test.expect("no node", chip, auth(), fail("chip-gone"), claims=0)
    test.row("9: no node: chip-gone")


def busy(test):
    chip = test.chip()
    holder = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    holder.connect(os.path.join(test.directory, "chip"))
    test.check("the test's own claim", struct.unpack(">I", holder.recv(4))[0] == 0)
    output, code, seconds = test.run(auth())
    test.check("answer %r status %d" % (output, code), output == fail("busy") and code == 1)
    test.check("took %.2f s" % seconds, 3.0 <= seconds <= 3.5)
    holder.close()
    test.check("claim not released", test.server.settle(chip, 1, 8.0))
    test.check("claims %d" % chip.claims, chip.claims == 1)
    test.row("10: another program holds the chip: busy after 3 to 3.5 s")


def chip_refuses(test):
    chip = test.chip()
    chip.make_parent_key(False)
    test.expect("another chip", chip, auth(), fail("chip-changed"), claims=1)
    chip = test.chip()
    chip.tries = 24
    test.expect("no try left", chip, auth(), fail("chip-locked"), claims=1)
    chip = test.chip()
    chip.mode = "owned-auth"
    test.expect("owner locked", chip, auth(), fail("chip-owned"), claims=1)
    chip = test.chip()
    chip.blobs.clear()
    test.expect("key does not open", chip, auth(), fail("chip-gone"), claims=1)
    test.row("11: another chip, no try left, the owner locked, the key not opening: each its word")


def silent_before(test):
    for code in (CAPABILITY, CREATE_PRIMARY, LOAD):
        chip = test.chip()
        chip.silent.add(code)
        test.expect("silent 0x%x" % code, chip, auth(), fail("device"), claims=1, left=False, most=8.0)
    test.row("12: no answer before Sign: device within 8 s")


def silent_sign(test):
    chip = test.chip()
    chip.silent.add(SIGN)
    test.expect("silent Sign", chip, auth(), fail("internal"), claims=1, left=False, most=8.0)
    test.row("13: no answer to Sign: internal within 8 s")


def once_more(test):
    for code, number in ((CAPABILITY, errno.EAGAIN), (CREATE_PRIMARY, errno.ESTALE),
                         (START, errno.EAGAIN), (LOAD, errno.ESTALE)):
        chip = test.chip()
        chip.errnos[code] = [number]
        test.expect("0x%x %d" % (code, number), chip, auth(), OK, status=0, claims=2)
        test.check("tries %d" % chip.tries, chip.tries == 0)
    test.row("14: EAGAIN or ESTALE once before Sign: a new claim, ok")


def twice(test):
    for numbers in ((errno.EAGAIN, errno.EAGAIN), (errno.ESTALE, errno.EAGAIN)):
        chip = test.chip()
        chip.errnos[CREATE_PRIMARY] = list(numbers)
        test.expect("%d %d" % numbers, chip, auth(), fail("device"), claims=2)
    test.row("15: the same twice: device")


def claim_again(test):
    chip = test.chip()
    chip.claim_errnos = [errno.EAGAIN]
    test.expect("claim EAGAIN", chip, auth(), OK, status=0, claims=1)
    test.row("16: the claim answers EAGAIN once: ok")


def replayed(test):
    chip = test.chip()
    test.expect("before", chip, auth(), OK, status=0, claims=1)
    chip.replay = True
    test.expect("replay", chip, auth(), fail("internal"), claims=2)
    test.row("17: a signature of an earlier challenge: internal")


def not_root(test):
    chip = test.chip()
    test.write("not-root", "1")
    test.expect("not root", chip, auth(), "", status=2, claims=0)
    test.write("not-root", "")
    test.row("18: not root: no answer, status 2")


def use_up(test):
    chip = test.chip()
    for attempt in range(1, 25):
        test.expect("try %d" % attempt, chip, auth(secret=WRONG), fail("bad-secret"), claims=attempt)
    test.expect("try 25", chip, auth(secret=WRONG), fail("chip-locked"), claims=25)
    test.check("tries %d" % chip.tries, chip.tries == 24)
    test.row("19: 24 wrong PINs, then chip-locked, the count still 24")


def make_line(name="awe", uid="1000", secret=PIN):
    return "make-line\n%s\n%s\n%s\n" % (name, uid, secret)


def made(test, chip, request, uid, claims):
    """Runs a make-line that should work and gives its line, or None."""
    days = {time.strftime("%Y-%m-%d")}
    output, code, seconds = test.run(request)
    days.add(time.strftime("%Y-%m-%d"))
    pattern = r"ok line=(awe:%s:tpm:1:o:([A-Za-z0-9_-]{43}):[A-Za-z0-9_-]+:[A-Za-z0-9_-]+:(\d{4}-\d\d-\d\d))\n\Z" % uid
    match = re.match(pattern, output)
    test.check("answer %r status %d" % (output[:80], code), match is not None and code == 0)
    test.check("took %.2f s" % seconds, seconds <= 8.0)
    test.check("claim not released", test.server.settle(chip, chip.claims, 8.0))
    test.check("claims %d" % chip.claims, chip.claims == claims)
    test.check("left %r" % chip.left, chip.left == [0] * chip.claims)
    if test.server.errors:
        test.problems.append("server %r" % test.server.errors)
        del test.server.errors[:]
    if match is None:
        return None
    test.check("parent digest", match.group(2) == served._base64url(chip.query("name")[2:]))
    test.check("date %s" % match.group(3), match.group(3) in days)
    test.check("tries %d" % chip.tries, chip.tries == 0)
    return match.group(1)


def line_made(test):
    # An account that this system does not have, beside another machine's line.
    chip = test.chip()
    other = served.enrolled_line(served.ServedChip(), "bob", 1001, PIN)
    test.write("accounts", ACCOUNTS.replace("awe 1000 $6$salt$hash -1\n", ""))
    test.passkey(other)
    line = made(test, chip, make_line(), "1000", 1)
    test.check("Create not sent", CREATE in chip.codes)
    test.write("accounts", ACCOUNTS)

    # Placed in the file, the line signs the account in.
    if line is not None:
        test.passkey(line)
        test.expect("sign in", chip, auth(), OK, status=0, claims=2)

    # The files are not looked at, so their mode does not matter.
    chip = test.chip()
    test.passkey(chip.line, mode=0o000)
    made(test, chip, make_line(), "1000", 1)
    test.passkey(chip.line)

    # The largest user ID.
    chip = test.chip()
    made(test, chip, make_line(uid="4294967294"), "4294967294", 1)
    test.row("make 1: the line of an account that is not here; placed in the file it signs in")


def line_bad_name(test):
    chip = test.chip()
    for name in ("aw:e", "a we", ":awe", "awe "):
        test.expect(repr(name), chip, make_line(name=name), fail("bad-request"), claims=0)
    test.row("make 2: a name with ':' or a space: bad-request, no claim")


def line_bad_uid(test):
    chip = test.chip()
    for uid in ("999", "0", "01000", "+1000", "-1", "1000x", " 1000", "4294967295", "4294967296",
                "99999999999999999999", ""):
        test.expect(repr(uid), chip, make_line(uid=uid), fail("bad-request"), claims=0)
    test.row("make 3: a user ID that is none or a system's: bad-request, no claim")


def line_bad_pin(test):
    chip = test.chip()
    for secret in ("123", "1234567", "12a4", ""):
        test.expect(repr(secret), chip, make_line(secret=secret), fail("bad-request"), claims=0)
    test.row("make 4: a PIN that is none: bad-request, no claim")


def line_no_node(test):
    chip = test.chip()
    chip.claim_errnos = [errno.ENODEV]
    test.expect("no node", chip, make_line(), fail("chip-none"), claims=0)
    test.row("make 5: no node: chip-none")


def line_busy(test):
    chip = test.chip()
    holder = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    holder.connect(os.path.join(test.directory, "chip"))
    test.check("the test's own claim", struct.unpack(">I", holder.recv(4))[0] == 0)
    output, code, seconds = test.run(make_line())
    test.check("answer %r status %d" % (output, code), output == fail("busy") and code == 1)
    test.check("took %.2f s" % seconds, 6.0 <= seconds <= 6.5)
    holder.close()
    test.check("claim not released", test.server.settle(chip, 1, 8.0))
    test.check("claims %d" % chip.claims, chip.claims == 1)
    test.row("make 6: another program holds the chip: busy after 6 to 6.5 s")


def line_refused(test):
    for label, interval, tries, mode, word in (("interval 0", 0, 0, "ok", "chip-unfit"),
                                               ("no try left", 7200, 24, "ok", "chip-locked"),
                                               ("owner", 7200, 0, "owned-auth", "chip-owned"),
                                               ("unfit", 7200, 0, "unfit", "chip-unfit")):
        chip = test.chip()
        chip.interval = interval
        chip.tries = tries
        chip.mode = mode
        test.expect(label, chip, make_line(), fail(word), claims=1)
        if label in ("interval 0", "no try left"):
            test.check("%s: codes %r" % (label, chip.codes), set(chip.codes) == {CAPABILITY})
        test.check("%s: tries %d" % (label, chip.tries), chip.tries == tries)
    test.row("make 7 to 10: a weak count, none left, an owner locked, a key that cannot be made")


def line_broken(test):
    chip = test.chip()
    chip.mode = "public-bad"
    test.expect("public", chip, make_line(), fail("device"), claims=1)
    chip = test.chip()
    chip.hooks[CREATE] = lambda: setattr(chip, "mode", "hmac-bit")
    test.expect("hmac", chip, make_line(), fail("device"), claims=1)
    chip = test.chip()
    chip.silent.add(CREATE)
    test.expect("silent", chip, make_line(), fail("device"), claims=1, left=False, least=28.5, most=31.0)
    test.row("make 11: a public part of another form, a bad HMAC, no answer: device")


def line_replayed(test):
    chip = test.chip()
    made(test, chip, make_line(), "1000", 1)
    chip.replay = True
    test.expect("replay", chip, make_line(), fail("device"), claims=2)
    test.check("tries %d" % chip.tries, chip.tries == 0)
    test.row("make 12: the made key's signature does not hold: device, not counted")


def line_again(test):
    for code in (CAPABILITY, CREATE_PRIMARY, START, CREATE, LOAD, SIGN):
        chip = test.chip()
        chip.errnos[code] = [errno.EAGAIN]
        test.expect("0x%x" % code, chip, make_line(), fail("device"), claims=1)
        test.check("tries %d" % chip.tries, chip.tries == 0)
    chip = test.chip()
    chip.claim_errnos = [errno.EAGAIN]
    test.expect("claim", chip, make_line(), fail("device"), claims=0)
    test.row("make 13: EAGAIN anywhere: device, not tried again")


# chip-state: what the chip is and can do, without a PIN.  It never changes the
# chip's count and sends only GetCapability, CreatePrimary and FlushContext.

STATE_COMMANDS = {CAPABILITY, CREATE_PRIMARY, FLUSH}

# A line that does not read, of another version.
UNREAD = "awe:1000:tpm:2:o:x:y:z:20000101"


def chip_state(name="awe"):
    return "chip-state\n%s\n" % name


def facts(word="ready", key="none", owner=0, lockout=1, weak=0, tries=0, limit=32, interval=7200, uid=UID):
    return ("ok uid=%d chip=%s key=%s owner-auth=%d lockout-auth=%d weak=%d tries=%d max=%d interval=%d\n" %
            (uid, word, key, owner, lockout, weak, tries, limit, interval))


def unread(word, key):
    """An answer without the chip's numbers, which were not read."""
    return facts(word, key, lockout=0, limit=0, interval=0)


def ask(test, label, chip, answer, name="awe", **arguments):
    """Asks chip-state; the chip's count must stay and the commands be the three."""
    tries = chip.tries
    status = 0 if answer.startswith("ok ") else 1
    test.expect(label, chip, chip_state(name), answer, status=status, **arguments)
    test.check("%s: tries %d, was %d" % (label, chip.tries, tries), chip.tries == tries)
    test.check("%s: codes %r" % (label, [hex(c) for c in chip.codes]), set(chip.codes) <= STATE_COMMANDS)


def state_no_line(test):
    chip = test.chip()
    test.passkey()
    ask(test, "no line", chip, facts(), claims=1)
    test.passkey("awe:1000:pin:$6$salt$hash")
    ask(test, "a PIN line", chip, facts(), claims=2)
    test.passkey(chip.line, "awe:1000:pin:$6$salt$hash")
    ask(test, "a later PIN", chip, facts(), claims=3)
    ask(test, "a locked account", chip, facts(uid=1001), name="locked", claims=4)
    test.check("codes %r" % chip.codes, CREATE_PRIMARY not in chip.codes)
    test.row("chip-state, no line of the key: ready, key none, no parent key")


def state_match(test):
    chip = test.chip()
    ask(test, "match", chip, facts(key="match"), claims=1)
    test.check("codes %r" % chip.codes, chip.codes == [CAPABILITY, CAPABILITY, CREATE_PRIMARY, FLUSH])
    test.row("chip-state, the line's parent: key match")


def state_gone(test):
    chip = test.chip()
    chip.make_parent_key(False)
    ask(test, "another chip", chip, facts(key="gone"), claims=1)
    test.row("chip-state, another parent than the line's: key gone")


def state_unread_line(test):
    chip = test.chip()
    test.passkey(UNREAD)
    ask(test, "version", chip, facts(key="gone"), claims=1)
    test.passkey(chip.line, chip.line)
    ask(test, "two lines", chip, facts(key="gone"), claims=2)
    test.check("codes %r" % chip.codes, CREATE_PRIMARY not in chip.codes)
    test.row("chip-state, a line that does not read: key gone, no parent key")


def state_owned_mark(test):
    chip = test.chip()
    test.passkey()
    chip.permanent = 0x405
    ask(test, "owner auth set", chip, facts("owned", owner=1), claims=1)
    chip.permanent = 0x404
    chip.startup = 0x8000000d
    ask(test, "owner disabled", chip, facts("owned"), claims=2)
    test.check("codes %r" % chip.codes, CREATE_PRIMARY not in chip.codes)
    test.row("chip-state, the owner's mark and no line: owned")


def state_owned_mark_made(test):
    chip = test.chip()
    chip.permanent = 0x405
    ask(test, "owner auth set", chip, facts(key="match", owner=1), claims=1)
    chip = test.chip()
    chip.startup = 0x8000000d
    ask(test, "owner disabled", chip, facts(key="match"), claims=1)
    chip = test.chip()
    chip.permanent = 0x405
    chip.make_parent_key(False)
    ask(test, "owner auth set, another chip", chip, facts(key="gone", owner=1), claims=1)
    test.row("chip-state, the owner's mark but the parent key was made: ready")


def state_owned(test):
    for mode in ("owned-auth", "hierarchy"):
        chip = test.chip()
        chip.mode = mode
        ask(test, mode, chip, facts("owned", "unknown"), claims=1)
    test.row("chip-state, the chip refuses the parent key: owned, key unknown")


def state_locked(test):
    chip = test.chip()
    chip.tries = 24
    ask(test, "with a line", chip, facts("locked", "match", tries=24), claims=1)
    test.passkey()
    ask(test, "without a line", chip, facts("locked", tries=24), claims=2)
    chip.permanent = 0x405
    ask(test, "owned before locked", chip, facts("owned", owner=1, tries=24), claims=3)
    chip = test.chip()
    chip.tries = 23
    ask(test, "one try left", chip, facts(key="match", tries=23), claims=1)
    test.row("chip-state, no try left: locked")


def state_unfit(test):
    chip = test.chip()
    chip.interval = 30
    test.passkey()
    ask(test, "no line", chip, facts("unfit", weak=1, interval=30), claims=1)
    chip.permanent = 0x405
    ask(test, "unfit before owned", chip, facts("unfit", owner=1, weak=1, interval=30), claims=2)
    test.row("chip-state, weak settings and no line: unfit, weak=1")


def state_weak(test):
    chip = test.chip()
    chip.interval = 30
    ask(test, "match", chip, facts(key="match", weak=1, interval=30), claims=1)
    chip.tries = 24
    ask(test, "locked", chip, facts("locked", "match", weak=1, tries=24, interval=30), claims=2)
    chip.tries = 0
    test.passkey(UNREAD)
    ask(test, "a line that does not read", chip, facts(key="gone", weak=1, interval=30), claims=3)
    chip = test.chip()
    chip.interval = 30
    chip.mode = "owned-auth"
    ask(test, "owned", chip, facts("owned", "unknown", weak=1, interval=30), claims=1)
    test.row("chip-state, weak settings with a line: not unfit, weak=1")


def state_no_node(test):
    chip = test.chip()
    for label, lines, key in (("no line", (), "none"), ("a line", (chip.line,), "unknown"),
                              ("a line that does not read", (UNREAD,), "gone")):
        test.passkey(*lines)
        chip.claim_errnos = [errno.ENODEV]
        ask(test, label, chip, unread("none", key), claims=0)
    test.row("chip-state without a node: none, no numbers")


def state_no_parent_answer(test):
    chip = test.chip()
    chip.silent.add(CREATE_PRIMARY)
    ask(test, "silent", chip, facts(key="unknown"), claims=1, least=2.0, most=2.5)
    chip = test.chip()
    chip.errnos[CREATE_PRIMARY] = [errno.EIO]
    ask(test, "EIO", chip, facts(key="unknown"), claims=1, most=2.5)
    chip = test.chip()
    chip.errnos[CREATE_PRIMARY] = [errno.EAGAIN]
    ask(test, "EAGAIN", chip, facts(key="unknown"), claims=1, most=2.5)
    chip = test.chip()
    chip.mode = "bad-public"
    ask(test, "bad public part", chip, facts(key="unknown"), claims=1, most=2.5)
    test.row("chip-state, the numbers but no parent key: ready, key unknown within 2.5 s")


def state_silent(test):
    chip = test.chip()
    chip.silent.add(CAPABILITY)
    ask(test, "silent, a line", chip, unread("silent", "unknown"), claims=1, most=2.5)
    test.passkey()
    ask(test, "silent, no line", chip, unread("silent", "none"), claims=2, most=2.5)
    test.passkey(UNREAD)
    ask(test, "silent, a line that does not read", chip, unread("silent", "gone"), claims=3, most=2.5)
    for number in (errno.EIO, errno.EAGAIN, errno.ESTALE):
        chip = test.chip()
        chip.errnos[CAPABILITY] = [number]
        ask(test, "errno %d" % number, chip, unread("silent", "unknown"), claims=1)
    chip = test.chip()
    chip.mode = "cap-error"
    ask(test, "an error", chip, unread("silent", "unknown"), claims=1)
    for number in (errno.EIO, errno.EAGAIN):
        chip = test.chip()
        chip.claim_errnos = [number]
        ask(test, "claim errno %d" % number, chip, unread("silent", "unknown"), claims=0)
    test.row("chip-state without the chip's numbers: silent")


def state_busy(test):
    chip = test.chip()
    holder = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    holder.connect(os.path.join(test.directory, "chip"))
    test.check("the test's own claim", struct.unpack(">I", holder.recv(4))[0] == 0)
    output, code, seconds = test.run(chip_state())
    test.check("answer %r status %d" % (output, code), output == fail("busy") and code == 1)
    test.check("took %.2f s" % seconds, 3.0 <= seconds <= 3.5)
    holder.close()
    test.check("claim not released", test.server.settle(chip, 1, 8.0))
    test.check("claims %d" % chip.claims, chip.claims == 1)
    test.check("codes %r" % chip.codes, chip.codes == [])
    test.row("chip-state while another program holds the chip: busy after 3 to 3.5 s")


def state_no_user(test):
    chip = test.chip()
    ask(test, "unknown", chip, fail("no-such-user"), name="nobody", claims=0)
    test.row("chip-state of an unknown name: no-such-user, no claim")


def state_bad_file(test):
    chip = test.chip()
    test.passkey(chip.line, mode=0o644)
    ask(test, "readable", chip, fail("internal"), claims=0)
    test.passkey(chip.line)
    test.write("owner-other", "1")
    ask(test, "owner", chip, fail("internal"), claims=0)
    test.write("owner-other", "")
    test.passkey(chip.line, mode=0o000)
    ask(test, "unreadable", chip, fail("internal"), claims=0)
    test.passkey(chip.line)
    test.row("chip-state with /etc/passkey not root's alone or not readable: internal, no claim")


STATE_CASES = (state_no_line, state_match, state_gone, state_unread_line, state_owned_mark,
               state_owned_mark_made, state_owned, state_locked, state_unfit, state_weak, state_no_node,
               state_no_parent_answer, state_silent, state_busy, state_no_user, state_bad_file)


def main():
    test = Test(sys.argv[1], sys.argv[2])
    for case in (right_pin, wrong_pin, bad_request, no_user, locked_account, bad_file, not_enrolled,
                 bad_line, no_node, busy, chip_refuses, silent_before, silent_sign, once_more, twice,
                 claim_again, replayed, not_root, use_up, line_made, line_bad_name, line_bad_uid,
                 line_bad_pin, line_no_node, line_busy, line_refused, line_broken, line_replayed,
                 line_again):
        case(test)
    for case in STATE_CASES:
        case(test)
    for report in glob.glob(os.path.join(test.directory, "sanitizer*")):
        with open(report) as file:
            test.problems.append("%s: %s" % (report, file.read()[:2000]))
    test.row("no report of the sanitizers")
    if test.failed:
        print("passkey-tpm-host-test: %d failed" % test.failed)
        return 1
    print("passkey-tpm-host-test: all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
