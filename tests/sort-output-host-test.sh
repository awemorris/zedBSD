#!/bin/sh
# Builds userland/base/sort/main.c with the host compiler and verifies that
# `sort -o` replaces regular files atomically without losing existing data on
# write failure, preserves file permissions and symbolic links, and handles
# hard links, read-only directories, read-only files, and non-regular files.
#
#   sh tests/sort-output-host-test.sh [MAIN_C [WORKDIR]]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
MAIN_C=${1:-$ROOT/userland/base/sort/main.c}
CC=${CC:-clang}
CFLAGS=${CFLAGS:-"-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"}

mkdir -p "$ROOT/build/tmp" || exit 2
if [ "${2:-}" != "" ]; then
	WORK=$2
	mkdir -p "$WORK" || exit 2
else
	WORK=$(mktemp -d "$ROOT/build/tmp/sort-output.XXXXXX") || exit 2
fi
WORK=$(cd "$WORK" && pwd) || exit 2

$CC $CFLAGS -I"$ROOT" -include "$ROOT/tests/host-getprogname.h" \
	"$MAIN_C" "$ROOT/userland/base/common/command.c" \
	"$ROOT/userland/base/common/multibyte.c" \
	-o "$WORK/sort" || exit 2

/usr/bin/python3 - "$WORK" <<'PYEOF'
import os
import resource
import signal
import subprocess
import sys

work = sys.argv[1]
sort_bin = os.path.join(work, "sort")
failures = 0


def check(cond, name, detail=""):
    global failures
    if cond:
        print("PASS %s" % name)
    else:
        print("FAIL %s: %s" % (name, detail))
        failures += 1


def write_file(path, text):
    with open(path, "w") as fp:
        fp.write(text)


def read_file(path):
    with open(path, "r") as fp:
        return fp.read()


def leftovers(directory):
    return [n for n in os.listdir(directory) if n.startswith(".sort.")]


# 1. Write failure (RLIMIT_FSIZE with SIGXFSZ ignored -> EFBIG) preserves original.
d1 = os.path.join(work, "case1")
os.mkdir(d1)
f1 = os.path.join(d1, "data.txt")
orig1 = "".join("%05d %s\n" % (i, "x" * 80) for i in range(200, 0, -1))
write_file(f1, orig1)
os.chmod(f1, 0o640)


def set_fsize_limit():
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (4096, 4096))


p1 = subprocess.run([sort_bin, "-o", f1, f1], preexec_fn=set_fsize_limit,
                    capture_output=True, text=True)
check(p1.returncode == 2, "fsize failure exits 2",
      "rc=%d stderr=%r" % (p1.returncode, p1.stderr))
check(read_file(f1) == orig1, "fsize failure preserves original content",
      "len=%d expected=%d" % (len(read_file(f1)), len(orig1)))
check((os.stat(f1).st_mode & 0o777) == 0o640, "fsize failure preserves mode",
      "mode=%o" % (os.stat(f1).st_mode & 0o777))
check(leftovers(d1) == [], "fsize failure removes temp file",
      "leftovers=%r" % (leftovers(d1),))

# 2. Normal in-place sort preserves mode and leaves no temp file.
d2 = os.path.join(work, "case2")
os.mkdir(d2)
f2 = os.path.join(d2, "data.txt")
write_file(f2, "c\na\nb\n")
os.chmod(f2, 0o640)
p2 = subprocess.run([sort_bin, "-o", f2, f2], capture_output=True, text=True)
check(p2.returncode == 0 and read_file(f2) == "a\nb\nc\n",
      "in-place sort succeeds", "rc=%d content=%r" % (p2.returncode, read_file(f2)))
check((os.stat(f2).st_mode & 0o777) == 0o640, "in-place sort preserves mode",
      "mode=%o" % (os.stat(f2).st_mode & 0o777))
check(leftovers(d2) == [], "in-place sort removes temp file",
      "leftovers=%r" % (leftovers(d2),))

# 3. Symlink: target is replaced, symlink stays a symlink, mode preserved, and
#    write failure leaves target untouched.
d3_target = os.path.join(work, "case3_target")
d3_link = os.path.join(work, "case3_link")
os.mkdir(d3_target)
os.mkdir(d3_link)
real3 = os.path.join(d3_target, "real.txt")
link3 = os.path.join(d3_link, "link.txt")
write_file(real3, "z\nm\na\n")
os.chmod(real3, 0o640)
os.symlink(real3, link3)
p3 = subprocess.run([sort_bin, "-o", link3, link3], capture_output=True, text=True)
check(p3.returncode == 0 and os.path.islink(link3) and read_file(real3) == "a\nm\nz\n",
      "symlink target replaced while keeping symlink",
      "rc=%d islink=%s content=%r" % (p3.returncode, os.path.islink(link3), read_file(real3)))
check((os.stat(real3).st_mode & 0o777) == 0o640, "symlink target mode preserved",
      "mode=%o" % (os.stat(real3).st_mode & 0o777))

write_file(real3, orig1)
p3f = subprocess.run([sort_bin, "-o", link3, link3], preexec_fn=set_fsize_limit,
                     capture_output=True, text=True)
check(p3f.returncode == 2 and os.path.islink(link3) and read_file(real3) == orig1,
      "symlink write failure preserves target",
      "rc=%d len=%d" % (p3f.returncode, len(read_file(real3))))
check(leftovers(d3_target) == [] and leftovers(d3_link) == [],
      "symlink write failure leaves no temp files",
      "t=%r l=%r" % (leftovers(d3_target), leftovers(d3_link)))

# 4. Hard link: link is preserved (both names see sorted content, same inode).
d4 = os.path.join(work, "case4")
os.mkdir(d4)
h1 = os.path.join(d4, "h1.txt")
h2 = os.path.join(d4, "h2.txt")
write_file(h1, "b\na\n")
os.link(h1, h2)
ino_before = os.stat(h1).st_ino
p4 = subprocess.run([sort_bin, "-o", h1, h1], capture_output=True, text=True)
check(p4.returncode == 0 and os.stat(h1).st_ino == ino_before and
      os.stat(h2).st_ino == ino_before and read_file(h2) == "a\nb\n",
      "hard link preserved",
      "rc=%d same_ino=%s h2=%r" % (p4.returncode, os.stat(h1).st_ino == ino_before, read_file(h2)))

# 5. Unwritable directory with writable file falls back to direct write.
d5 = os.path.join(work, "case5")
os.mkdir(d5)
f5 = os.path.join(d5, "f.txt")
write_file(f5, "b\na\n")
os.chmod(d5, 0o555)
try:
    p5 = subprocess.run([sort_bin, "-o", f5, f5], capture_output=True, text=True)
finally:
    os.chmod(d5, 0o755)
check(p5.returncode == 0 and read_file(f5) == "a\nb\n",
      "unwritable directory falls back to direct write",
      "rc=%d content=%r stderr=%r" % (p5.returncode, read_file(f5), p5.stderr))

# 6. Read-only file in writable directory is not overwritten.
if os.geteuid() != 0:
    d6 = os.path.join(work, "case6")
    os.mkdir(d6)
    f6 = os.path.join(d6, "ro.txt")
    write_file(f6, "b\na\n")
    os.chmod(f6, 0o444)
    p6 = subprocess.run([sort_bin, "-o", f6, f6], capture_output=True, text=True)
    check(p6.returncode == 2 and read_file(f6) == "b\na\n",
          "read-only file in writable dir refused",
          "rc=%d content=%r" % (p6.returncode, read_file(f6)))
    os.chmod(f6, 0o644)

# 7. Non-regular file (/dev/null) succeeds.
p7 = subprocess.run([sort_bin, "-o", "/dev/null", f2], capture_output=True, text=True)
check(p7.returncode == 0, "non-regular file /dev/null succeeds",
      "rc=%d stderr=%r" % (p7.returncode, p7.stderr))

# 8. New output file succeeds.
f8 = os.path.join(work, "new_out.txt")
p8 = subprocess.run([sort_bin, "-o", f8, f2], capture_output=True, text=True)
check(p8.returncode == 0 and read_file(f8) == "a\nb\nc\n",
      "new output file succeeds",
      "rc=%d" % p8.returncode)

if failures == 0:
    print("sort-output-host-test: PASS")
    sys.exit(0)
print("sort-output-host-test: FAIL (%d)" % failures)
sys.exit(1)
PYEOF
