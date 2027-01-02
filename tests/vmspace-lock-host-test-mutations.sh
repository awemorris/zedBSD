#!/bin/sh
# Mutation check of tests/vmspace-lock-host-test.c.
#
#   sh tests/vmspace-lock-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the kernel sources; the test
# must FAIL for it (the copy is passed to the test script as TREE, built as
# the kernel is built).  MUTANTS names the mutations to run (default: all)
# and JOBS how many are built and run at once (default: 4).
# Prints `ID: KILLED` with the failing cases or `ID: SURVIVED` and exits 1 if
# any mutation survived, did not build or did not apply exactly once.
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vmspace-lock-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import concurrent.futures
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
VM = "src/kern/vm"
EXTRA = ("src/kern/proc/resource.c", "src/kern/exec/exec-stack.c")
LOCK = "vmspace-lock.c"
TRACK = "page-track.c"
RECLAIM = "reclaim.c"
UNMAP = "vmspace-unmap.c"
FAULT = "vmspace-fault.c"
PRIVATE = "private-page.c"
MAP = "vmspace-map.c"

# (id, file, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("L1", RECLAIM,
     "if (backing->wired_mappings != 0) {\n\t\tbacking->queue_prev = NULL;",
     "if (0) {\n\t\tbacking->queue_prev = NULL;",
     "a wired backing is queued for reclaim"),
    ("L2", TRACK,
     "if (covered && page->wire_count == 0) {",
     "if (covered && page->wire_count == 0 && !covered) {",
     "a page of a locked range is not wired when tracked"),
    ("L3", TRACK,
     "\t\tfresh->wired_mappings = 1;\n",
     "\t\tfresh->wired_mappings = 0;\n",
     "a copy on write does not count the wire on the new backing"),
    ("L4", TRACK,
     "\t\told->wired_mappings--;\n",
     "",
     "a copy on write leaves the wire on the old backing"),
    ("L5", TRACK,
     "old->queue_kind == VM_QUEUE_WIRED) {",
     "old->queue_kind == VM_QUEUE_WIRED && wired == 0) {",
     "a copy on write leaves the old backing on the wired list"),
    ("L6", TRACK,
     "\t\tbacking->wired_mappings--;\n\t\tpage->wire_count = 0;\n\t\tunwired = 1;",
     "\t\tpage->wire_count = 0;\n\t\tunwired = 1;",
     "an untracked mapping keeps its wire count"),
    ("L7", TRACK,
     "if (last_mapping || unwired)\n",
     "if (last_mapping || (unwired && last_mapping))\n",
     "the counters move only when the last mapping leaves"),
    ("L8", TRACK,
     "if ((backing->flags & VM_PAGE_TRACKED) == 0) {",
     "if ((backing->flags & VM_PAGE_TRACKED) == 0 ||\n\t    (backing->flags & VM_PAGE_SWAPPED) != 0) {",
     "a page on swap is not wired"),
    ("L9", TRACK,
     "if (backing->queue_kind == VM_QUEUE_RECLAIM) {\n\t\tvm_reclaim_queue_remove(backing);",
     "if (backing->queue_kind != VM_QUEUE_NONE) {\n\t\tvm_reclaim_queue_remove(backing);",
     "wiring moves a backing on swap to the wired list"),
    ("L10", RECLAIM,
     "\t\t\tif (!private_page_targets_source(backing, source_id))\n\t\t\t\tcontinue;\n",
     "\t\t\tif (!private_page_targets_source(backing, source_id))\n\t\t\t\tcontinue;\n"
     "\t\t\tif (backing->wired_mappings != 0) {\n"
     "\t\t\t\tmutex_unlock(&reclaim_lock);\n"
     "\t\t\t\tvm_metadata_leave();\n"
     "\t\t\t\treturn EIO;\n"
     "\t\t\t}\n",
     "a drain refuses a wired page on swap"),
    ("L11", "reclaim-internal.h",
     "\treturn class;\n",
     "\tif (wired_mappings != 0)\n\t\tclass |= VM_STAT_WIRED;\n\treturn class;\n",
     "a wired backing with no page in memory counts as wired"),
    ("V1", LOCK,
     "if (page != NULL && (page->flags & VM_MAPPING_BUSY) != 0)\n\t\treturn LOCK_STEP_WAIT;\n",
     "",
     "a busy mapping is read"),
    ("V2", LOCK,
     "if ((flags & (VM_PAGE_RESIDENT | VM_PAGE_BUSY)) == VM_PAGE_RESIDENT)",
     "if ((flags & VM_PAGE_RESIDENT) != 0)",
     "a page under I/O counts as done"),
    ("V3", LOCK,
     "if (!covered || region == NULL ||",
     "if (covered < 0 || region == NULL ||",
     "a fault failure after munlock fails the mlock"),
    ("V4", LOCK,
     "vm_lock_table_remove(&vm->lock_table, start, end, 1, &spare,\n\t\t    &freed);",
     "(void)spare;",
     "a failed mlock leaves its pending ranges"),
    ("V5", LOCK,
     "if (freed.pages != 0)\n\t\t\tvm_commit_unlock(freed.pages, freed.anon);",
     "if (freed.pages != 0)\n\t\t\t(void)freed.anon;",
     "a failed mlock keeps its charge"),
    ("V6", LOCK,
     "\t\tlock_unwire_range_locked(vm, start, end);\n\t}\n",
     "\t}\n",
     "a failed mlock keeps its wires"),
    ("V7", LOCK,
     "vm_lock_table_settle(&vm->lock_table, start, end);",
     "(void)0;",
     "a successful mlock leaves its ranges pending"),
    ("V8", LOCK,
     "\tgathered.byte_room = room;\n",
     "\troom += room < UINT64_MAX - PAGE_SIZE ? PAGE_SIZE : 0;\n\tgathered.byte_room = room;\n",
     "the lock limit lets one page more"),
    ("V9", LOCK,
     "\t    WAITQ_KILLABLE);\n",
     "\t    0);\n",
     "a wait cannot be cut by the end of the thread"),
    ("V10", LOCK,
     "if (fatal != SIGNAL_FATAL_NONE)\n\t\t\treturn EINTR;\n\n"
     "\t\tvm_metadata_enter();\n\t\trwlock_wlock(&vm->lock);\n\n\t\t/* Walks",
     "if (fatal != SIGNAL_FATAL_NONE && 0)\n\t\t\treturn EINTR;\n\n"
     "\t\tvm_metadata_enter();\n\t\trwlock_wlock(&vm->lock);\n\n\t\t/* Walks",
     "no end of the thread is seen between batches"),
    ("V11", LOCK,
     "if (!vm->lock_busy)\n",
     "if (vm->lock_busy >= 0)\n",
     "two mlocks of a space run at once"),
    ("V12", LOCK,
     "vm->lock_busy = 0;\n\tvmspace_fault_wake_locked(vm);",
     "vm->lock_busy = 0;",
     "waiting mlocks are not woken"),
    ("V13", LOCK,
     "vm->lock_busy = 0;\n",
     "vm->lock_busy = 0;\n\tvmspace_generation_advance_locked(vm);\n",
     "an mlock advances the generation"),
    ("V14", LOCK,
     "if (!covered)\n\t\tvm_page_unwire(page);",
     "if (covered >= 0)\n\t\tvm_page_unwire(page);",
     "a rollback takes wires other ranges hold"),
    ("U1", UNMAP,
     "\t/* What was unmapped is no longer locked. */\n\tvmspace_lock_forget_locked(vm, start, end, &lock_spare);\n",
     "",
     "an unmap leaves its ranges locked"),
    ("U2", UNMAP,
     "\t/* What was replaced is no longer locked. */\n\tvmspace_lock_forget_locked(vm, start, end, &lock_spare);\n",
     "",
     "a fixed mapping leaves the replaced ranges locked"),
    ("U3", UNMAP,
     "\t\tvmspace_lock_forget_locked(vm, new_end, old_end, &lock_spare);\n",
     "",
     "a shrunk break leaves its ranges locked"),
    ("U4", UNMAP,
     "\t\tvmspace_lock_forget_locked(vm, new_end, old_end, &lock_spare);\n"
     "\t\tkern_free(lock_spare);\n\n"
     "\t\t/* Gives back the commitment and the address space the break released. */\n"
     "\t\tdifference = old_end - new_end;\n"
     "\t\tvm_commit_release(difference);\n",
     "\t\t/* Gives back the commitment and the address space the break released. */\n"
     "\t\tdifference = old_end - new_end;\n"
     "\t\tvm_commit_release(difference);\n"
     "\t\tvmspace_lock_forget_locked(vm, new_end, old_end, &lock_spare);\n"
     "\t\tkern_free(lock_spare);\n",
     "a shrink returns commit before the locked pages are given back"),
    ("U5", "vmspace.c",
     "\tvmspace_lock_destroy(vm);\n",
     "",
     "the end of a space keeps its locked charge"),
    ("U6", UNMAP,
     "\terror = vmspace_lock_reserve_locked(vm, start, end, &lock_spare);\n"
     "\tif (error != 0)\n\t\treturn error;\n\n"
     "\t/* Splits the regions that straddle either end of the range. */\n"
     "\terror = split_range_ends(vm, start, end, NULL, &splits);\n"
     "\tif (error != 0) {\n\t\tkern_free(lock_spare);\n\t\treturn error;\n\t}\n",
     "\t/* Splits the regions that straddle either end of the range. */\n"
     "\terror = split_range_ends(vm, start, end, NULL, &splits);\n"
     "\tif (error != 0)\n\t\treturn error;\n"
     "\terror = vmspace_lock_reserve_locked(vm, start, end, &lock_spare);\n"
     "\tif (error != 0)\n\t\treturn error;\n",
     "an unmap splits before it has the lock record"),
    ("U7", UNMAP,
     "\t\terror = vmspace_lock_reserve_locked(vm, new_end, old_end,\n"
     "\t\t    &lock_spare);\n",
     "\t\tlock_spare = NULL;\n\t\terror = 0;\n",
     "a shrink does not reserve its lock record"),
    ("U8", LOCK,
     "\tif (!splits)\n\t\treturn 0;\n",
     "\tif (!splits)\n\t\treturn 0;\n"
     "\tif (vm->lock_table.count >= VM_LOCK_RANGES_MAX)\n\t\treturn ENOMEM;\n",
     "a full table refuses a removal from the middle"),
    ("U9", "vmspace-fork.c",
     "\tcopy->lock_limit = source->lock_limit;\n",
     "\tcopy->lock_limit = source->lock_limit;\n\tcopy->lock_table = source->lock_table;\n",
     "a fork copies the locked ranges"),
    ("U10", LOCK,
     "\t\t*charge = 2;\n",
     "\t\t*charge = 1;\n",
     "a private object page counts once"),
    ("U11", LOCK,
     "if ((region->flags & VM_REGION_SHARED) == 0 && region->commit_size != 0)",
     "if ((region->flags & VM_REGION_SHARED) != 0 || region->commit_size != 0)",
     "a shared page counts as anonymous commit"),
    ("U12", UNMAP,
     "\t/* Takes the record a locked range cut by the unmap would need. */\n",
     "\tif (vmspace_lock_covers(vm, start))\n\t\treturn EBUSY;\n\n"
     "\t/* Takes the record a locked range cut by the unmap would need. */\n",
     "an unmap of a locked page is refused"),
    ("U13", "vmspace-fork.c",
     "\tcopy->lock_limit = source->lock_limit;\n",
     "",
     "a fork does not copy the lock limit"),
    ("U14", LOCK,
     "\tkern_free(vm->lock_table.ranges);\n",
     "",
     "the end of a space keeps the room a refused mlock made"),
    ("U15", LOCK,
     "\tif (!exempt && gathered.bytes > room) {\n\t\terror = ENOMEM;\n",
     "\tif (!exempt && gathered.bytes > room) {\n"
     "\t\t(void)vm_lock_table_room(table, gathered.count);\n"
     "\t\terror = ENOMEM;\n",
     "a refusal by the lock limit makes room first"),
    ("U16", LOCK,
     "\t\tif (gathered->count > gathered->count_room ||\n"
     "\t\t    gathered->bytes > gathered->byte_room)\n\t\t\tcontinue;\n",
     "",
     "records are made past the room there is for them"),
    ("U17", LOCK,
     "\t\t    gathered->bytes > gathered->byte_room)\n\t\t\tcontinue;\n",
     "\t\t    gathered->bytes > gathered->byte_room)\n\t\t\treturn EAGAIN;\n",
     "the walk ends at once past the room"),
    ("U18", LOCK,
     "table->count + gathered.count > VM_LOCK_RANGES_MAX) {",
     "table->count > VM_LOCK_RANGES_MAX + 1U) {",
     "a range with records left unmade is taken"),
    ("U19", LOCK,
     "if (gathered.count != 0 &&\n\t    table->count",
     "if (table->count",
     "a table past the limit refuses what is already locked"),
    ("B1", UNMAP,
     "if (region->page_index != NULL && span < region->page_count) {\n\t\tfor (address = start;",
     "if (region->page_index != NULL && span > region->page_count) {\n\t\tfor (address = start;",
     "a small shrink of the break walks every page"),
    ("B2", UNMAP,
     "for (address = start; address < end; address += PAGE_SIZE) {\n\t\t\t/* Frees what is at",
     "for (address = start + PAGE_SIZE; address < end; address += PAGE_SIZE) {\n\t\t\t/* Frees what is at",
     "a small shrink leaves the first page of the tail"),
    ("B3", UNMAP,
     "for (address = start; address < end; address += PAGE_SIZE) {\n\t\t\t/* Frees what is at",
     "for (address = start; address + PAGE_SIZE < end; address += PAGE_SIZE) {\n\t\t\t/* Frees what is at",
     "a small shrink leaves the last page of the tail"),
    ("B4", UNMAP,
     "\t\tif (page->address >= start) {\n\t\t\tvmspace_region_page_unlink(region, page);\n\t\t\tfree_vm_page(",
     "\t\tif (page->address > start) {\n\t\t\tvmspace_region_page_unlink(region, page);\n\t\t\tfree_vm_page(",
     "a large shrink leaves the first page of the tail"),
    ("B5", UNMAP,
     "\t\tunmapped = hal_space_unmap(vm->space, (void *)address, chunk);\n",
     "\t\tunmapped = HAL_OK;\n",
     "a shrink leaves the hardware mapping"),
    ("F1", FAULT,
     "\t\tif (waited != 0)\n\t\t\treturn 0;\n",
     "\t\tif (waited != 0)\n\t\t\treturn error;\n",
     "a user fault reports ENOMEM when its wait ends"),
    ("F2", FAULT,
     "\t/* Succeeded in naming the failure: the access cannot be served. */\n\treturn EFAULT;",
     "\t/* Succeeded in naming the failure: the access cannot be served. */\n\treturn ENOMEM;",
     "every failed map is taken for a lack of memory"),
    ("F3", FAULT,
     "thread->vm_fault_active = active;",
     "thread->vm_fault_active = active & 0U;",
     "a fault leaves the thread unmarked rather than as it was"),
    ("F4", FAULT,
     "thread->vm_fault_active = 1;",
     "thread->vm_fault_active = active;",
     "a fault does not mark the thread"),
    ("F5", FAULT,
     "\t\tdone += (size_t)count;\n",
     "\t\tdone += (size_t)count;\n\t\tbreak;\n",
     "a short file read is not read on"),
    ("F6", FAULT,
     "\tif (count == -(ssize_t)ENOMEM)\n\t\treturn ENOMEM;\n",
     "",
     "a file read short of memory is reported as a device error"),
    ("C2", RECLAIM,
     "\t/* Nothing could be taken. */\n",
     "\t(void)waitq_sleep(&free_waitq, &pageout_lock, 0, 0, 0);\n"
     "\n\t/* Nothing could be taken. */\n",
     "a frame allocation sleeps with what its caller holds"),
    ("C3", RECLAIM,
     "error = vm_reclaim_direct(avoid);",
     "error = ((void)avoid, vm_reclaim_one());",
     "a frame allocation may write back a file's page"),
    ("C4", RECLAIM,
     "owned = vm_metadata_owned();\n\tif (owned) {",
     "owned = vm_metadata_owned();\n\tif (owned && 0) {",
     "a caller inside the metadata lock reclaims"),
    ("C5", RECLAIM,
     "\t\tif (backing->queue_kind == VM_QUEUE_RECLAIM) {\n"
     "\t\t\tvm_reclaim_queue_remove(backing);\n",
     "\t\tif (backing->queue_kind == VM_QUEUE_RECLAIM && 0) {\n"
     "\t\t\tvm_reclaim_queue_remove(backing);\n",
     "a page that could not be written is taken again at once"),
    ("C6", PRIVATE,
     "if (owned || ending)",
     "if (owned || (ending && 0))",
     "an ending thread stops at the floor of the frames"),
    ("C7", RECLAIM,
     "if (thread != NULL && thread->vm_exit_deadline != 0) {",
     "if (thread != NULL && thread->vm_exit_deadline != 0 && 0) {",
     "an ending thread does not try below the reserve"),
    ("D1", RECLAIM,
     "result = vm_reclaim_private_one(NULL);\n\t\tif (result == 0)\n\t\t\treturn 0;\n",
     "result = vm_reclaim_private_one(NULL);\n\t\tif (result == 0)\n\t\t\treturn 0;\n"
     "\t\tif (result != EAGAIN)\n\t\t\treturn result;\n",
     "a failed write to swap leaves the object pages alone"),
    ("D6", RECLAIM,
     "if (!storable && (state_class & VM_STAT_DIRTY) != 0) {",
     "if (!storable && (state_class & VM_STAT_DIRTY) != 0 && 0) {",
     "a page that cannot be written out is unmapped"),
    ("D11", RECLAIM,
     "limit = VM_RECLAIM_SCAN_NOSWAP;",
     "limit = VM_RECLAIM_SCAN_MAX;",
     "a walk without swap is as long as one with it"),
    ("D12", RECLAIM,
     "if (!storable) {\n\t\t\tvm_reclaim_queue_remove(backing);",
     "if (!storable && 0) {\n\t\t\tvm_reclaim_queue_remove(backing);",
     "pinned pages at the old end fill every short walk"),
    ("O1", LOCK,
     "record->object = region->object;",
     "record->object = NULL;",
     "a locked range marks no page of its object"),
    ("O2", LOCK,
     "record->offset = (uint64_t)region->file_offset +\n\t\t\t    (position - region->start);",
     "record->offset = (uint64_t)\n\t\t\t    (position - region->start);",
     "a mapping from inside a file marks the pages from its start"),
    ("O3", LOCK,
     "record->offset = (uint64_t)region->file_offset +\n\t\t\t    (position - region->start);",
     "record->offset = (uint64_t)region->file_offset;",
     "a range from inside a mapping marks the pages from its start"),
    ("O4", LOCK,
     "\terror = lock_count_objects(vm, first, past);\n\tif (error == 0)\n"
     "\t\terror = lock_populate(vm, first, past);\n",
     "\terror = lock_populate(vm, first, past);\n\tif (error == 0)\n"
     "\t\terror = lock_count_objects(vm, first, past);\n",
     "the pages are read in before the cached ones are marked"),
    ("O5", LOCK,
     "if (fatal != SIGNAL_FATAL_NONE)\n\t\t\treturn EINTR;\n\n"
     "\t\tvm_metadata_enter();\n\t\trwlock_wlock(&vm->lock);\n\n\t\t/* Steps",
     "if (fatal != SIGNAL_FATAL_NONE && 0)\n\t\t\treturn EINTR;\n\n"
     "\t\tvm_metadata_enter();\n\t\trwlock_wlock(&vm->lock);\n\n\t\t/* Steps",
     "no end of the thread is seen while pages are marked"),
    ("O6", LOCK,
     "vm_object_lock_extend(range);\n\t\t\t\tbreak;\n",
     "vm_object_lock_extend(range);\n",
     "all pages of a range are marked in one hold of the locks"),
    ("O7", LOCK,
     "range->counted < range->size",
     "range->counted == 0",
     "only the first batch of a range is marked"),
    ("O8", MAP,
     "if (locked)\n\t\t\treturn EBUSY;",
     "if (locked && 0)\n\t\t\treturn EBUSY;",
     "an invalidation of a locked range is not refused"),
    ("O9", MAP,
     "locked = vmspace_lock_overlaps(vm, start, end);",
     "locked = vmspace_lock_covers(vm, start);",
     "only the first page of an invalidation is asked about"),
    ("O10", LOCK,
     "if (range == NULL || range->start >= end)\n\t\treturn 0;",
     "if (range == NULL || range->start > end)\n\t\treturn 0;",
     "a range that only touches a locked one is refused"),
    ("O11", LOCK,
     "if (range == NULL || range->start >= end)\n\t\treturn 0;",
     "if (range == NULL || range->start >= end ||\n\t    (range->flags & VM_LOCK_RANGE_PENDING) != 0)\n\t\treturn 0;",
     "a range still being locked is not refused"),
    ("D13", RECLAIM,
     "if (clean == 0)\n\t\t\treturn EAGAIN;",
     "if (clean == 0 && 0)\n\t\t\treturn EAGAIN;",
     "the queue is walked with nothing that could be given back"),
]


def run_one(entry):
    ident, name, old, new, what = entry
    tree = os.path.join(work, ident)
    shutil.copytree(os.path.join(root, VM), os.path.join(tree, VM),
                    dirs_exist_ok=True)
    for extra in EXTRA:
        os.makedirs(os.path.join(tree, os.path.dirname(extra)), exist_ok=True)
        shutil.copy(os.path.join(root, extra), os.path.join(tree, extra))
    with open(os.path.join(root, VM, name)) as stream:
        text = stream.read()
    count = text.count(old)
    if count != 1:
        return False, "%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what)
    with open(os.path.join(tree, VM, name), "w") as stream:
        stream.write(text.replace(old, new, 1))
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/vmspace-lock-host-test.sh"),
         os.path.join(tree, "work")],
        env=dict(os.environ, TREE=tree, VARIANTS="plain"),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        timeout=3600)
    if "BUILD FAILED" in run.stdout:
        return False, "%s: DID NOT BUILD -- %s" % (ident, what)
    failing = [line.split()[1].rstrip(":") for line in run.stdout.splitlines()
               if ": FAIL (status" in line]
    if run.returncode == 0 or not failing:
        return False, "%s: SURVIVED -- %s" % (ident, what)
    return True, "%s: KILLED -- %s [%s]" % (ident, what, " ".join(failing))


wanted = os.environ.get("MUTANTS", "").split()
chosen = [entry for entry in MUTATIONS if not wanted or entry[0] in wanted]
jobs = int(os.environ.get("JOBS", "4"))
bad = 0
with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
    for killed, line in pool.map(run_one, chosen):
        print(line, flush=True)
        if not killed:
            bad += 1

print("%d of %d mutations killed" % (len(chosen) - bad, len(chosen)))
sys.exit(1 if bad else 0)
PYEOF
