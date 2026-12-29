#!/bin/sh
# Mutation check of tests/swap-boot-prepare-host-test.c and
# tests/swap-header-host-test.c (BUG-877).
#
#   sh tests/swap-boot-prepare-host-test-mutations.sh [WORKDIR]
#
# Builds and runs both tests on the real sources first, then once for each
# mutation, in a copy of src/kern/vm in a new directory under WORKDIR (default:
# a new directory under TMPDIR, or build/tmp).  Each mutation must make one of the tests FAIL.  Prints
# `Mn: KILLED` or `Mn: SURVIVED`; exits 1 if a test fails on the real
# sources, or a mutation survived, did not apply exactly once or did not
# build.  Nothing is removed.  CC (default clang) builds the tests.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
BASE=${TMPDIR:-$ROOT/build/tmp}
mkdir -p "$BASE"
WORK=${1:-$(mktemp -d "$BASE/swap-boot-prepare.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" "${CC:-clang}" <<'PYEOF'
import os
import shutil
import tempfile
import subprocess
import sys

root, work, cc = sys.argv[1], sys.argv[2], sys.argv[3]
CONTROL = "src/kern/vm/swap-control.c"
SOURCE = "src/kern/vm/swap-source.c"
HEADER = "src/kern/vm/swap-header.c"
TESTS = ["tests/swap-boot-prepare-host-test.c", "tests/swap-header-host-test.c"]

# (id, file, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("M1", CONTROL, "\t\tif (error != 0) {\n\t\t\tkern_swap_source_destroy(&source);\n\t\t\tif (skipped_mask",
     "\t\tif (error != 0) {\n\t\t\tkern_swap_source_destroy(&source);\n\t\t\treturn error;\n\t\t\tif (skipped_mask",
     "the first failure ends the preparation again"),
    ("M2", CONTROL, "\t\t\tif (skipped_mask != NULL)\n\t\t\t\t*skipped_mask |= 1U << parameter;\n",
     "", "the skipped parameter is not recorded"),
    ("M3", CONTROL, "\t\t\tkern_swap_source_destroy(&source);\n\t\t\tif (skipped_mask",
     "\t\t\tif (skipped_mask", "a refused source is not released"),
    ("M4", CONTROL, "if (error == 0 && root_partition != NULL) {", "if (0) {",
     "a raw source that overlaps the root is kept"),
    ("M5", CONTROL, "overlap = error == EEXIST;", "overlap = 0;",
     "an overlap with the root is reported as another reason"),
    ("M6", CONTROL, "error == EINVAL && reject == KERN_SWAP_RAW_NO_HEADER)\n\t\treturn \"no zedBSD swap header\";",
     "error == EINVAL && reject == KERN_SWAP_RAW_BAD_HEADER)\n\t\treturn \"no zedBSD swap header\";",
     "a damaged header is said to have no header"),
    ("M7", CONTROL, "return \"named twice\";", "return \"not found\";",
     "a source named twice is said to be missing"),
    ("M8", CONTROL, "\tif (skipped_mask != NULL)\n\t\t*skipped_mask = 0;\n", "",
     "the skipped mask is not cleared at the start"),
    ("M9", CONTROL, "\t\t\tkern_logf(\"swap: swap%u=%s not used", "\t\t\tif (0)\n\t\t\tkern_logf(\"swap: swap%u=%s not used",
     "the refusal is not logged"),
    ("M10", CONTROL,
     "\t\t\tif (error == 0)\n\t\t\t\terror = kern_boot_source_retain_slot(boot_sources,\n\t\t\t\t    boot_slot);\n\t\t\tif (error == 0)\n\t\t\t\terror = kern_swap_source_set_add(swap_sources,\n\t\t\t\t    &source);\n",
     "\t\t\tif (error == 0)\n\t\t\t\terror = kern_swap_source_set_add(swap_sources,\n\t\t\t\t    &source);\n\t\t\tif (error == 0)\n\t\t\t\terror = kern_boot_source_retain_slot(boot_sources,\n\t\t\t\t    boot_slot);\n",
     "a file source is retained after it was added"),
    ("M11", CONTROL, "\t\t\tif (error == 0)\n\t\t\t\terror = kern_swap_source_prepare_raw(disk, parameter,\n\t\t\t\t    &source, &reject);",
     "\t\t\tif (error == 0)\n\t\t\t\terror = kern_swap_source_prepare_raw(disk, parameter,\n\t\t\t\t    &source, NULL);",
     "the reason of a refused raw source is thrown away"),
    ("M12", CONTROL, "if (error == EBUSY && file)", "if (error == EBUSY && !file)",
     "a busy swap file is called mounted writable"),
    ("S1", SOURCE, "if (kern_memcmp(header_page, \"ZEDSWAP\", 7U) == 0)",
     "if (kern_memcmp(header_page, \"ZEDSWAP\", 7U) != 0)",
     "no header and a damaged header are taken the wrong way round"),
    ("S2", SOURCE, "\t\t*reason = KERN_SWAP_RAW_OTHER;\n\n\t/* Rejects anything",
     "\t\t*reason = KERN_SWAP_RAW_NO_HEADER;\n\n\t/* Rejects anything",
     "any other failure is reported as no header"),
    ("S3", SOURCE, "\t\t\t\t*reason = KERN_SWAP_RAW_NO_HEADER;\n\t\t}\n\t\tkern_free(header_page);\n\t\tbacking_claim_release(data->claim);\n\t\tkern_free(data);\n\t\tdisk_close(disk);\n\t\treturn EINVAL;",
     "\t\t\t\t*reason = KERN_SWAP_RAW_NO_HEADER;\n\t\t}\n\t\tkern_free(header_page);\n\t\tbacking_claim_release(data->claim);\n\t\tkern_free(data);\n\t\tdisk_close(disk);\n\t\treturn ENOEXEC;",
     "the errno of a refused header changes (swapon would show it)"),
    ("S4", SOURCE, "\tif (reason != NULL)\n\t\t*reason = KERN_SWAP_RAW_OK;\n\treturn 0;",
     "\treturn 0;", "success leaves a stale reason"),
    ("H1", HEADER, "get32(header + 60U) != swap_header_checksum(header))", "0)",
     "the version-two checksum is not checked"),
]

FLAGS = ["-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
         "-ffunction-sections", "-fdata-sections",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
         "-DHAL_ARCH_AMD64", "-DHAL_BOARD_PCAT", "-DKERN_USER_ABI_LP64",
         "-DO_EXEC=0x0003", "-D_POSIX_C_SOURCE=200809L", "-include", "time.h"]


def run_tests(directory):
    """Builds and runs both tests in directory; returns (ok, text)."""
    text = ""
    for test in TESTS:
        binary = os.path.join(directory, os.path.basename(test)[:-2])
        build = subprocess.run(
            [cc] + FLAGS + ["-I" + os.path.join(directory, "include"),
                            "-I" + os.path.join(directory, "src"),
                            "-I" + directory,
                            os.path.join(directory, test), "-Wl,--gc-sections",
                            "-o", binary],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if build.returncode != 0:
            return None, build.stdout[:600]
        try:
            run = subprocess.run([binary], stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, text=True, timeout=120)
        except subprocess.TimeoutExpired:
            return False, test + ": timeout"
        text += run.stdout
        if run.returncode != 0:
            return False, text
    return True, text


def prepare(name):
    directory = tempfile.mkdtemp(prefix=name + "-", dir=work)
    os.makedirs(os.path.join(directory, "src/kern/vm"))
    os.makedirs(os.path.join(directory, "tests"))
    os.symlink(os.path.join(root, "include"), os.path.join(directory, "include"))
    for name in (CONTROL, SOURCE, HEADER):
        shutil.copy(os.path.join(root, name), os.path.join(directory, name))
    for test in TESTS:
        shutil.copy(os.path.join(root, test), os.path.join(directory, test))
    return directory


base = prepare("base")
ok, text = run_tests(base)
print("real sources: %s" % ("PASS" if ok else "FAIL"))
if not ok:
    print(text)
    sys.exit(1)

killed = 0
bad = 0
for ident, path, old, new, what in MUTATIONS:
    directory = prepare(ident)
    target = os.path.join(directory, path)
    with open(target) as handle:
        source = handle.read()
    count = source.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    with open(target, "w") as handle:
        handle.write(source.replace(old, new, 1))
    ok, text = run_tests(directory)
    if ok is None:
        print("%s: DID NOT BUILD -- %s\n%s" % (ident, what, text))
        bad += 1
    elif ok:
        print("%s: SURVIVED -- %s" % (ident, what))
        bad += 1
    else:
        print("%s: KILLED -- %s" % (ident, what))
        killed += 1
print("%d mutations, %d killed, %d not killed" % (killed + bad, killed, bad))
sys.exit(1 if bad else 0)
PYEOF
