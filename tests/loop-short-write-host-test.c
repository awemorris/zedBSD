/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs a loop device's reads and writes on the host, over a backing file that
 * moves only a part of the bytes or refuses them.
 *
 * The kernel source src/kern/block/loop.c is included into this file, so that
 * loop_submit() runs as it is built, over an attached loop device this file
 * lays out by hand.  The backing file is a stub that gives each transfer the
 * answer a case chooses; only what loop_submit() reaches is stubbed, and the
 * rest of the source is left out at link time.
 *
 * It checks that:
 *   - a write that moved a part of the bytes is made once more for the rest,
 *     from where it stopped, and the bio gets the bytes of both;
 *   - the error of the second write (a full volume, a spent quota) is the one
 *     told, and EIO when it is short as well or moves nothing;
 *   - a write that moved nothing is not made again;
 *   - a short read is EIO and is not made again;
 *   - a device that is being detached still takes a bio, and one that is not
 *     attached takes none.
 *
 * Build and run it with tests/loop-short-write-host-test.sh.  The last line is
 * "loop-short-write-host-test: PASS".
 */

#include "../src/kern/block/loop.c"

int printf(const char *, ...);
void exit(int);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			exit(1);					\
		}							\
	} while (0)

/* The sector the bios of the test start at, their length in sectors, and where that is in bytes. */
#define FIRST_SECTOR	3U
#define SECTORS		4U
#define FIRST_BYTE	(FIRST_SECTOR * LOOP_SECTOR_SIZE)
#define BIO_BYTES	(SECTORS * LOOP_SECTOR_SIZE)

/* The device's disk and backing file, and the bio in flight with its data. */
static struct disk disk;
static struct file backing;
static struct bio bio;
static char data[BIO_BYTES];

/*
 * The answers to the next transfers of the backing file, in order: the bytes
 * one moves, or a negative error; 0 moves nothing.
 */
static ssize_t answers[2];
static unsigned answer_count;
static unsigned answer_next;

/* Where each of those transfers was, how long it was, and in which bytes. */
static off_t answer_offsets[2];
static size_t answer_lengths[2];
static const char *answer_data[2];

/* How the bio was completed. */
static unsigned completions;
static int completed_error;
static size_t completed_bytes;

/* Gives one transfer of the backing file the next answer. */
static ssize_t
answer(
	const void *buffer,
	size_t length,
	off_t offset)
{
	CHECK(answer_next < answer_count);
	answer_offsets[answer_next] = offset;
	answer_lengths[answer_next] = length;
	answer_data[answer_next] = buffer;
	return answers[answer_next++];
}

ssize_t
file_pwrite_context(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential,
	const struct io_context *context)
{
	CHECK(file == &backing);
	CHECK(internal_flags == (FILE_IO_LOOP_BACKING | FILE_IO_DRAIN));
	CHECK(credential == NULL);
	CHECK(context != NULL);
	return answer(buffer, length, offset);
}

ssize_t
file_pread(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset)
{
	CHECK(file == &backing);
	return answer(buffer, length, offset);
}

void
bio_complete(
	struct bio *done,
	int error,
	size_t bytes)
{
	CHECK(done == &bio);
	completions++;
	completed_error = error;
	completed_bytes = bytes;
}

int
file_fsync_backend(
	struct file *file)
{
	CHECK(file == &backing);
	return 0;
}

void
io_stats_record(
	enum io_stat_event event,
	uint64_t bytes)
{
	(void)event;
	(void)bytes;
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

/*
 * Submits one bio whose transfers get the given answers, and checks how many
 * transfers were made and how the bio was completed.
 */
static void
submit(
	enum bio_op operation,
	ssize_t first,
	ssize_t second,
	unsigned transfers,
	int error,
	size_t bytes)
{
	/* The answers, and a bio of BIO_BYTES from FIRST_SECTOR. */
	answers[0] = first;
	answers[1] = second;
	answer_count = transfers;
	answer_next = 0;
	completions = 0;
	kern_memset(&bio, 0, sizeof(bio));
	bio.b_op = operation;
	bio.b_mapped_block = FIRST_SECTOR;
	bio.b_block_count = SECTORS;
	bio.b_data = data;
	CHECK(loop_submit(&disk, &bio) == 0);

	/* The transfers that were made, and the completion. */
	CHECK(answer_next == transfers);
	CHECK(completions == 1);
	CHECK(completed_error == error);
	CHECK(completed_bytes == bytes);

	/* The first transfer is the whole of the bio. */
	CHECK(answer_offsets[0] == (off_t)FIRST_BYTE);
	CHECK(answer_lengths[0] == BIO_BYTES);
	CHECK(answer_data[0] == data);

	/* A second one is of the rest, from where the first stopped. */
	if (transfers == 2) {
		CHECK(answer_offsets[1] == (off_t)FIRST_BYTE + first);
		CHECK(answer_lengths[1] == BIO_BYTES - (size_t)first);
		CHECK(answer_data[1] == data + first);
	}
}

int
main(void)
{
	/* An attached, writable loop device of 16 sectors. */
	disk.d_data = &loops[0];
	loops[0].attached = true;
	loops[0].backing = &backing;
	loops[0].size_bytes = 16U * LOOP_SECTOR_SIZE;
	loops[0].flags = LOOP_READ_WRITE;

	/* A write that goes through at once, or in two parts. */
	submit(BIO_WRITE, BIO_BYTES, 0, 1, 0, BIO_BYTES);
	submit(BIO_WRITE, 512, BIO_BYTES - 512, 2, 0, BIO_BYTES);

	/* The rest finds no room or no quota, is short again, or moves nothing. */
	submit(BIO_WRITE, 700, -ENOSPC, 2, ENOSPC, 700);
	submit(BIO_WRITE, 512, -EDQUOT, 2, EDQUOT, 512);
	submit(BIO_WRITE, 512, 512, 2, EIO, 1024);
	submit(BIO_WRITE, 512, 0, 2, EIO, 512);

	/* A write that moves nothing at first is not made again. */
	submit(BIO_WRITE, 0, 0, 1, EIO, 0);
	submit(BIO_WRITE, -ENOSPC, 0, 1, ENOSPC, 0);

	/* A read is made once, whatever it moves. */
	submit(BIO_READ, BIO_BYTES, 0, 1, 0, BIO_BYTES);
	submit(BIO_READ, 512, 0, 1, EIO, 512);
	submit(BIO_READ, -EIO, 0, 1, EIO, 0);

	/* The buffers of a device that is being detached are written through it. */
	loops[0].detaching = true;
	submit(BIO_WRITE, BIO_BYTES, 0, 1, 0, BIO_BYTES);

	/* A device that is not attached takes no bio. */
	loops[0].attached = false;
	completions = 0;
	CHECK(loop_submit(&disk, &bio) == ENXIO);
	CHECK(completions == 0);

	printf("loop-short-write-host-test: PASS\n");
	return 0;
}
