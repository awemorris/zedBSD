#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
"""Host test of the check of license directories (mk/tools/rootfs-licenses.py).

    /usr/bin/python3 -I tests/rootfs-licenses-host-test.py [WORKDIR]

1. Every example of tests/license-index/, and those generate.py writes (the
   limits and the files that cannot be opened), gets the verdict of the first
   line of its expect: check ok (no fault, no warning), check warning or
   check error.  A user that can open every file cannot have an unreadable
   file; those two cases are left out then.
2. SPDX expressions that are and are not right.
3. A whole root: the script's exit status and what it reports.

WORKDIR defaults to build/tmp/rootfs-licenses-host and is reused.  The last
line is `rootfs-licenses-host-test: PASS` or FAIL.
"""

import glob
import importlib.util
import os
import subprocess
import sys

TOP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CHECK = os.path.join(TOP, "mk", "tools", "rootfs-licenses.py")

failures = []


def expect(condition, what):
    if not condition:
        failures.append(what)
        print("FAIL " + what)


def load():
    # No __pycache__ beside the script in the tree.
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location("rootfs_licenses", CHECK)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def examples(module, work):
    cases = os.path.join(work, "cases")
    subprocess.run([sys.executable, "-I", os.path.join(TOP, "tests", "license-index", "generate.py"), cases],
                   check=True)
    count = 0
    paths = sorted(glob.glob(os.path.join(TOP, "tests", "license-index", "*", "expect")))
    paths += sorted(glob.glob(os.path.join(cases, "*", "expect")))
    for path in paths:
        case = os.path.dirname(path)
        name = os.path.basename(case)
        if os.geteuid() == 0 and name in ("unreadable", "unreadable-index"):
            print("skip " + name + ": this user can open every file")
            continue
        with open(path, encoding="utf-8") as stream:
            want = stream.readline().strip()
        faults = module.check_directory(os.path.join(case, "D"))
        got = "check error" if faults.errors else "check warning" if faults.warnings else "check ok"
        expect(got == want, f"{name}: {got}, want {want}: {faults.errors + faults.warnings}")
        count += 1
    # Leaves the cases with modes that can be copied and cleaned.
    for leaf in ("unreadable/D/LICENSE", "unreadable-index/D/+LICENSE"):
        os.chmod(os.path.join(cases, leaf), 0o644)
    print(f"ok   {count} examples")


def expressions(module):
    right = ["Zlib", "BSD-2-Clause", "GPL-2.0-or-later", "GPL-2.0+", "MPL-2.0", "mplus AND BSD-3-Clause AND LicenseRef-Sazanami",
             "LicenseRef-cypress-eula OR GPL-2.0-or-later", "Apache-2.0 WITH LLVM-exception", "(MIT OR Zlib) AND ISC",
             "DocumentRef-a:LicenseRef-b", "((MIT))"]
    wrong = ["", "Zlib AND", "AND Zlib", "Zlib AND (MIT", "MIT)", "()", "Zlib MIT", "MIT WITH", "(MIT) WITH x",
             "LicenseRef-LICENSE.cirrus (redistribution allowed)", "Zlib, MIT", "Zlib and MIT", "OR"]
    for text in right:
        expect(module.expression_valid(text), "expression right: " + text)
    for text in wrong:
        expect(not module.expression_valid(text), "expression wrong: " + repr(text))
    print(f"ok   {len(right) + len(wrong)} expressions")


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as stream:
        stream.write(text)


def run(root):
    done = subprocess.run([sys.executable, "-I", CHECK, "--root", root], capture_output=True, text=True)
    return done.returncode, done.stderr


def roots(work):
    good = "name=Good\nlicense=Zlib\nfiles=LICENSE\n"

    # A right root, one with no license at all, and one that is not there.
    root = os.path.join(work, "root-good")
    for name in ("one", "two"):
        write(os.path.join(root, "usr/share/licenses", name, "+LICENSE"), good)
        write(os.path.join(root, "usr/share/licenses", name, "LICENSE"), "text\n")
    status, output = run(root)
    expect(status == 0 and output == "", "root-good: " + output)
    empty = os.path.join(work, "root-empty")
    os.makedirs(empty, exist_ok=True)
    status, output = run(empty)
    expect(status == 0 and output == "", "root-empty: " + output)
    status, output = run(os.path.join(work, "no-such-root"))
    expect(status == 1, "no-such-root passes")

    # A warning alone does not fail.
    root = os.path.join(work, "root-warning")
    write(os.path.join(root, "usr/share/licenses/w/+LICENSE"), good + "other=x\n")
    write(os.path.join(root, "usr/share/licenses/w/LICENSE"), "text\n")
    status, output = run(root)
    expect(status == 0 and "warning" in output, "root-warning: " + output)

    # Every wrong directory is reported, and a file directly under licenses/.
    root = os.path.join(work, "root-bad")
    write(os.path.join(root, "usr/share/licenses/bare/LICENSE"), "text\n")
    write(os.path.join(root, "usr/share/licenses/extra-file/+LICENSE"), good)
    write(os.path.join(root, "usr/share/licenses/extra-file/LICENSE"), "text\n")
    write(os.path.join(root, "usr/share/licenses/extra-file/stray"), "text\n")
    write(os.path.join(root, "usr/share/licenses/README"), "text\n")
    write(os.path.join(root, "usr/share/licenses/empty-text/+LICENSE"), good)
    write(os.path.join(root, "usr/share/licenses/empty-text/LICENSE"), "")
    status, output = run(root)
    expect(status == 1, "root-bad passes")
    for want in ("/usr/share/licenses/bare: no index", "/usr/share/licenses/extra-file: stray is named by no item",
                 "/usr/share/licenses/README: is not a directory",
                 "/usr/share/licenses/empty-text: +LICENSE item at line 1 names LICENSE, which is empty",
                 "see licenses(5)"):
        expect(want in output, f"root-bad does not report {want}: {output}")
    print("ok   roots")


def main():
    work = sys.argv[1] if len(sys.argv) > 1 else os.path.join(TOP, "build", "tmp", "rootfs-licenses-host")
    os.makedirs(work, exist_ok=True)
    module = load()
    examples(module, work)
    expressions(module)
    roots(work)
    print("rootfs-licenses-host-test: " + ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
