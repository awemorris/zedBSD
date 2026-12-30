/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs, on the host, the way src/kern/vfs/file.c cuts a file back after a
 * write that had its blocks allocated and then failed.
 *
 * The kernel source is included into this file, so file_io_allocation_undo()
 * runs as it is built; the file system's truncate and the log are replaced
 * here.  The rest of file.c is in the object file too; it is not called, and
 * the linker drops it with --gc-sections.
 *
 * A cut the file system refuses leaves the blocks it has, so the file must
 * end where it did before the write all the same: no block the write never
 * filled may lie inside it.  A write that stopped short of its allocation
 * leaves the file at what it wrote.
 *
 * Build and run it with tests/file-allocation-undo-host-test.sh.  The last
 * line is "file-allocation-undo-host-test: PASS".
 */

#include "../src/kern/vfs/file.c"

int printf(const char *, ...);
void abort(void);

#define CHECK(condition) do { if (!(condition)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); abort(); } } while (0)

static int test_truncate(struct inode *inode, off_t size);

/* What the file system's truncate answers, what it was asked for, and the lines logged. */
static int truncate_answer;
static off_t truncate_asked;
static unsigned lines_logged;

static const struct inode_ops test_ops = {
	.truncate = test_truncate
};

int
main(
	void)
{
	static struct inode victim;
	static struct file_io io;
	off_t end;
	int cut;

	victim.i_op = &test_ops;
	io.content_inode = &victim;

	/* A cut that fails: the file still ends where it did before the write. */
	truncate_answer = ENOMEM;
	victim.i_size = 12345;
	file_io_allocation_undo(&io, 4096);
	CHECK(truncate_asked == 4096);
	CHECK(victim.i_size == 4096);
	CHECK(lines_logged == 1U);

	/* A size already below the old end is not raised. */
	victim.i_size = 100;
	file_io_allocation_undo(&io, 4096);
	CHECK(victim.i_size == 100);
	CHECK(lines_logged == 2U);

	/* A cut that works leaves what the file system made of the file. */
	truncate_answer = 0;
	victim.i_size = 12345;
	file_io_allocation_undo(&io, 4096);
	CHECK(victim.i_size == 4096);
	CHECK(lines_logged == 2U);

	/* A write that stopped short ends the file at what it wrote. */
	victim.i_size = 12345;
	end = 4096;
	cut = file_io_allocation_short(&io, &end, 5000);
	CHECK(cut == 1 && end == 5000 && victim.i_size == 5000);

	/* One that stopped inside the old file leaves the old end. */
	victim.i_size = 12345;
	end = 4096;
	cut = file_io_allocation_short(&io, &end, 1000);
	CHECK(cut == 1 && end == 4096 && victim.i_size == 4096);

	/* A file that did not grow is not cut. */
	end = 4096;
	cut = file_io_allocation_short(&io, &end, 1000);
	CHECK(cut == 0 && victim.i_size == 4096);

	printf("file-allocation-undo-host-test: PASS\n");
	return 0;
}

/* The file system's truncate: it cuts the file only when it can. */
static int
test_truncate(
	struct inode *inode,
	off_t size)
{
	truncate_asked = size;
	if (truncate_answer != 0)
		return truncate_answer;
	inode->i_size = size;
	return 0;
}

/* Counts the lines the kernel logs. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
	lines_logged++;
}
