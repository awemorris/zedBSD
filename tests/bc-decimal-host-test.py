# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Compares random calculations of the decimal numbers of bc with the answers
# of the host's bc.  Run by tests/bc-decimal-host-test.sh.

import os
import random
import subprocess
import sys

program = sys.argv[1]
rng = random.Random(4)


def number():
    """A random number of up to 40 digits, a point in it at times."""
    digits = rng.randint(1, 40)
    text = "".join(rng.choice("0123456789") for _ in range(digits))
    if rng.random() < 0.5:
        point = rng.randint(0, digits)
        text = text[:point] + "." + text[point:]
    if rng.random() < 0.3:
        text = "-" + text
    return text


cases = []
for _ in range(300):
    operator = rng.choice("+-*/%")
    base = rng.choice([2, 8, 16, 100])
    scale = rng.randint(0, 20)
    left = number()
    right = number()
    # A division by zero is left to the cases worked out by hand.
    if operator in "/%" and set(right) <= set("-.0"):
        right = "7"
    cases.append((operator, str(scale), str(base), left, right))

environment = dict(os.environ, BC_LINE_LENGTH="0")
failed = 0
for operator, scale, base, left, right in cases:
    script = "scale=%s\nobase=%s\n(%s) %s (%s)\nquit\n" % (scale, base, left, operator, right)
    wanted = subprocess.run(["bc", "-q"], input=script, capture_output=True,
                            text=True, env=environment).stdout.rstrip("\n")
    got = subprocess.run([program, "-e", operator, scale, base, left, right],
                         capture_output=True, text=True).stdout.rstrip("\n")
    if wanted != got:
        failed += 1
        print("DIFF %s %s %s, scale %s, obase %s: bc [%s] got [%s]"
              % (left, operator, right, scale, base, wanted, got))

if failed:
    print("bc-decimal: FAIL (%d of %d differ from bc)" % (failed, len(cases)))
    sys.exit(1)
print("bc-decimal: %d calculations match bc" % len(cases))
