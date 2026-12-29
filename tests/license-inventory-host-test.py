#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
"""Host test of the license inventory tool (mk/tools/release/license-inventory.py).

    /usr/bin/python3 -I tests/license-inventory-host-test.py [WORKDIR]

Builds a small fake tree and root under WORKDIR (default:
build/tmp/license-inventory-host) and checks that license-inventory.py:
  0. passes on a valid tree (from source dump and with --rootfs) and writes the
     expected Markdown columns;
  1. fails when a built source has a non-Zlib SPDX line or a third-party
     copyright line not covered by "paths";
  2. fails when a source matches "paths" whose license directory is absent;
  3. fails when a required directory in "directories" is absent;
  4. fails when an index version differs from the make *_VERSION variable;
  5. fails when a "versions" item name is absent from indexes or appears twice;
  6. fails when a +LICENSE index is malformed;
  7. fails when a directory is removed from --rootfs or a GPL item lacks a
     recorded decision.

The last line is `license-inventory-host-test: PASS` or FAIL.
"""

import json
import os
import shutil
import subprocess
import sys

TOP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INVENTORY_SRC = os.path.join(TOP, "mk", "tools", "release", "license-inventory.py")
LICENSES_SRC = os.path.join(TOP, "mk", "tools", "rootfs-licenses.py")

failures = []


def expect(condition, what):
    """Records a failure when condition is false."""
    if not condition:
        failures.append(what)
        print("FAIL " + what)


def write(path, text):
    """Writes a UTF-8 file, creating parent directories as needed."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as stream:
        stream.write(text)


def make_fake_tree(tree):
    """Creates a minimal valid fake repository tree and staged rootfs."""
    if os.path.exists(tree):
        shutil.rmtree(tree)
    os.makedirs(os.path.join(tree, "mk", "tools", "release"), exist_ok=True)
    shutil.copy2(INVENTORY_SRC, os.path.join(tree, "mk", "tools", "release", "license-inventory.py"))
    shutil.copy2(LICENSES_SRC, os.path.join(tree, "mk", "tools", "rootfs-licenses.py"))

    write(os.path.join(tree, "config.mk"), "PLATFORM := fake\n")
    write(os.path.join(tree, "Makefile"), (
        "CONFIGMK ?= config.mk\n"
        "include $(CONFIGMK)\n"
        "EXPORT_LIST :=\n"
        "zedbsd-license-top:\n"
        "\t@:\n"
    ))
    write(os.path.join(tree, "mk", "platform-fake", "Makefile"), (
        "PROGRAM_DIRS := userland/pkg\n"
        "ALL_PROGRAM_DIRS := userland/pkg\n"
        "KERN_SOURCES := src/kern/main.c\n"
        "LIBC_SOURCES := src/libc/libc.c\n"
        "SUBMAKE_CONFIG :=\n"
        "ROOTFS_FILES := \\\n"
        "\t--file /usr/share/licenses/zedbsd/LICENSE=LICENSE \\\n"
        "\t--file /usr/share/licenses/zedbsd/+LICENSE=userland/base/licenses/zedbsd/+LICENSE \\\n"
        "\t--file /usr/share/licenses/unicode/Unicode-License-V3=userland/base/licenses/unicode/Unicode-License-V3 \\\n"
        "\t--file /usr/share/licenses/unicode/+LICENSE=userland/base/licenses/unicode/+LICENSE\n"
    ))
    write(os.path.join(tree, "userland", "pkg", "Makefile"), (
        "STANDALONE_TARGET_TRIPLE := x86_64-unknown-zedbsd\n"
        "STANDALONE_SOURCES_pkg := userland/pkg/main.c\n"
        "FAKE_PKG_VERSION := 1.0\n"
        "STANDALONE_ROOT_FILES := \\\n"
        "\t/usr/share/licenses/fake-pkg/LICENSE:0644:usr/share/licenses/fake-pkg/LICENSE:userland/base/licenses/fake-pkg/LICENSE \\\n"
        "\t/usr/share/licenses/fake-pkg/+LICENSE:0644:usr/share/licenses/fake-pkg/+LICENSE:userland/base/licenses/fake-pkg/+LICENSE\n"
    ))

    write(os.path.join(tree, "LICENSE"), "Zlib license text.\n")
    write(os.path.join(tree, "src", "kern", "main.c"),
          "/* SPDX-License-Identifier: Zlib */\n/* Copyright (C) 2026 Awe Morris */\n")
    write(os.path.join(tree, "src", "libc", "libc.c"),
          "/* SPDX-License-Identifier: Zlib */\n/* Copyright (C) 2026 Awe Morris */\n")
    write(os.path.join(tree, "userland", "pkg", "main.c"),
          "/* SPDX-License-Identifier: MIT */\n/* Copyright (C) 2026 Upstream */\n")

    write(os.path.join(tree, "userland", "base", "licenses", "zedbsd", "+LICENSE"),
          "name=zedBSD\nlicense=Zlib\nfiles=LICENSE\n")
    write(os.path.join(tree, "userland", "base", "licenses", "unicode", "+LICENSE"),
          "name=Unicode data\nlicense=Unicode-3.0\nfiles=Unicode-License-V3\n")
    write(os.path.join(tree, "userland", "base", "licenses", "unicode", "Unicode-License-V3"),
          "Unicode license text.\n")
    write(os.path.join(tree, "userland", "base", "licenses", "fake-pkg", "+LICENSE"),
          "name=Fake Pkg\nversion=1.0\nlicense=MIT\nfiles=LICENSE\n")
    write(os.path.join(tree, "userland", "base", "licenses", "fake-pkg", "LICENSE"),
          "MIT license text.\n")

    rules = {
        "directories": {
            "zedbsd": "zedBSD base",
            "unicode": "Unicode data"
        },
        "paths": {
            "userland/pkg/main.c": "fake-pkg"
        },
        "versions": {
            "Fake Pkg": "FAKE_PKG_VERSION"
        },
        "decisions": {}
    }
    write(os.path.join(tree, "mk", "tools", "release", "license-components.json"),
          json.dumps(rules, indent=1) + "\n")

    # Stage a matching fake rootfs.
    rootfs = os.path.join(tree, "rootfs")
    write(os.path.join(rootfs, "usr/share/licenses/zedbsd/+LICENSE"),
          "name=zedBSD\nlicense=Zlib\nfiles=LICENSE\n")
    write(os.path.join(rootfs, "usr/share/licenses/zedbsd/LICENSE"), "Zlib license text.\n")
    write(os.path.join(rootfs, "usr/share/licenses/unicode/+LICENSE"),
          "name=Unicode data\nlicense=Unicode-3.0\nfiles=Unicode-License-V3\n")
    write(os.path.join(rootfs, "usr/share/licenses/unicode/Unicode-License-V3"), "Unicode license text.\n")
    write(os.path.join(rootfs, "usr/share/licenses/fake-pkg/+LICENSE"),
          "name=Fake Pkg\nversion=1.0\nlicense=MIT\nfiles=LICENSE\n")
    write(os.path.join(rootfs, "usr/share/licenses/fake-pkg/LICENSE"), "MIT license text.\n")


def run_inventory(tree, extra_args=()):
    """Runs the fake tree's license-inventory.py and returns (returncode, stdout, stderr)."""
    script = os.path.join(tree, "mk", "tools", "release", "license-inventory.py")
    cmd = [
        sys.executable, "-I", script,
        "--config", os.path.join(tree, "config.mk"),
        "--scratch", os.path.join(tree, "scratch"),
    ] + list(extra_args)
    done = subprocess.run(cmd, capture_output=True, text=True)
    return done.returncode, done.stdout, done.stderr


def main():
    work = sys.argv[1] if len(sys.argv) > 1 else os.path.join(TOP, "build", "tmp", "license-inventory-host")
    os.makedirs(work, exist_ok=True)
    tree = os.path.join(work, "tree")

    # 0. Valid tree (without and with --rootfs).
    make_fake_tree(tree)
    md_path = os.path.join(work, "out.md")
    code, _, err = run_inventory(tree, ["--markdown", md_path])
    expect(code == 0, f"valid source tree failed ({code}): {err}")
    md = ""
    if os.path.isfile(md_path):
        with open(md_path, encoding="utf-8") as stream:
            md = stream.read()
    for want in ("| Component | Version | License | Notices in the image | Status |",
                 "| Fake Pkg | 1.0 | MIT | `/usr/share/licenses/fake-pkg/LICENSE` | ok |",
                 "| zedBSD | — | Zlib | `/usr/share/licenses/zedbsd/LICENSE` | ok |"):
        expect(want in md, f"markdown missing {want!r}")

    code, _, err = run_inventory(tree, ["--rootfs", os.path.join(tree, "rootfs")])
    expect(code == 0, f"valid rootfs failed ({code}): {err}")
    print("ok   valid tree")

    # 1a. Uncovered non-Zlib SPDX source.
    make_fake_tree(tree)
    write(os.path.join(tree, "src", "kern", "third.c"),
          "/* SPDX-License-Identifier: BSD-2-Clause */\n/* Copyright (C) 2026 Other */\n")
    code, _, err = run_inventory(tree)
    expect(code == 1 and "uncovered BSD-2-Clause source: src/kern/third.c" in err,
           f"error 1a (non-Zlib SPDX): code={code}, err={err}")

    # 1b. Uncovered third-party copyright with Zlib SPDX.
    make_fake_tree(tree)
    write(os.path.join(tree, "src", "kern", "foreign.c"),
          "/* SPDX-License-Identifier: Zlib */\n/* Copyright (C) 2026 Someone Else */\n")
    code, _, err = run_inventory(tree)
    expect(code == 1 and "uncovered third-party copyright source: src/kern/foreign.c" in err,
           f"error 1b (foreign copyright): code={code}, err={err}")
    print("ok   error 1 (uncovered source)")

    # 2. Source matches paths, but its license directory is absent from the image.
    make_fake_tree(tree)
    write(os.path.join(tree, "userland", "pkg", "Makefile"), (
        "STANDALONE_TARGET_TRIPLE := x86_64-unknown-zedbsd\n"
        "STANDALONE_SOURCES_pkg := userland/pkg/main.c\n"
        "STANDALONE_ROOT_FILES :=\n"
    ))
    code, _, err = run_inventory(tree)
    expect(code == 1 and "missing license directory fake-pkg for source: userland/pkg/main.c" in err,
           f"error 2 (missing covered directory): code={code}, err={err}")
    print("ok   error 2 (missing covered directory)")

    # 3. Required directory absent from the image.
    make_fake_tree(tree)
    write(os.path.join(tree, "mk", "platform-fake", "Makefile"), (
        "PROGRAM_DIRS := userland/pkg\n"
        "ALL_PROGRAM_DIRS := userland/pkg\n"
        "KERN_SOURCES := src/kern/main.c\n"
        "LIBC_SOURCES := src/libc/libc.c\n"
        "SUBMAKE_CONFIG :=\n"
        "ROOTFS_FILES := \\\n"
        "\t--file /usr/share/licenses/zedbsd/LICENSE=LICENSE \\\n"
        "\t--file /usr/share/licenses/zedbsd/+LICENSE=userland/base/licenses/zedbsd/+LICENSE\n"
    ))
    code, _, err = run_inventory(tree)
    expect(code == 1 and "missing required license directory: unicode" in err,
           f"error 3 (missing required directory): code={code}, err={err}")
    print("ok   error 3 (missing required directory)")

    # 4. Version mismatch between +LICENSE and make variable.
    make_fake_tree(tree)
    write(os.path.join(tree, "userland", "base", "licenses", "fake-pkg", "+LICENSE"),
          "name=Fake Pkg\nversion=0.9\nlicense=MIT\nfiles=LICENSE\n")
    code, _, err = run_inventory(tree)
    expect(code == 1 and "version mismatch for Fake Pkg" in err,
           f"error 4 (version mismatch): code={code}, err={err}")
    print("ok   error 4 (version mismatch)")

    # 5a. Version item name missing from indexes.
    make_fake_tree(tree)
    write(os.path.join(tree, "userland", "base", "licenses", "fake-pkg", "+LICENSE"),
          "name=Other Name\nversion=1.0\nlicense=MIT\nfiles=LICENSE\n")
    code, _, err = run_inventory(tree)
    expect(code == 1 and "version item Fake Pkg is not in indexes" in err,
           f"error 5a (version item missing): code={code}, err={err}")

    # 5b. Version item name appears twice in indexes.
    make_fake_tree(tree)
    write(os.path.join(tree, "userland", "base", "licenses", "fake-pkg", "+LICENSE"),
          "name=Fake Pkg\nversion=1.0\nlicense=MIT\nfiles=LICENSE\n\n"
          "name=Fake Pkg\nversion=1.0\nlicense=MIT\nfiles=LICENSE\n")
    code, _, err = run_inventory(tree)
    expect(code == 1 and "duplicate index item for Fake Pkg: found 2 times" in err,
           f"error 5b (duplicate version item): code={code}, err={err}")
    print("ok   error 5 (missing/duplicate version item)")

    # 6. Malformed +LICENSE index.
    make_fake_tree(tree)
    write(os.path.join(tree, "userland", "base", "licenses", "fake-pkg", "+LICENSE"),
          "name=Fake Pkg\nversion=1.0\nfiles=LICENSE\n")
    code, _, err = run_inventory(tree)
    expect(code == 1 and "/usr/share/licenses/fake-pkg: +LICENSE item at line 1 has no license" in err,
           f"error 6 (invalid index): code={code}, err={err}")
    print("ok   error 6 (invalid index)")

    # 7. Rootfs with one directory removed and index version changed in rootfs.
    make_fake_tree(tree)
    shutil.rmtree(os.path.join(tree, "rootfs", "usr", "share", "licenses", "unicode"))
    code, _, err = run_inventory(tree, ["--rootfs", os.path.join(tree, "rootfs")])
    expect(code == 1 and "missing required license directory: unicode" in err,
           f"rootfs missing dir: code={code}, err={err}")

    make_fake_tree(tree)
    write(os.path.join(tree, "rootfs", "usr", "share", "licenses", "fake-pkg", "+LICENSE"),
          "name=Fake Pkg\nversion=9.9\nlicense=MIT\nfiles=LICENSE\n")
    code, _, err = run_inventory(tree, ["--rootfs", os.path.join(tree, "rootfs")])
    expect(code == 1 and "version mismatch for Fake Pkg" in err,
           f"rootfs version mismatch: code={code}, err={err}")

    # 8. GPL item without recorded decision.
    make_fake_tree(tree)
    write(os.path.join(tree, "userland", "base", "licenses", "fake-pkg", "+LICENSE"),
          "name=Fake Pkg\nversion=1.0\nlicense=GPL-2.0-only\nfiles=LICENSE\n")
    code, _, err = run_inventory(tree)
    expect(code == 1 and "GPL-family component without a decision: fake-pkg" in err,
           f"gpl without decision: code={code}, err={err}")
    print("ok   rootfs & gpl checks")

    print("license-inventory-host-test: " + ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
