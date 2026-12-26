#!/bin/sh
# Mutation check of tests/kern-malloc-charge-host-test.c.
#
#   sh tests/kern-malloc-charge-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/entry.c; the test
# must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`; exits 1 if any
# mutation survived, did not apply exactly once or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/kern-malloc-charge-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys
import tempfile

root = sys.argv[1]
work = sys.argv[2]
E = "src/kern/entry.c"
SOURCES = (E, "src/kern/heap.c")

MUTATIONS = [
    ("K1", E, "if (kind == KERNEL_LARGE_CHARGED && vm_phys_kernel_take(pages) != 0)\n\t\treturn NULL;",
     "if (kind == KERNEL_LARGE_CHARGED && pages == 0)\n\t\treturn NULL;",
     "a large allocation is not counted or claimed"),
    ("K2", E, "\t\tif (kind == KERNEL_LARGE_CHARGED)\n\t\t\tvm_phys_kernel_cancel(pages);\n",
     "",
     "a HAL failure leaves the claim"),
    ("K3", E, "\tif (kind == KERNEL_LARGE_CHARGED)\n\t\tvm_phys_kernel_settle(pages);\n",
     "",
     "the claim is never settled"),
    ("K4", E, "\tif (kind == KERNEL_LARGE_CHARGED)\n\t\tlarge->charged = (uint32_t)pages;",
     "\tif (kind == KERNEL_LARGE_CHARGED)\n\t\tlarge->charged = 1;",
     "the header records a wrong page count"),
    ("K5", E, "\tif (kind == KERNEL_LARGE_CHARGED)\n\t\tvm_phys_kernel_freed(charged);\n\telse\n",
     "\tif (kind == KERNEL_LARGE_CHARGED)\n\t\t(void)charged;\n\telse\n",
     "a charged allocation stays counted when freed"),
    ("K6", E, "\telse\n\t\tvm_phys_freed(memory.size / KERN_PAGE_SIZE",
     "\telse if (0)\n\t\tvm_phys_freed(memory.size / KERN_PAGE_SIZE",
     "an uncounted allocation is not noted freed"),
    ("K8", E, "return kernel_allocate(size, KERNEL_LARGE_UNCHARGED);",
     "return kernel_allocate(size, KERNEL_LARGE_CHARGED);",
     "the uncharged form counts"),
    ("K9", E, "\tlarge->kind = (uint8_t)kind;\n",
     "\tlarge->kind = (uint8_t)KERNEL_LARGE_UNCHARGED;\n",
     "the header kind is always uncounted"),
    ("K10", E, "\t\tif (kind != KERNEL_LARGE_CHARGED || size < KERNEL_LARGE_THRESHOLD)\n",
     "\t\tif (size < KERNEL_LARGE_THRESHOLD)\n",
     "the HAL's own allocations use the reserve"),
    ("K11", E, "\t\tif (kind != KERNEL_LARGE_CHARGED || size < KERNEL_LARGE_THRESHOLD)\n",
     "\t\tif (kind != KERNEL_LARGE_CHARGED)\n",
     "a short request uses the reserve"),
    ("K12", E, "kern_heap_alloc(&kernel_reserve, pages * KERN_PAGE_SIZE - KERNEL_LARGE_HEADER);",
     "kern_heap_alloc(&kernel_reserve, size + pages * 0U);",
     "the blocks of the reserve are not rounded"),
    ("K13", E, "\t\tkern_heap_free(&kernel_reserve, pointer);\n",
     "",
     "a block of the reserve is never given back"),
    ("K14", E, "\ttaken = kernel_reserve.first != NULL;\n",
     "\ttaken = false;\n",
     "a second reserve replaces the first"),
    ("K15", E, "\tif (taken) {\n\t\tkern_free(storage);\n",
     "\tif (taken) {\n",
     "the memory of a second call is not given back"),
    ("K16", E, "\t\tif (invalid)\n\t\t\tkernel_free_invalid(address, __builtin_return_address(0));\n",
     "\t\t(void)invalid;\n",
     "a wrong release into the reserve is ignored"),
    ("K17", E, "\t\tfirst = !kernel_reserve_served;\n",
     "\t\tfirst = true;\n",
     "every block of the reserve is logged"),
    ("K18", E, "\t\tfirst = !kernel_reserve_refused;\n",
     "\t\tfirst = true;\n",
     "every refusal of the reserve is logged"),
]

# Nothing is removed: each run writes its copies in a directory of its own.
run_dir = tempfile.mkdtemp(prefix="run-", dir=work)
bad = 0
for ident, path, old, new, what in MUTATIONS:
    tree = os.path.join(run_dir, ident)
    os.makedirs(os.path.join(tree, "src/kern"))
    os.makedirs(os.path.join(tree, "tests"))
    for name in SOURCES:
        shutil.copy(os.path.join(root, name), os.path.join(tree, name))
    shutil.copy(os.path.join(root, "tests/kern-malloc-charge-host-test.c"),
                os.path.join(tree, "tests/kern-malloc-charge-host-test.c"))
    target = os.path.join(tree, path)
    text = open(target).read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    open(target, "w").write(text.replace(old, new, 1))
    env = dict(os.environ, TREE=tree)
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/kern-malloc-charge-host-test.sh"),
         os.path.join(tree, "work")],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        timeout=600)
    if run.returncode == 0:
        print("%s: SURVIVED -- %s" % (ident, what))
        bad += 1
    elif "BUILD FAILED" in run.stdout:
        print("%s: DID NOT BUILD -- %s" % (ident, what))
        bad += 1
    else:
        print("%s: KILLED -- %s" % (ident, what))
print("%d mutations, %d bad" % (len(MUTATIONS), bad))
sys.exit(1 if bad else 0)
PYEOF
