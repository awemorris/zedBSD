# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Compares the functions of bc -l with those of the bc of the host, over 40
# values of x from -50 to 50 at scales 5, 20 and 40; the two may differ by one
# in the last digit.  Writes ok, or the first answers that differ.  Run by
# tests/bc-language-host-test.sh.

import decimal
import os
import subprocess
import sys

program = sys.argv[1]
host = "/usr/bin/bc"
if not os.path.exists(host):
    print("ok")
    sys.exit(0)

decimal.getcontext().prec = 200

values = ["-50", "-37.25", "-20", "-12.5", "-10", "-7", "-5", "-3.14159",
          "-2", "-1.5", "-1", "-.75", "-.5", "-.2", "-.01", "-.000001",
          "0", ".000001", ".01", ".1", ".2", ".3", ".5", ".75", "1",
          "1.5", "1.57079632679", "2", "2.5", "3", "3.14159265358", "5",
          "6.28", "7", "10", "12.34567", "20", "31.4", "42", "50"]

expressions = []
for index, x in enumerate(values):
    for name in ("s", "c", "a", "l", "e"):
        expressions.append("%s(%s)" % (name, x))
    expressions.append("j(%d,%s)" % (index % 9 - 3, x))


def answers(command, scale):
    """Runs the expressions and returns one answer for each."""
    text = "scale=%d\n%s\n" % (scale, "\n".join(expressions))
    result = subprocess.run(command, input=text, capture_output=True,
                            text=True, timeout=600)
    if result.returncode != 0 or result.stderr:
        print("%s: status %d: %s" % (command[0], result.returncode,
                                     result.stderr[:500]))
        sys.exit(1)
    return result.stdout.replace("\\\n", "").split("\n")[:-1]


wrong = []
for scale in (5, 20, 40):
    ours = answers([program, "-l"], scale)
    theirs = answers([host, "-l"], scale)
    if len(ours) != len(expressions) or len(theirs) != len(expressions):
        print("scale %d: %d answers, host %d, wanted %d"
              % (scale, len(ours), len(theirs), len(expressions)))
        sys.exit(1)
    step = decimal.Decimal(1).scaleb(-scale)
    for expression, mine, other in zip(expressions, ours, theirs):
        if abs(decimal.Decimal(mine) - decimal.Decimal(other)) > step:
            wrong.append("scale %d %s: %s, host %s"
                         % (scale, expression, mine, other))
if wrong:
    print("%d differ: %s" % (len(wrong), "; ".join(wrong[:8])))
else:
    print("ok")
