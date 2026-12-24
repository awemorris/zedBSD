#!/usr/bin/python3
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#

"""Compares random derivations with those of the host's python3-bcrypt.

usage: compare-random.py DERIVE [COUNT [SEED]]

DERIVE is the program built from derive.c.  python3-bcrypt is used only as
a library (its function kdf); its lengths stop at 512.
"""

import random
import subprocess
import sys

import bcrypt


def main(arguments):
    program = arguments[0]
    count = int(arguments[1]) if len(arguments) > 1 else 500
    seed = int(arguments[2]) if len(arguments) > 2 else 1
    chooser = random.Random(seed)
    cases = []
    for number in range(count):
        passphrase = chooser.randbytes(chooser.randint(1, 200))
        salt = chooser.randbytes(chooser.randint(1, 200))
        rounds = chooser.randint(1, 3)
        length = chooser.randint(1, 512)
        # A few with the longest salt and with long passphrases.
        if number % 100 == 0:
            salt = chooser.randbytes(1024)
        if number % 100 == 1:
            passphrase = chooser.randbytes(1024)
        cases.append((passphrase, salt, rounds, length))

    requests = "".join("%s %s %d %d\n" % (p.hex(), s.hex(), r, n) for p, s, r, n in cases)
    answers = subprocess.run([program], input=requests, capture_output=True, text=True,
                             timeout=900, check=True).stdout.split("\n")[:-1]
    if len(answers) != count:
        print("compare-random: %d answers for %d requests" % (len(answers), count))
        return 1

    differing = 0
    for number, ((passphrase, salt, rounds, length), answer) in enumerate(zip(cases, answers)):
        wanted = bcrypt.kdf(passphrase, salt, length, rounds, ignore_few_rounds=True).hex()
        if answer != wanted:
            print("DIFFERS case %d (rounds %d, length %d)" % (number, rounds, length))
            differing += 1
    print("compare-random: %d cases, seed %d, %d differing" % (count, seed, differing))
    return 1 if differing else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
