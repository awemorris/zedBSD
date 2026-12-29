#!/bin/sh
# Mutation check of tests/vm-object-sync-host-test.c, and of what
# tests/vm-object-put-host-test.c checks of the barrier an object owes.
#
#   sh tests/vm-object-sync-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm/object-sync.c,
# object-content.c or object.c; the test must FAIL for it (the copy is passed
# to the test script as TREE).
# Prints `Sn: KILLED` or `Sn: SURVIVED` and exits 1 if any mutation survived,
# did not build or did not apply exactly once.  Nothing is removed: without a
# WORKDIR a new directory is made under build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-object-sync-mut.XXXXXX")}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
SYNC = "src/kern/vm/object-sync.c"
CONTENT = "src/kern/vm/object-content.c"
OBJECT = "src/kern/vm/object.c"
TEST = "tests/vm-object-sync-host-test"
PUT_TEST = "tests/vm-object-put-host-test"

GIVE_UP = "if (first_error == EROFS && (page->flags & VM_OBJECT_PAGE_DIRTY) != 0) {"
TIMED = "\t\t\t\t*written_end = position;\n"
SETTLE = "if (error == EROFS &&\n\t\t    recorded &&\n\t\t    given_up)"
HELD = "\t\t\tif (page->hold_count != page->pin_count) {\n"

# (id, source file, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("S1", SYNC, GIVE_UP,
     "if (0) {",
     "a stopped volume's pages are given up a run at a time"),
    ("S2", SYNC, GIVE_UP,
     "if (first_error != 0 && (page->flags & VM_OBJECT_PAGE_DIRTY) != 0) {",
     "any failure gives every page up at once"),
    ("S3", SYNC, GIVE_UP,
     "if (first_error == EROFS) {",
     "a clean page is counted as failed"),
    ("S4", SYNC, "\t\t\tpage->write_failures = VM_OBJECT_WRITE_FAILURES_MAX;\n",
     "",
     "a stopped volume's pages are tried three times"),
    ("S5", SYNC, SETTLE,
     "if (error == EROFS && recorded && given_up && 0)",
     "the mount's sync fails for the old failure for ever"),
    ("S6", SYNC, SETTLE,
     "if (error == EROFS && recorded && given_up >= 0)",
     "bytes whose barrier was refused are called durable"),
    ("S7", SYNC, SETTLE,
     "if (error == EROFS && recorded >= 0 && given_up)",
     "a file's sync stops reporting that the volume stopped"),
    ("S8", SYNC, SETTLE,
     "if (recorded && given_up)",
     "a device that does not flush is not reported"),
    ("S9", SYNC, "MS_SYNC | VM_OBJECT_SYNC_RECORDED, NULL);",
     "MS_SYNC, NULL);",
     "the mount's sync does not say it reads the record"),
    ("S10", SYNC, " &&\n\t\t\t    error != ENXIO)",
     ")",
     "a device that recovers its queues counts as a failure"),
    ("S11", SYNC, "\t    object->dirty_pages == NULL &&\n",
     "",
     "a page stored into behind the pass is taken for given up"),
    ("S12", SYNC, "\t\tobject->lost_error = recorded_error;\n",
     "\t\tobject->lost_error = 0;\n",
     "a loss is not kept for the mapping"),
    ("S13", SYNC, "\tif (error == 0)\n\t\terror = lost;\n",
     "",
     "an msync() takes the loss and does not tell of it"),
    ("S14", SYNC, "\tif (error == 0 || error == lost)\n\t\tobject->lost_error = 0;\n",
     "\tobject->lost_error = 0;\n",
     "an msync() that fails for another reason forgets the loss"),
    ("S15", SYNC, "if (dropped != 0 && object->store_mapped != 0)",
     "if (dropped != 0)",
     "a loss from before a mapping is told to it"),
    ("S16", SYNC, "if (error != EIO && error != EFBIG &&\n",
     "if (error != 0 &&\n",
     "a bad run keeps the ones behind it from the disk"),
    ("S17", SYNC, "if (error != EIO && error != EFBIG &&\n",
     "if (error != EIO && error != EFBIG && error != ETIMEDOUT &&\n",
     "a device that does not answer is tried on and on"),
    ("S18", SYNC, "if (failing_ms >= failing_limit_ms) {",
     "if (failing_ms > UINT64_MAX - failing_limit_ms) {",
     "slow failures are never cut short"),
    ("S19", SYNC, "barrier ? VM_OBJECT_SYNC_FAILING_MS : VM_OBJECT_SYNC_FAILING_BRIEF_MS",
     "VM_OBJECT_SYNC_FAILING_MS",
     "a background pass spends as long on failures as a sync"),
    ("S20", SYNC, "if (first_error == 0 || error == EROFS)",
     "if (first_error == 0)",
     "a volume that stops after another failure is not given up"),
    ("S21", SYNC, "if (first_error == 0 || error == EROFS)",
     "if (error != 0)",
     "a failure that passes hides the one before it"),
    ("S22", SYNC, "(page);\n\t\t\tpage->write_failures = 0;\n\t\t\tpage->write_limit = 0;\n\n\t\t\t/* No barrier covers this write: the next msync() waits for one. */\n\t\t\tif (!durable)",
     "(page);\n\t\t\tpage->write_limit = 0;\n\n\t\t\tif (!durable)",
     "failures that are not in a row are counted as if they were"),
    ("S23", SYNC, "if (error != EIO && error != EFBIG &&\n",
     "if (error != EIO && error != EFBIG && error != ENOSPC &&\n",
     "a volume without room is tried on and on"),
    ("S24", SYNC, "if (error != EIO && error != EFBIG &&\n",
     "if (error != EIO && error != EFBIG && error != EDQUOT &&\n",
     "a user without quota is tried on and on"),
    ("S25", SYNC, "if ((first_error == 0 || (uint64_t)page->offset < written_end) &&",
     "if (first_error == 0 &&",
     "a failure keeps the pages that were written to write again"),
    ("S26", SYNC, " &&\n\t\t    (page->flags & VM_OBJECT_PAGE_WRITE_FAILED) == 0 &&",
     " &&",
     "a page that was not written is called clean"),
    ("S27", SYNC, TIMED,
     "",
     "pages a pass cut short did not come to are called clean"),
    ("S28", SYNC, "\t\t\t\t*written_end = 0;\n",
     "\t\t\t\t*written_end = batch_start;\n",
     "a pass a full volume ends lets go of what it wrote"),
    ("S29", SYNC, "\t\t\tfirst_error = error;\n\t\t\twritten_end = 0;\n",
     "\t\t\tfirst_error = error;\n",
     "pages whose barrier failed are called clean"),
    ("S30", SYNC, "\tif (resize_owner)\n\t\twritten_end = 0;\n",
     "",
     "a resize that fails lets go of pages"),
    ("S31", SYNC, "retry_writeback) && first_error == 0) {",
     "retry_writeback)) {",
     "a pass that failed asks for the barrier"),
    ("S32", SYNC, "object->writeback_error != 0)\n\t\tgiven_up = 1;",
     "object->writeback_error == EROFS)\n\t\tgiven_up = 1;",
     "a stopped volume keeps the mount's sync failing for another old failure"),
    ("S34", SYNC, "error = run_barrier(object, file);",
     "error = run_barrier(object, file);\n\tsettling = object->unsettled;",
     "an msync() notes what its barrier covers after the barrier"),
    ("S35", SYNC, "\tif (error == 0) {\n\t\t/* Never goes back",
     "\tif (object->settled < settling)\n\t\tobject->settled = settling;\n\tif (error == 0) {\n\t\t/* Never goes back",
     "a barrier that failed settles"),
    ("S36", SYNC, "\t\tif (object->settled < settling)\n\t\t\tobject->settled = settling;\n",
     "\t\tobject->settled = settling;\n",
     "what is settled may go back"),
    ("S37", SYNC, "as fsync() does. */\n\t\trecord_failure(object, error);",
     "as fsync() does. */\n\t\t(void)error;",
     "a failed barrier of an msync() is not recorded"),
    ("S38", SYNC, "as fsync() does. */\n\t\trecord_failure(object, error);",
     "as fsync() does. */\n\t\tvm_object_record_writeback_error_locked(object, error);",
     "a failed barrier of an msync() stays with the object"),
    ("S39", SYNC, "\tif (file == NULL)\n\t\tfile = object->file;\n",
     "\tif (file == NULL)\n\t\treturn EACCES;\n",
     "an object nothing writes has no file to settle through"),
    ("S40", SYNC, "if (error == 0 && (flags & MS_SYNC) != 0)",
     "if (error == 0)",
     "MS_ASYNC waits for the barrier as well"),
    ("S41", SYNC, "if (error == 0 && (flags & MS_SYNC) != 0)\n\t\terror =",
     "if ((flags & MS_SYNC) != 0 && settle_written(object) != 0 && error == 0)\n\t\terror =",
     "an msync() whose pass failed settles"),
    ("S42", SYNC, "\t\t\tif (!durable)\n\t\t\t\tobject->unsettled++;\n",
     "",
     "a pass does not count the pages it cleans without a barrier"),
    ("S43", SYNC, "\t\t\tif (!durable)\n\t\t\t\tobject->unsettled++;\n",
     "\t\t\tobject->unsettled++;\n",
     "a pass counts the pages its barrier covered"),
    ("S44", SYNC, "if (durable && object->settled < settling)",
     "if (durable && object->settled > settling)",
     "a pass's barrier settles nothing"),
    ("S45", SYNC, "resize_owner, resize_target, NULL, 0);\n\tif (error != 0)",
     "resize_owner, resize_target, NULL, 0);\n\tif (error == 0)\n\t\terror = settle_written(object);\n\tif (error != 0)",
     "every sync of a range settles"),
    ("S46", SYNC, "given_up)\n\t\t\terror = 0;",
     "given_up) {\n\t\t\terror = 0;\n\t\t\tdurable = 1;\n\t\t}",
     "a barrier a stopped volume refused settles"),
    ("S47", CONTENT, "object->unsettled++;\n",
     "",
     "the write a change of contents makes first is not counted"),
    ("S48", SYNC, "spin_unlock_irqrestore(&object->lock, irq);\n\n\t/* Reports why the bytes may not be durable. */\n\tif (error != 0)\n\t\treturn error;\n",
     "spin_unlock_irqrestore(&object->lock, irq);\n",
     "an msync() does not tell that its barrier failed"),
    ("S49", SYNC, "} else if (error != EINVAL &&\n\t    error != EBADF &&\n\t    error != EOPNOTSUPP) {",
     "} else {",
     "a barrier a file does not offer counts as a failure of the storage"),
    ("S50", SYNC, HELD,
     HELD.replace("(page", "((!resize_owner && (flags & MS_INVALIDATE) != 0 && page->pin_count != 0) || page"),
     "an invalidating sync waits for a pin"),
    ("S51", SYNC, HELD,
     HELD.replace("page->pin_count", "0"),
     "every sync waits for a pin"),
    ("S52", SYNC, HELD,
     "\t\t\tif (0) {\n",
     "a page a fault holds is taken"),
    ("S53", SYNC, HELD,
     "\t\t\tif ((flags & MS_INVALIDATE) != 0 && page->pin_count != 0)\n\t\t\t\tcontinue;\n" + HELD,
     "a pinned page is passed by, with its bytes unwritten"),
    ("S54", SYNC, "\t\t\tif (page->pin_count != 0)\n\t\t\t\tcontinue;\n",
     "",
     "a pinned page is dropped from under its pin"),
    ("S55", SYNC, "\t\t\tif (page->pin_count != 0)\n\t\t\t\tcontinue;\n",
     "\t\t\tcontinue;\n",
     "a page nothing pins stays cached"),
    ("S56", SYNC, "\tlimit = page->write_limit;\n\tif (limit == 0)\n",
     "\tlimit = page->write_limit;\n\tif (1)\n",
     "a page that failed is written in the whole batch again"),
    ("S57", SYNC, "\t\t    page->write_limit != first->write_limit ||\n",
     "",
     "a run of the page cache takes pages of another limit"),
    ("S58", SYNC, "\t\t\t    page->write_limit != narrowed ||\n",
     "\t\t\t    (page->write_limit != narrowed && narrowed == 0xffffU) ||\n",
     "a batch through the file takes pages of another limit"),
    ("S59", SYNC, "run > VM_OBJECT_WRITE_NARROW_FAILURES && limit < most;",
     "run > VM_OBJECT_WRITE_RUN_PAGES && limit < most;",
     "batches that keep failing never grow"),
    ("S60", SYNC, "\tfirst_error = 0;\n\tfailing_ms = 0;\n",
     "\tfirst_error = 0;\n\tfailing_ms = 0;\n\tobject->write_fail_run = 0;\n",
     "the count of failed smaller writes starts again at each pass"),
    ("S61", SYNC, "\t\t\tobject->write_fail_run = 0;\n\t\t\tspin_unlock_irqrestore",
     "\t\t\tspin_unlock_irqrestore",
     "a batch that was written does not end the run of failures"),
    ("S62", SYNC, "narrow = error == EIO || error == EFBIG;",
     "narrow = error != 0;",
     "a volume without room is narrowed as well"),
    ("S63", SYNC, "\t\tif (!narrow)\n\t\t\tpage->write_limit = 0;\n",
     "\t\tif (!narrow)\n\t\t\tcontinue;\n",
     "a failure that is not of the bytes keeps the limit"),
    ("S64", SYNC, "\t\t\tpage->write_failures = 0;\n\t\t\tpage->write_limit = 0;\n\n\t\t\t/* No barrier",
     "\t\t\tpage->write_failures = 0;\n\n\t\t\t/* No barrier",
     "a page that was written keeps its limit"),
    ("S65", SYNC, "\t\t\t\tpage->write_limit = 0;\n\t\t\t\tdropped++;\n",
     "\t\t\t\tdropped++;\n",
     "a page that was given up keeps its limit"),
    ("S66", SYNC, "\tif (object->dirty_pages == NULL)\n\t\tobject->write_fail_run = 0;\n",
     "",
     "an object with nothing left to write keeps its run of failures"),
    ("S67", SYNC, "\tlimit = 1;\n\tif ((end - start)",
     "\tlimit = VM_OBJECT_WRITE_NARROW_PAGES;\n\tif ((end - start)",
     "a failed batch of 16 pages or less is not narrowed"),
    ("S68", SYNC, "\t\tlimit = VM_OBJECT_WRITE_NARROW_PAGES;\n",
     "\t\tlimit = 1;\n",
     "a large failed batch goes straight to single pages"),
    ("S69", CONTENT, "\t\t\tpage->write_failures = 0;\n\t\t\tpage->write_limit = 0;\n",
     "\t\t\tpage->write_limit = 0;\n",
     "the write a change of contents makes keeps the count of failures"),
    ("S70", CONTENT, "\t\t\tpage->write_failures = 0;\n\t\t\tpage->write_limit = 0;\n",
     "\t\t\tpage->write_failures = 0;\n",
     "the write a change of contents makes keeps the limit"),
    ("S71", SYNC, "\t\t\t    error != ETIMEDOUT &&\n",
     "",
     "a device that does not answer is counted and narrows"),
    ("S72", OBJECT, "\t\tobject->inode->i_vm_unsettled = 1;\n",
     "\t\tobject->inode->i_vm_unsettled = 0;\n",
     "the barrier an object owes is lost with the object"),
    ("S73", OBJECT, "if (object->settled < object->unsettled)",
     "if (object->settled <= object->unsettled)",
     "an object that owes nothing leaves a barrier to the next one"),
    ("S74", OBJECT, "\t\tobject->unsettled = 1;\n",
     "",
     "the next object does not take the barrier over"),
    ("S75", OBJECT, "\t\tinode->i_vm_unsettled = 0;\n",
     "",
     "a barrier that was made is owed again by the next object"),
    ("S76", OBJECT, "\tobject->generation = 1;\n\tobject->inode = inode;\n\n\t/* An optional",
     "\tobject->generation = 1;\n\tobject->inode = inode;\n"
     "\tobject->unsettled = inode->i_vm_unsettled;\n"
     "\tinode->i_vm_unsettled = 0;\n\n\t/* An optional",
     "an object that is never published takes the barrier with it"),
    ("S77", SYNC, "rest = file_io_transfer(io, (void *)((const char *)buffer + count), length - (size_t)count);",
     "rest = 0;",
     "a short write is not made again"),
    ("S78", SYNC, "(void *)((const char *)buffer + count), length - (size_t)count);",
     "(void *)buffer, length - (size_t)count);",
     "the rest is taken from the start of the bytes"),
    ("S79", SYNC, "\trest = file_io_transfer(io,",
     "\tio->offset += count;\n\trest = file_io_transfer(io,",
     "the offset is stepped past the first bytes twice"),
    ("S80", SYNC, "if (count == 0)\n\t\treturn -EIO;",
     "if (count == 0)\n\t\treturn -ENOSPC;",
     "a write that takes nothing is called a full volume"),
    ("S81", SYNC, "if (rest != (ssize_t)length - count)",
     "if (rest == 0)",
     "a second short write passes as a whole one"),
    ("S82", SYNC, "count = transfer_whole(&io, hal_pmem_to_kernel(page->pmem.paddr), length);",
     "count = file_io_transfer(&io, (void *)hal_pmem_to_kernel(page->pmem.paddr), length);",
     "a page written alone is not finished"),
    ("S83", SYNC, "count = transfer_whole(io, buffer, length);",
     "count = file_io_transfer(io, (void *)buffer, length);",
     "a page of a run is not finished"),
    ("S84", SYNC, "count = transfer_whole(&io, scratch, bytes);",
     "count = file_io_transfer(&io, scratch, bytes);\n\t\tif (count >= 0 && count != (ssize_t)bytes)\n\t\t\tcount = -EIO;",
     "a batch of a pass is not finished"),
    ("S85", SYNC, "\t\t\tpartly = 1;\n",
     "\t\t\tpartly = 0;\n",
     "a batch taken in part is not narrowed"),
    ("S86", SYNC, "!(partly && (error == ENOSPC || error == EDQUOT))",
     "1",
     "a pass ends at a batch taken in part before the room ran out"),
    ("S87", SYNC, "!(partly && (error == ENOSPC || error == EDQUOT))",
     "!partly",
     "a pass goes on past a batch with no mark of a failure, and cleans it"),
    ("S88", SYNC, " &&\n\t\t\t\t\t    (object->flags & VM_OBJECT_RETAINED_WRITEBACK) == 0)",
     ")",
     "a background pass leaves a retained object with nothing dirty"),
    ("S89", CONTENT, "\t\tif (error == ENOMEM) {\n",
     "\t\tif (error == ENOMEM && done == 0) {\n",
     "a read that copied a page does not wait for the next one"),
    ("S90", SYNC, "if (background && first_error == ENOMEM)",
     "if (background)",
     "a background write-back records no failure at all"),
    ("S91", SYNC, "if (background && first_error == ENOMEM)",
     "if ((background || 1) && first_error == ENOMEM)",
     "a sync somebody waits for records no lack of memory"),
    ("S92", SYNC, "MS_SYNC | VM_OBJECT_SYNC_NO_BARRIER | VM_OBJECT_SYNC_TRY |\n\t    VM_OBJECT_SYNC_BACKGROUND, &busy);",
     "MS_SYNC | VM_OBJECT_SYNC_NO_BARRIER | VM_OBJECT_SYNC_TRY, &busy);",
     "the writer in the background records a lack of memory"),
    ("S93", SYNC, "flags = MS_SYNC | VM_OBJECT_SYNC_NO_BARRIER | VM_OBJECT_SYNC_BACKGROUND;",
     "flags = MS_SYNC | VM_OBJECT_SYNC_NO_BARRIER;",
     "a journal's ordered data records a lack of memory"),
    ("S94", SYNC, "MS_SYNC | VM_OBJECT_SYNC_BACKGROUND);",
     "MS_SYNC);",
     "the reaper's sync records a lack of memory"),
    ("S95", SYNC, "if (unrecorded)\n\t\tvm_object_sync_inode_end_unrecorded",
     "if (unrecorded && 0)\n\t\tvm_object_sync_inode_end_unrecorded",
     "the reaper's sync that ran short settles with a record"),
    ("S96", SYNC, "if (first_error == 0 || error == EROFS)\n\t\t\t\tfirst_error = error;",
     "first_error = error;",
     "a lack of memory after a failure of the bytes takes its place"),
    ("S97", OBJECT, "if (record)\n\t\t\trecorded_error = error;",
     "recorded_error = error + (record & 0);",
     "an object kept after an unrecorded failure records it"),
    ("S98", SYNC, "\tif (passes)\n\t\treturn;\n\n\t/* A kernel without the records",
     "\tif (passes && 0)\n\t\treturn;\n\n\t/* A kernel without the records",
     "record_failure records passing errors"),
    ("S99", SYNC, "\t\tif (first_error == 0 || passes || unrecorded) {\n\t\t\trecorded_error = EIO;\n\t\t\tunrecorded = 0;\n\t\t}",
     "\t\tif (0 && (first_error == 0 || passes || unrecorded)) {\n\t\t\trecorded_error = EIO;\n\t\t\tunrecorded = 0;\n\t\t}",
     "a dropped dirty page under a passing error fails to record EIO"),
]

bad = 0
for ident, source, old, new, what in MUTATIONS:
    tree = os.path.join(work, ident)
    os.makedirs(os.path.join(tree, "src/kern/vm"), exist_ok=True)
    os.makedirs(os.path.join(tree, "tests"), exist_ok=True)
    for name in os.listdir(os.path.join(root, "src/kern/vm")):
        if name.endswith(".h"):
            shutil.copy(os.path.join(root, "src/kern/vm", name),
                        os.path.join(tree, "src/kern/vm", name))
    test = PUT_TEST if source == OBJECT else TEST
    shutil.copy(os.path.join(root, test + ".c"), os.path.join(tree, test + ".c"))
    for name in (SYNC, CONTENT, OBJECT):
        shutil.copy(os.path.join(root, name), os.path.join(tree, name))
    with open(os.path.join(root, source)) as stream:
        text = stream.read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    with open(os.path.join(tree, source), "w") as stream:
        stream.write(text.replace(old, new, 1))
    run = subprocess.run(
        ["sh", os.path.join(root, test + ".sh"),
         os.path.join(tree, "work")],
        env=dict(os.environ, TREE=tree), stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, timeout=300)
    if run.returncode == 0:
        print("%s: SURVIVED -- %s" % (ident, what))
        bad += 1
    elif "BUILD FAILED" in run.stdout:
        print("%s: DID NOT BUILD -- %s" % (ident, what))
        bad += 1
    else:
        print("%s: KILLED -- %s" % (ident, what))

print("%d of %d mutations killed" % (len(MUTATIONS) - bad, len(MUTATIONS)))
sys.exit(1 if bad else 0)
PYEOF
