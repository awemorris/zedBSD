/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a USB disk answers after a write or a cache flush it could not prove.
 *
 * A driver of a USB disk remembers the failure and refuses every later write
 * and flush, since a later success cannot certify what was lost.  It refuses
 * them with EROFS, whatever the failure was: the disk takes no more writes,
 * so the file system stops its volume, and the writeback lets the pages go
 * (it keeps a page whose write answers ETIMEDOUT and writes it again without
 * an end).  The request that met the failure answers its own error.
 * The driver says once in the log why the disk refuses, unless the medium is
 * gone, which takes nothing anyway.
 *
 * A write the device refused for its own blocks (a current MEDIUM ERROR) puts
 * nothing else in doubt: it answers EIO and the disk goes on.
 *
 * A device tells that a write it had taken was lost with the sense of a later
 * command, whatever that is (a deferred error).  The disk refuses writes from
 * then on, so that the next flush does not succeed.
 *
 * The driver is built as it is, included below: src/drivers/usb/usb-storage.c
 * (Bulk-Only Transport), or src/drivers/usb/usb-uas-disk.c when
 * TEST_DRIVER_UAS is defined.  The device is a SCSI target in this file,
 * reached through stubs of the USB transfers or of the UAS transport, and the
 * disk layer is a stub.
 *
 * Without an argument the scenarios are listed:
 *
 *   timed-out-flush  a flush times out once
 *   timed-out-write  a write times out once
 *   timed-out-read   a read times out once
 *   other-error      a flush fails with an error that is no timeout
 *   new-medium       the medium is replaced after a flush timed out
 *   refusal          the error a disk refuses with, for each error it kept
 *   gone-flush       a flush is told that the medium is not there
 *   bad-sector       writes meet a bad sector, and others go on
 *   bad-sector-flush a flush meets a bad sector
 *   lost-write       a command of each kind brings a deferred error
 *   nothing-lost     a read and a poll bring an error that loses no write
 *   lost-attention   a poll brings a deferred UNIT ATTENTION
 *   lost-before      the probe of a new medium brings a deferred error
 *   no-cache-page    a device tells nothing of a cache and cannot flush one
 *   protected-page   (BOT) only the reply with every page tells the protection
 *   cached-page      (BOT) only the reply with every page tells the cache
 *   gone-device      (BOT) no command can be sent any more
 *   lost-recovery    (UAS) the probe after a reset brings a deferred error
 *   uncertain-write  (UAS) a write fails with a sense or a status that leaves
 *                    more than its own blocks in doubt
 *   attention-write  (UAS) a write is told that the device was reset
 *   lost-transport   (UAS) the transport cannot be brought back for a write
 *   time-limits      (UAS) the limit each command is given
 *   named-block      (UAS) a refused write names a block in the sense
 *
 * Build and run it with tests/usb-disk-sticky-error-host-test.sh.  The last
 * line of a scenario that passes is "NAME: PASS".
 */

#ifdef TEST_DRIVER_UAS
#include "../src/drivers/usb/usb-uas-disk.c"
#else
#include "../src/drivers/usb/usb-storage.c"
#endif
#include <stdio.h>

void abort(void);
void *malloc(size_t);
void free(void *);
int strcmp(const char *, const char *);
char *strstr(const char *, const char *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The SCSI commands the target knows. */
#define TARGET_READY		0x00U
#define TARGET_SENSE		0x03U
#define TARGET_INQUIRY		0x12U
#define TARGET_MODE_SENSE	0x1aU
#define TARGET_CAPACITY		0x25U
#define TARGET_READ10		0x28U
#define TARGET_WRITE10		0x2aU
#define TARGET_SYNC		0x35U
#define TARGET_READ16		0x88U
#define TARGET_WRITE16		0x8aU

/* The medium's block size, and the largest transfer of the transport. */
#define TEST_BLOCK_SIZE		512U
#define TEST_CAPACITY		65536U

/* How often a refused request is sent again. */
#define TEST_REPEATS		5U

/*
 * The error a command of one kind meets, and how many more times.
 *
 * The Bulk-Only driver resets the device and sends a failed command once
 * more, so one failure of a request is two failures of the command there.
 */
#ifdef TEST_DRIVER_UAS
#define TEST_ATTEMPTS		1U
#define TEST_OPCODE_READ	TARGET_READ16
#define TEST_OPCODE_WRITE	TARGET_WRITE16
#else
#define TEST_ATTEMPTS		2U
#define TEST_OPCODE_READ	TARGET_READ10
#define TEST_OPCODE_WRITE	TARGET_WRITE10
#endif

/*
 * One name a scenario is asked for by, the function that runs it, and whether
 * the device says its medium can be removed.  The UAS driver retires the disk
 * of such a device when a transfer fails, and only polls such a device for a
 * new medium; a fixed disk stays published.
 */
struct scenario {
	const char *name;
	void (*run)(void);
	int removable;
};

/*
 * How a command ends that the target answers but does not carry out: the SCSI
 * status, and the sense with it (response code 0: a sense that says nothing).
 * The information field names block, and says whether it is valid; a block of
 * 0 that is not valid leaves the field out.
 */
struct refusal {
	uint8_t status;
	uint8_t response;
	uint8_t key;
	uint8_t asc;
	uint8_t ascq;
	int block_valid;
	uint64_t block;
};

/* How the descriptor format places the information descriptor. */
enum sense_shape {
	SENSE_PLAIN,
	SENSE_AFTER_OTHER,
	SENSE_CUT
};

/*
 * How much a target tells of its cache: a caching page of its own, nothing at
 * all, or only the reply that holds every page, which says that the medium is
 * write protected or that the write cache is on.  The last three do not know
 * SYNCHRONIZE CACHE.
 */
enum target_cache {
	TARGET_CACHE_TOLD,
	TARGET_CACHE_SILENT,
	TARGET_CACHE_PROTECTED,
	TARGET_CACHE_ALL_PAGES
};

/*
 * The SCSI target behind the transport: whether its medium can be removed,
 * how much it tells of its cache, the failure armed for one opcode (of the transport, or with refuse set an
 * answer of the target), whether the medium was replaced and not
 * told yet, whether it left, and how many writes and flushes reached it.
 */
struct target {
	int removable;
	enum target_cache cache;
	unsigned fail_opcode;
	unsigned fail_count;
	int fail_error;
	int refuse;
	struct refusal refusal;
	int changed;
	int absent;
	unsigned writes;
	unsigned flushes;
	unsigned seen[256];
};

#ifdef TEST_DRIVER_UAS
/* The driver's state of the one device. */
static struct uas_disk device_state;

/* What bringing the transport back answers (0: it works). */
static int recover_error;

/* The limit, in milliseconds, the first and the last command of each opcode was given. */
static unsigned first_limit[256];
static unsigned last_limit[256];
#else
/* The stage of a Bulk-Only command the next bulk transfer carries. */
enum bot_stage {
	BOT_STAGE_CBW,
	BOT_STAGE_DATA,
	BOT_STAGE_CSW
};

/* One transfer as the driver described it, and how it ended. */
struct drv_usb_urb {
	void *buffer;
	size_t length;
	size_t actual;
	int error;
};

/* The driver's state of the one device. */
static struct usb_storage device_state;

/* The transfers of the one device: control, bulk in and bulk out. */
static struct drv_usb_urb urbs[3];
static unsigned urbs_used;

/* The command under way, as its CBW gave it, the stage it is at, how it ended and the bytes it left out. */
static struct bot_cbw current_cbw;
static enum bot_stage current_stage;
static int current_failed;
static uint32_t current_residue;

/* The interface and the bulk endpoints as the driver sees them: only their addresses are used. */
static char interface_handle;
static char in_handle;
static char out_handle;
#endif

/* The blocks of the next read or write, and where the descriptors of a sense stand. */
static uint32_t request_blocks = 1U;
static enum sense_shape sense_shape;

/* The target, and the sense a refused command left for REQUEST SENSE. */
static struct target target;
static int sense_pending;
static int sense_absent;
static int sense_refusal;

/* How often the driver said in the log that a disk refuses writes, and that a write met a bad medium. */
static unsigned refusals_said;

#ifdef TEST_DRIVER_BOT
/* What sending a command block fails with, or 0. */
static int unsent_error;
#endif

/* How many lines said that a command block could not be sent, and that it came again. */
static unsigned unsent_said;
static unsigned repeats_said;

/* How many lines named the block of a write that keeps the disk from writing. */
static unsigned elsewhere_said;

/* How often the driver took back that the earlier writes are on the medium. */
static unsigned proofs_forgotten;
static unsigned bad_writes_said;

#ifdef TEST_DRIVER_BOT
/* The clock the Bulk-Only driver reads, and how long each REQUEST SENSE takes on it. */
static uint64_t test_ticks = 1;
static uint64_t sense_ticks;
#endif

/* The disks published one after the other, and how many there were. */
static struct disk disks[4];
static unsigned disks_used;

/* The answer of the last request, and whether it has ended. */
static int request_error;
static int request_ended;

/* The device as the driver sees it: only its address is used. */
static char device_handle;

static void scenario_timed_out_flush(void);
static void scenario_timed_out_write(void);
#ifdef TEST_DRIVER_BOT
static void scenario_saved_write(void);
#endif
static void scenario_timed_out_read(void);
static void scenario_other_error(void);
static void scenario_new_medium(void);
static void scenario_refusal(void);
static void scenario_gone_flush(void);
static void scenario_bad_sector(void);
static void scenario_bad_sector_flush(void);
static void scenario_lost_write(void);
static void scenario_nothing_lost(void);
static void scenario_lost_attention(void);
static void scenario_lost_before(void);
static void scenario_deferred_retry(void);
static void scenario_no_cache_page(void);
#ifdef TEST_DRIVER_BOT
static void scenario_protected_page(void);
static void scenario_cached_page(void);
static void scenario_deferred_deadline(void);
static void scenario_gone_device(void);
#endif
#ifdef TEST_DRIVER_UAS
static void scenario_lost_recovery(void);
static void scenario_uncertain_write(void);
static void scenario_attention_write(void);
static void scenario_lost_transport(void);
static void scenario_time_limits(void);
static void scenario_named_block(void);
static void name_block(uint8_t response, int block_valid, uint64_t block, int refused);
#endif
static void setup(void);
static int control_step(void);
static void arm(unsigned opcode, int error);
static void arm_refusal(unsigned opcode, const struct refusal *refusal);
static int request(enum bio_op op);
static int bring(unsigned opcode, const struct refusal *refusal);
static struct disk *replace_medium(enum target_cache cache);
static int target_refuses(const uint8_t *cdb);
static void expect_refused(int error);
static int target_run(const uint8_t *cdb, uint8_t *buffer, size_t length, size_t *moved, int *check);
static size_t target_sense(uint8_t *sense);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "timed-out-flush", scenario_timed_out_flush, 0 },
	{ "timed-out-write", scenario_timed_out_write, 0 },
#ifdef TEST_DRIVER_BOT
	{ "saved-write", scenario_saved_write, 0 },
#endif
	{ "timed-out-read", scenario_timed_out_read, 0 },
	{ "other-error", scenario_other_error, 0 },
	{ "new-medium", scenario_new_medium, 1 },
	{ "refusal", scenario_refusal, 0 },
	{ "gone-flush", scenario_gone_flush, 0 },
	{ "bad-sector", scenario_bad_sector, 0 },
	{ "bad-sector-flush", scenario_bad_sector_flush, 0 },
	{ "lost-write", scenario_lost_write, 0 },
	{ "nothing-lost", scenario_nothing_lost, 0 },
	{ "lost-attention", scenario_lost_attention, 0 },
	{ "lost-before", scenario_lost_before, 1 },
	{ "deferred-retry", scenario_deferred_retry, 0 },
	{ "no-cache-page", scenario_no_cache_page, 1 },
#ifdef TEST_DRIVER_BOT
	{ "protected-page", scenario_protected_page, 1 },
	{ "cached-page", scenario_cached_page, 1 },
	{ "deferred-deadline", scenario_deferred_deadline, 0 },
	{ "gone-device", scenario_gone_device, 0 },
#endif
#ifdef TEST_DRIVER_UAS
	{ "lost-recovery", scenario_lost_recovery, 0 },
	{ "uncertain-write", scenario_uncertain_write, 0 },
	{ "attention-write", scenario_attention_write, 0 },
	{ "lost-transport", scenario_lost_transport, 0 },
	{ "time-limits", scenario_time_limits, 0 },
	{ "named-block", scenario_named_block, 0 },
#endif
};

/*
 * Runs the scenario named by the argument, or lists them.
 */
int
main(
	int argc,
	char **argv)
{
	size_t index;

	/* Finds the scenario, or prints every name without an argument. */
	for (index = 0; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		if (argc < 2) {
			printf("%s\n", scenarios[index].name);
		} else if (strcmp(argv[1], scenarios[index].name) == 0) {
			target.removable = scenarios[index].removable;
			setup();
			scenarios[index].run();
			printf("%s: PASS\n", argv[1]);
			return 0;
		}
	}

	/* Refuses a name that is not in the list. */
	if (argc >= 2)
		return 2;

	/* Succeeded: the names were listed. */
	return 0;
}

/* The flush that timed out answers so, and later writes and flushes fail as EROFS. */
static void
scenario_timed_out_flush(void)
{
	int error;

	/* The flush that met the timeout reports the timeout itself. */
	arm(TARGET_SYNC, ETIMEDOUT);
	error = request(BIO_FLUSH);
	CHECK(error == ETIMEDOUT);

	/* What comes after is refused as by a disk that takes no more writes. */
	expect_refused(EROFS);

	/* The log says so once. */
	CHECK(refusals_said == 1U);
}

/* A write that timed out answers so, and the driver, which cannot tell what of it was taken, refuses later ones as EROFS. */
static void
scenario_timed_out_write(void)
{
	int error;

	/* The write that met the timeout reports the timeout itself. */
	arm(TEST_OPCODE_WRITE, ETIMEDOUT);
	error = request(BIO_WRITE);
	CHECK(error == ETIMEDOUT);

	/* What comes after is refused, and the log says so once. */
	expect_refused(EROFS);
	CHECK(refusals_said == 1U);
}

#ifdef TEST_DRIVER_BOT
/* A write that the second try after the reset saved is proven, and nothing is refused. */
static void
scenario_saved_write(void)
{
	int error;

	/* Only the first try times out. */
	arm(TEST_OPCODE_WRITE, ETIMEDOUT);
	target.fail_count = 1U;
	error = request(BIO_WRITE);
	CHECK(error == 0);
	CHECK(target.fail_count == 0);

	/* Later writes and flushes go on. */
	CHECK(device_state.flush_error == 0);
	error = request(BIO_WRITE);
	CHECK(error == 0);
	error = request(BIO_FLUSH);
	CHECK(error == 0);
	CHECK(refusals_said == 0U);
}

/* A device that is gone is said once however many commands it refuses, and then counted. */
static void
scenario_gone_device(void)
{
	unsigned index;
	int error;

	/* Every read fails before it is sent. */
	unsent_error = ENODEV;
	for (index = 0; index < 20U; index++) {
		error = request(BIO_READ);
		CHECK(error != 0);
	}

	/* One line says so. */
	CHECK(unsent_said == 1U);
	CHECK(repeats_said == 0U);

	/* A device that takes commands again ends the count, which is said. */
	unsent_error = 0;
	error = request(BIO_READ);
	CHECK(error == 0);
	CHECK(unsent_said == 1U);
	CHECK(repeats_said == 1U);
}
#endif

/* A read that timed out leaves writes and flushes alone. */
static void
scenario_timed_out_read(void)
{
	int error;

	/* The read reports its timeout. */
	arm(TEST_OPCODE_READ, ETIMEDOUT);
	error = request(BIO_READ);
	CHECK(error == ETIMEDOUT);

	/* Nothing was written, so nothing is in doubt. */
	error = request(BIO_WRITE);
	CHECK(error == 0);
	error = request(BIO_FLUSH);
	CHECK(error == 0);
}

/* An error that is no timeout is refused the same way. */
static void
scenario_other_error(void)
{
	int error;

	/* The flush that failed reports its own error. */
	arm(TARGET_SYNC, ENODEV);
	error = request(BIO_FLUSH);
	CHECK(error == ENODEV);

	/* What comes after is refused as by a disk that takes no more writes. */
	expect_refused(EROFS);

	/* The log says so once. */
	CHECK(refusals_said == 1U);
}

/* A new medium starts without the failure of the one before it. */
static void
scenario_new_medium(void)
{
	struct disk *old;
	unsigned step;
	int error;

	/* The old medium's flush times out and is remembered. */
	arm(TARGET_SYNC, ETIMEDOUT);
	error = request(BIO_FLUSH);
	CHECK(error == ETIMEDOUT);
	CHECK(device_state.flush_error != 0);

	/* The control worker finds the new medium and publishes a disk for it. */
	old = device_state.disk;
	target.changed = 1;
	for (step = 0; step < 4U && device_state.disk == old; step++)
		(void)control_step();
	CHECK(device_state.disk != NULL);
	CHECK(device_state.disk != old);

	/* The new disk takes writes and flushes. */
	CHECK(device_state.flush_error == 0);
	error = request(BIO_WRITE);
	CHECK(error == 0);
	error = request(BIO_FLUSH);
	CHECK(error == 0);
}

/* Nothing is refused while nothing failed; every error kept refuses with EROFS. */
static void
scenario_refusal(void)
{
	static const int kept[] = { ETIMEDOUT, EIO, ENODEV, EROFS };
	size_t index;
	int refused;

	/* Nothing failed. */
	refused = drv_usb_scsi_refused_error(0);
	CHECK(refused == 0);

	/* Each error the driver may have kept. */
	for (index = 0; index < sizeof(kept) / sizeof(kept[0]); index++) {
		refused = drv_usb_scsi_refused_error(kept[index]);
		CHECK(refused == EROFS);
	}
}

/* A flush that finds the medium gone keeps its failure and says nothing of the disk's writes. */
static void
scenario_gone_flush(void)
{
	int error;

	/* The flush meets a medium that is not there, which closes the disk. */
	target.absent = 1;
	error = request(BIO_FLUSH);
	CHECK(error != 0);
	CHECK(device_state.disk->d_media_revoked != 0);

	/* The failure is kept all the same, and no line is logged. */
	CHECK(device_state.flush_error != 0);
	CHECK(refusals_said == 0U);
}

/* Writes that meet a bad sector answer EIO each, and the writes and flushes between them go on. */
static void
scenario_bad_sector(void)
{
	static const struct refusal bad[] = {
		{ 2U, 0x70U, 0x03U, 0x0cU, 0x00U, 0, 0 },
		{ 2U, 0x72U, 0x03U, 0x0cU, 0x02U, 0, 0 },
		{ 2U, 0x70U, 0x03U, 0x03U, 0x00U, 0, 0 },
	};
	size_t index;
	unsigned writes;
	unsigned flushes;
	int error;

	for (index = 0; index < sizeof(bad) / sizeof(bad[0]); index++) {
		/* The write that meets the bad sector reports it, as an error of its bytes. */
		arm_refusal(TEST_OPCODE_WRITE, &bad[index]);
		error = request(BIO_WRITE);
		CHECK(error == EIO);
		CHECK(target.fail_count == 0);

		/* The next write and flush reach the device and succeed. */
		writes = target.writes;
		flushes = target.flushes;
		error = request(BIO_WRITE);
		CHECK(error == 0);
		error = request(BIO_FLUSH);
		CHECK(error == 0);
		CHECK(target.writes == writes + 1U);
		CHECK(target.flushes == flushes + 1U);
	}

	/* Nothing is remembered, and nothing is said of a disk that refuses. */
	CHECK(device_state.flush_error == 0);
	CHECK(refusals_said == 0U);

#ifdef TEST_DRIVER_UAS
	/* The log names each write that failed. */
	CHECK(bad_writes_said == 3U);
#endif
}

/* A flush that meets a bad sector lost a write that had succeeded, so the disk refuses. */
static void
scenario_bad_sector_flush(void)
{
	static const struct refusal bad = { 2U, 0x70U, 0x03U, 0x0cU, 0x00U, 0, 0 };
	int error;

	/* The flush reports its own error. */
	arm_refusal(TARGET_SYNC, &bad);
	error = request(BIO_FLUSH);
	CHECK(error == EIO);

	/* What comes after is refused, and the log says so once. */
	expect_refused(EROFS);
	CHECK(refusals_said == 1U);
}

/* A deferred error makes the disk refuse, whatever command brings it. */
static void
scenario_lost_write(void)
{
	static const unsigned opcodes[] = {
		TEST_OPCODE_READ, TARGET_READY, TEST_OPCODE_WRITE, TARGET_SYNC,
	};
	static const struct refusal lost[] = {
		/* MEDIUM ERROR in both formats, HARDWARE ERROR, and a key that says nothing. */
		{ 2U, 0x71U, 0x03U, 0x0cU, 0x00U, 0, 0 },
		{ 2U, 0x73U, 0x03U, 0x0cU, 0x00U, 0, 0 },
		{ 2U, 0x71U, 0x04U, 0x44U, 0x00U, 0, 0 },
		{ 2U, 0x71U, 0x00U, 0x00U, 0x00U, 0, 0 },
	};
	size_t opcode;
	size_t index;
	int error;

	for (opcode = 0; opcode < sizeof(opcodes) / sizeof(opcodes[0]); opcode++) {
		for (index = 0; index < sizeof(lost) / sizeof(lost[0]); index++) {
			/* Starts as a disk published anew. */
			device_state.flush_error = 0;
			refusals_said = 0;
			proofs_forgotten = 0;

			/* Read and readiness retry once after recording the loss; writes and flushes do not. */
			error = bring(opcodes[opcode], &lost[index]);
			if (opcodes[opcode] == TEST_OPCODE_READ ||
			    opcodes[opcode] == TARGET_READY)
				CHECK(error == 0);
			else
				CHECK(error == EIO);

			/* A sync with nothing new to write has to ask the disk again. */
			CHECK(proofs_forgotten == 1U);

			/* No flush succeeds any more, and the log says so once. */
			error = request(BIO_FLUSH);
			CHECK(error == EROFS);
			expect_refused(EROFS);
			CHECK(refusals_said == 1U);
		}
	}

	/* The disk stays, and none is taken for a bad sector. */
	CHECK(device_state.disk->d_media_revoked == 0);
	CHECK(bad_writes_said == 0U);
}

/* An error of the command itself, or a write that was saved after all, leaves writes alone. */
static void
scenario_nothing_lost(void)
{
	static const unsigned opcodes[] = { TEST_OPCODE_READ, TARGET_READY };
	static const struct refusal kept[] = {
		/* Current errors in both formats. */
		{ 2U, 0x70U, 0x03U, 0x11U, 0x00U, 0, 0 },
		{ 2U, 0x72U, 0x03U, 0x11U, 0x00U, 0, 0 },
		/* Deferred, RECOVERED ERROR. */
		{ 2U, 0x71U, 0x01U, 0x0cU, 0x01U, 0, 0 },
		{ 2U, 0x73U, 0x01U, 0x0cU, 0x01U, 0, 0 },
	};
	size_t opcode;
	size_t index;
	int error;

	for (opcode = 0; opcode < sizeof(opcodes) / sizeof(opcodes[0]); opcode++) {
		for (index = 0; index < sizeof(kept) / sizeof(kept[0]); index++) {
			/* Current errors fail alone; deferred RECOVERED ERROR retries once and succeeds. */
			error = bring(opcodes[opcode], &kept[index]);
			if (kept[index].response == 0x71U ||
			    kept[index].response == 0x73U)
				CHECK(error == 0);
			else
				CHECK(error == EIO);
			CHECK(device_state.flush_error == 0);
			CHECK(proofs_forgotten == 0U);

			/* Writes and flushes go on. */
			error = request(BIO_WRITE);
			CHECK(error == 0);
			error = request(BIO_FLUSH);
			CHECK(error == 0);
		}
	}

	CHECK(refusals_said == 0U);
}

/* A deferred UNIT ATTENTION closes the disk, which says enough. */
static void
scenario_lost_attention(void)
{
	static const struct refusal attention = { 2U, 0x71U, 0x06U, 0x29U, 0x00U, 0, 0 };
	int error;

	error = bring(TARGET_READY, &attention);
	CHECK(error == EIO);
	CHECK(device_state.disk->d_media_revoked != 0);
	CHECK(refusals_said == 0U);

	/* No flush succeeds. */
	error = request(BIO_FLUSH);
	CHECK(error != 0);
}

/* What the probe is told before the disk is published is not of the disk's writes. */
static void
scenario_lost_before(void)
{
	static const struct refusal lost = { 2U, 0x71U, 0x03U, 0x0cU, 0x00U, 0, 0 };
	struct disk *old;
	unsigned step;
	int error;

	/* The new medium's probe meets the error at a command it can do without. */
	old = device_state.disk;
	target.changed = 1;
	arm_refusal(TARGET_MODE_SENSE, &lost);
	for (step = 0; step < 4U && device_state.disk == old; step++)
		(void)control_step();
	CHECK(target.fail_count == 0);
	CHECK(device_state.disk != NULL);
	CHECK(device_state.disk != old);

	/* The new disk takes writes and flushes. */
	CHECK(device_state.flush_error == 0);
	CHECK(refusals_said == 0U);
	error = request(BIO_WRITE);
	CHECK(error == 0);
	error = request(BIO_FLUSH);
	CHECK(error == 0);
}

/* A device without a caching page and without the flush command has no write cache: its disk is written. */
static void
scenario_no_cache_page(void)
{
	struct disk *disk;
	int error;

	/* The disk is published as one that can be written. */
	disk = replace_medium(TARGET_CACHE_SILENT);
	CHECK((disk->d_flags & DISK_READ_ONLY) == 0);

	/* Writes reach the device, and a flush has nothing to do. */
	target.writes = 0;
	target.flushes = 0;
	error = request(BIO_WRITE);
	CHECK(error == 0);
	error = request(BIO_FLUSH);
	CHECK(error == 0);
	CHECK(target.writes == 1U);
	CHECK(target.flushes == 0U);
	CHECK(refusals_said == 0U);
}

#ifdef TEST_DRIVER_BOT
/* A device that refuses the caching page alone tells the write protection with every page. */
static void
scenario_protected_page(void)
{
	struct disk *disk;
	int error;

	/* The disk is published read-only. */
	disk = replace_medium(TARGET_CACHE_PROTECTED);
	CHECK((disk->d_flags & DISK_READ_ONLY) != 0);

	/* No write reaches the device. */
	target.writes = 0;
	error = request(BIO_WRITE);
	CHECK(error == EROFS);
	CHECK(target.writes == 0U);
}

/* A write cache that is on and cannot be flushed keeps the disk read-only, wherever its page was found. */
static void
scenario_cached_page(void)
{
	struct disk *disk;
	int error;

	/* The disk is published read-only. */
	disk = replace_medium(TARGET_CACHE_ALL_PAGES);
	CHECK((disk->d_flags & DISK_READ_ONLY) != 0);

	/* No write reaches the device. */
	target.writes = 0;
	error = request(BIO_WRITE);
	CHECK(error == EROFS);
	CHECK(target.writes == 0U);
}
#endif

/* Exercises the full deferred-retry table, retry limit, and negative guards. */
static void
scenario_deferred_retry(void)
{
	static const struct refusal def_rec = { 2U, 0x71U, 0x01U, 0x17U, 0x00U, 0, 0 };
	static const struct refusal def_lost = { 2U, 0x71U, 0x03U, 0x0cU, 0x00U, 0, 0 };
	static const struct refusal cur_rec = { 2U, 0x70U, 0x01U, 0x17U, 0x00U, 0, 0 };
	static const struct refusal def_ua = { 2U, 0x71U, 0x06U, 0x29U, 0x00U, 0, 0 };
	static const uint8_t meta_opcodes[] = {
		TARGET_INQUIRY, TARGET_CAPACITY, TARGET_MODE_SENSE
	};
	struct drv_usb_scsi_sense s;
	uint8_t cdb[10];
	uint8_t buf[64];
	unsigned before;
	unsigned i;
	int error;
#ifdef TEST_DRIVER_UAS
	struct drv_usb_uas_result ures;
#endif

	/* Checks the helper directly on deferred vs current, recovered vs lost, and unlisted opcodes. */
	kern_memset(&s, 0, sizeof(s));
	s.valid = 1;
	s.response_code = 0x71U;
	s.key = 0x01U;
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x28U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x88U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x00U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x12U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x25U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x9eU) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x1aU) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x5aU) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x2aU) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x8aU) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x35U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x91U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x2fU) == 0);

	s.key = 0x03U;
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x28U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x88U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x00U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x12U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x25U) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x1aU) == 1);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x2aU) == 0);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x8aU) == 0);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x35U) == 0);
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x91U) == 0);

	s.response_code = 0x70U;
	s.key = 0x01U;
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x28U) == 0);
	s.response_code = 0x72U;
	CHECK(drv_usb_scsi_deferred_retry_allowed(&s, 0x28U) == 0);

	/* Deferred RECOVERED ERROR on WRITE and FLUSH retries once and leaves writes allowed. */
	before = target.seen[TEST_OPCODE_WRITE];
	error = bring(TEST_OPCODE_WRITE, &def_rec);
	CHECK(error == 0);
	CHECK(target.seen[TEST_OPCODE_WRITE] == before + 2U);
	CHECK(device_state.flush_error == 0);

	before = target.seen[TARGET_SYNC];
	error = bring(TARGET_SYNC, &def_rec);
	CHECK(error == 0);
	CHECK(target.seen[TARGET_SYNC] == before + 2U);
	CHECK(device_state.flush_error == 0);
	error = request(BIO_WRITE);
	CHECK(error == 0);

	/* Deferred RECOVERED ERROR and lost-write on INQUIRY, READ CAPACITY, MODE SENSE retry once. */
	for (i = 0; i < sizeof(meta_opcodes) / sizeof(meta_opcodes[0]); i++) {
		size_t cdb_len;
		size_t data_len;

		kern_memset(cdb, 0, sizeof(cdb));
		cdb[0] = meta_opcodes[i];
		cdb_len = meta_opcodes[i] == TARGET_CAPACITY ? 10U : 6U;
		if (meta_opcodes[i] == TARGET_CAPACITY)
			data_len = 8U;
		else if (meta_opcodes[i] == TARGET_MODE_SENSE)
			data_len = 24U;
		else
			data_len = 36U;

		device_state.flush_error = 0;
		proofs_forgotten = 0;
		before = target.seen[meta_opcodes[i]];
		arm_refusal(meta_opcodes[i], &def_rec);
#ifdef TEST_DRIVER_UAS
		error = uas_command(&device_state, cdb, cdb_len, buf, data_len,
				    DRV_USB_UAS_READ, &ures, &s);
#else
		error = bot_command_sense(&device_state, cdb, cdb_len, buf,
					  data_len, 1, &s, NULL);
#endif
		CHECK(error == 0);
		CHECK(target.seen[meta_opcodes[i]] == before + 2U);
		CHECK(device_state.flush_error == 0);

		before = target.seen[meta_opcodes[i]];
		arm_refusal(meta_opcodes[i], &def_lost);
#ifdef TEST_DRIVER_UAS
		error = uas_command(&device_state, cdb, cdb_len, buf, data_len,
				    DRV_USB_UAS_READ, &ures, &s);
#else
		error = bot_command_sense(&device_state, cdb, cdb_len, buf,
					  data_len, 1, &s, NULL);
#endif
		CHECK(error == 0);
		CHECK(target.seen[meta_opcodes[i]] == before + 2U);
		CHECK(device_state.flush_error == EIO);
		CHECK(proofs_forgotten == 1U);
	}

	/* Deferred lost-write on WRITE and FLUSH NEVER retries to the device. */
	device_state.flush_error = 0;
	proofs_forgotten = 0;
	before = target.seen[TEST_OPCODE_WRITE];
	error = bring(TEST_OPCODE_WRITE, &def_lost);
	CHECK(error == EIO);
	CHECK(target.seen[TEST_OPCODE_WRITE] == before + 1U);
	CHECK(device_state.flush_error == EIO);
	CHECK(proofs_forgotten == 1U);
	/* Follow-up write does not reach the device. */
	error = request(BIO_WRITE);
	CHECK(error == EROFS);
	CHECK(target.seen[TEST_OPCODE_WRITE] == before + 1U);

	device_state.flush_error = 0;
	proofs_forgotten = 0;
	before = target.seen[TARGET_SYNC];
	error = bring(TARGET_SYNC, &def_lost);
	CHECK(error == EIO);
	CHECK(target.seen[TARGET_SYNC] == before + 1U);
	CHECK(device_state.flush_error == EIO);

	/* Persistent deferred error terminates after 1 retry (2 total attempts). */
	device_state.flush_error = 0;
	before = target.seen[TEST_OPCODE_READ];
	arm_refusal(TEST_OPCODE_READ, &def_lost);
	target.fail_count = 5U;
	error = request(BIO_READ);
	CHECK(error == EIO);
	CHECK(target.seen[TEST_OPCODE_READ] == before + 2U);
	CHECK(target.fail_count == 3U);
	CHECK(device_state.flush_error == EIO);
	target.fail_count = 0;

	/* Negative guard 1: current RECOVERED ERROR (70h) is NOT retried. */
	device_state.flush_error = 0;
	before = target.seen[TEST_OPCODE_READ];
	error = bring(TEST_OPCODE_READ, &cur_rec);
	CHECK(error == EIO);
	CHECK(target.seen[TEST_OPCODE_READ] == before + 1U);

	/* Negative guard 2: unlisted opcode (0x2f) with deferred RECOVERED ERROR is NOT retried. */
	kern_memset(cdb, 0, sizeof(cdb));
	cdb[0] = 0x2fU;
	before = target.seen[0x2fU];
	arm_refusal(0x2fU, &def_rec);
#ifdef TEST_DRIVER_UAS
	error = uas_command(&device_state, cdb, 10U, NULL, 0,
			    DRV_USB_UAS_NO_DATA, &ures, &s);
#else
	error = bot_command_sense(&device_state, cdb, 10U, NULL, 0, 0, &s, NULL);
#endif
	CHECK(error == EIO);
	CHECK(target.seen[0x2fU] == before + 1U);

	/* Negative guard 3: deferred UNIT ATTENTION takes recovery action and is NOT retried. */
	before = target.seen[TARGET_READY];
	error = bring(TARGET_READY, &def_ua);
	CHECK(error == EIO);
	CHECK(target.seen[TARGET_READY] == before + 1U);
	CHECK(device_state.disk->d_media_revoked != 0);
}

#ifdef TEST_DRIVER_BOT
/* A deferred sense that comes back after the command's time is up is not retried. */
static void
scenario_deferred_deadline(void)
{
	static const struct refusal def_rec = { 2U, 0x71U, 0x01U, 0x17U, 0x00U, 0, 0 };
	unsigned before;
	int error;

	/* The sense arrives after the deadline of the read it belongs to. */
	sense_ticks = UINT32_MAX;
	before = target.seen[TEST_OPCODE_READ];
	error = bring(TEST_OPCODE_READ, &def_rec);
	CHECK(error == EIO);
	CHECK(target.seen[TEST_OPCODE_READ] == before + 1U);
	CHECK(device_state.flush_error == 0);
}
#endif

#ifdef TEST_DRIVER_UAS
/* A flush whose transport is brought back by a reset does not succeed when the probe tells of a lost write. */
static void
scenario_lost_recovery(void)
{
	static const struct refusal lost = { 2U, 0x71U, 0x03U, 0x0cU, 0x00U, 0, 0 };
	int error;

	/* A read that timed out stops a SuperSpeed transport. */
	device_state.transport.super_speed = 1;
	arm(TEST_OPCODE_READ, ETIMEDOUT);
	error = request(BIO_READ);
	CHECK(error == ETIMEDOUT);
	device_state.transport.failed_tag = 1U;

	/* The flush resets the device, whose probe is told of the write. */
	arm_refusal(TARGET_MODE_SENSE, &lost);
	error = request(BIO_FLUSH);
	CHECK(target.fail_count == 0);
	CHECK(error == EROFS);

	/* The transport works again, and the disk refuses writes only. */
	expect_refused(EROFS);
	CHECK(refusals_said == 1U);
}

/* A write whose failure may be of more than its own blocks makes the disk refuse. */
static void
scenario_uncertain_write(void)
{
	static const struct refusal uncertain[] = {
		/* Deferred errors: a write that had succeeded is lost. */
		{ 2U, 0x71U, 0x03U, 0x0cU, 0x00U, 0, 0 },
		{ 2U, 0x73U, 0x03U, 0x0cU, 0x00U, 0, 0 },
		/* HARDWARE ERROR, ILLEGAL REQUEST, DATA PROTECT and ABORTED COMMAND. */
		{ 2U, 0x70U, 0x04U, 0x44U, 0x00U, 0, 0 },
		{ 2U, 0x70U, 0x05U, 0x24U, 0x00U, 0, 0 },
		{ 2U, 0x70U, 0x07U, 0x27U, 0x00U, 0, 0 },
		{ 2U, 0x72U, 0x0bU, 0x47U, 0x00U, 0, 0 },
		/* A sense that says nothing. */
		{ 2U, 0x00U, 0x03U, 0x0cU, 0x00U, 0, 0 },
		/* BUSY: only CHECK CONDITION has a sense. */
		{ 8U, 0x70U, 0x03U, 0x0cU, 0x00U, 0, 0 },
	};
	struct drv_usb_scsi_sense sense;
	size_t index;
	int alone;
	int error;

	for (index = 0; index < sizeof(uncertain) / sizeof(uncertain[0]); index++) {
		/* Starts as a disk published anew. */
		device_state.flush_error = 0;
		refusals_said = 0;

		/* By its sense alone the failure is not one of its own blocks. */
		kern_memset(&sense, 0, sizeof(sense));
		if (uncertain[index].status == 2U && uncertain[index].response != 0) {
			sense.valid = 1;
			sense.response_code = uncertain[index].response;
			sense.key = uncertain[index].key;
		}
		alone = uas_write_failed_alone(&sense);
		CHECK(alone == 0);

		/* The write reports its failure. */
		arm_refusal(TEST_OPCODE_WRITE, &uncertain[index]);
		error = request(BIO_WRITE);
		CHECK(error == EIO);

		/* What comes after is refused, and the log says so once. */
		expect_refused(EROFS);
		CHECK(refusals_said == 1U);
	}

	/* None of them is taken for a bad sector. */
	CHECK(bad_writes_said == 0U);
}

/* A write that is told of a reset keeps its failure, and the disk is retired. */
static void
scenario_attention_write(void)
{
	static const struct refusal reset = { 2U, 0x70U, 0x06U, 0x29U, 0x00U, 0, 0 };
	int error;

	/* The write reports its failure, which closes the disk. */
	arm_refusal(TEST_OPCODE_WRITE, &reset);
	error = request(BIO_WRITE);
	CHECK(error == EIO);
	CHECK(device_state.disk->d_media_revoked != 0);

	/* The failure is kept all the same, and nothing is served any more. */
	CHECK(device_state.flush_error != 0);
	error = request(BIO_WRITE);
	CHECK(error == ENXIO);
	CHECK(refusals_said == 0U);
}

/*
 * A transport that cannot be brought back for a write: that write answers why,
 * and no later write or flush is taken, also once the transport works again.
 */
static void
scenario_lost_transport(void)
{
	int error;

	/* A read that timed out stops the transport, and nothing is remembered. */
	arm(TEST_OPCODE_READ, ETIMEDOUT);
	error = request(BIO_READ);
	CHECK(error == ETIMEDOUT);
	CHECK(device_state.flush_error == 0);

	/* The write meets the recovery that fails, and answers its error. */
	recover_error = ETIMEDOUT;
	error = request(BIO_WRITE);
	CHECK(error == ETIMEDOUT);

	/* Writes and flushes are refused while the recovery still fails. */
	error = request(BIO_WRITE);
	CHECK(error == EROFS);
	error = request(BIO_FLUSH);
	CHECK(error == EROFS);

	/* And after it works again, which serves the reads. */
	recover_error = 0;
	expect_refused(EROFS);

	/* The log says so once. */
	CHECK(refusals_said == 1U);
}

/* The limit each command of the UAS disk is given. */
static void
scenario_time_limits(void)
{
	int error;

	/* The probe asked for the cache flush before the disk was published. */
	CHECK(first_limit[TARGET_SYNC] == 5000U);

	/* The reads, writes and flushes of the published disk. */
	error = request(BIO_WRITE);
	CHECK(error == 0);
	error = request(BIO_FLUSH);
	CHECK(error == 0);
	error = request(BIO_READ);
	CHECK(error == 0);
	CHECK(last_limit[TARGET_WRITE16] == 30000U);
	CHECK(last_limit[TARGET_READ16] == 30000U);
	CHECK(last_limit[TARGET_SYNC] == 60000U);

	/* The control worker's poll of the published disk is no media access. */
	error = control_step();
	CHECK(error == 0);
	CHECK(last_limit[TARGET_READY] == 5000U);
}

/*
 * A write of the blocks 8 to 15 that meets a bad medium fails alone when the
 * sense names one of them or none, and keeps the disk from writing when it
 * names another.
 */
static void
scenario_named_block(void)
{
	static const uint8_t formats[] = { 0x70U, 0x72U };
	struct drv_usb_uas_result *result;
	uint64_t block;
	size_t index;
	size_t offset;
	int named;

	request_blocks = 8U;

	for (index = 0; index < sizeof(formats) / sizeof(formats[0]); index++) {
		/* The first and the last block of the write are its own. */
		name_block(formats[index], 1, 8U, 0);
		name_block(formats[index], 1, 15U, 0);

		/* The block before, the one after, a far one and the first of the disk are not. */
		name_block(formats[index], 1, 7U, 1);
		name_block(formats[index], 1, 16U, 1);
		name_block(formats[index], 1, 4000U, 1);
		name_block(formats[index], 1, 0U, 1);

		/* A field that is not said to be valid names nothing. */
		name_block(formats[index], 0, 4000U, 0);
	}

	/* The descriptor format holds 64 bits. */
	name_block(0x72U, 1, ((uint64_t)1 << 32) + 8U, 1);

	/* The information descriptor may follow another one. */
	sense_shape = SENSE_AFTER_OTHER;
	name_block(0x72U, 1, 4000U, 1);

	/* A descriptor that the sense cuts short names nothing. */
	sense_shape = SENSE_CUT;
	name_block(0x72U, 1, 4000U, 0);
	sense_shape = SENSE_PLAIN;

	/* Descriptors that run to the end of the buffer are not read past it. */
	result = malloc(sizeof(*result));
	CHECK(result != NULL);
	kern_memset(result, 0, sizeof(*result));
	result->sense_length = sizeof(result->sense);
	result->sense[0] = 0x72U;
	result->sense[7] = 255U;
	for (offset = 8; offset < 248U; offset += 12U) {
		result->sense[offset] = 0x01U;
		result->sense[offset + 1U] = 0x0aU;
	}
	result->sense[offset] = 0x00U;
	result->sense[offset + 1U] = 0x0aU;
	result->sense[offset + 2U] = 0x80U;
	named = uas_sense_block(result, &block);
	CHECK(named == 0);
	free(result);
}

/* Refuses one write with a sense that names a block, and checks whether the disk goes on. */
static void
name_block(
	uint8_t response,
	int block_valid,
	uint64_t block,
	int refused)
{
	struct refusal bad = { 2U, 0x70U, 0x03U, 0x0cU, 0x00U, 0, 0 };
	int error;

	bad.response = response;
	bad.block_valid = block_valid;
	bad.block = block;

	/* Starts as a disk published anew. */
	device_state.flush_error = 0;
	refusals_said = 0;
	elsewhere_said = 0;

	/* The write reports its failure either way. */
	arm_refusal(TEST_OPCODE_WRITE, &bad);
	error = request(BIO_WRITE);
	CHECK(error == EIO);

	/* What comes after depends on whose block it was. */
	if (refused) {
		expect_refused(EROFS);
		CHECK(refusals_said == 1U);
		CHECK(elsewhere_said == 1U);
	} else {
		error = request(BIO_WRITE);
		CHECK(error == 0);
		error = request(BIO_FLUSH);
		CHECK(error == 0);
		CHECK(refusals_said == 0U);
		CHECK(elsewhere_said == 0U);
	}
}
#endif

/* Publishes the device's disk through the driver's own control step and checks that it works. */
static void
setup(void)
{
	int error;

	/* Describes a device whose medium has not been probed yet. */
	device_state.device = (void *)&device_handle;
#ifdef TEST_DRIVER_UAS
	device_state.transport.capacity = TEST_CAPACITY;
	device_state.media_pending = 1;
#else
	device_state.interface = (void *)&interface_handle;
	device_state.bulk_in = (void *)&in_handle;
	device_state.bulk_out = (void *)&out_handle;
	device_state.media_state = STORAGE_REVALIDATE;
#endif

	/* Probes the medium and publishes the disk. */
	error = control_step();
	CHECK(error == 0);
	CHECK(device_state.disk != NULL);

	/* The disk takes a write, a flush and a read. */
	error = request(BIO_WRITE);
	CHECK(error == 0);
	error = request(BIO_FLUSH);
	CHECK(error == 0);
	error = request(BIO_READ);
	CHECK(error == 0);
}

/* Runs one pass of the driver's control worker. */
static int
control_step(void)
{
	int error;

#ifdef TEST_DRIVER_UAS
	error = uas_control_step(&device_state);
#else
	error = storage_control_step(&device_state);
#endif

	/* Reports what the pass answered. */
	return error;
}

/* Makes the next request of one kind fail once. */
static void
arm(
	unsigned opcode,
	int error)
{
	target.fail_opcode = opcode;
	target.fail_count = TEST_ATTEMPTS;
	target.fail_error = error;
	target.refuse = 0;
}

/* Makes the target refuse the next command of one kind, which no driver sends again by itself. */
static void
arm_refusal(
	unsigned opcode,
	const struct refusal *refusal)
{
	target.fail_opcode = opcode;
	target.fail_count = 1U;
	target.refuse = 1;
	target.refusal = *refusal;
}

/* Sends one request of one block to the disk and reports its answer. */
static int
request(
	enum bio_op op)
{
	static uint8_t block[TEST_BLOCK_SIZE * 8U];
	struct bio bio;
	int error;

	/* Describes the request; a flush names no block. */
	kern_memset(&bio, 0, sizeof(bio));
	bio.b_op = op;
	bio.b_disk = device_state.disk;
	if (op != BIO_FLUSH) {
		bio.b_mapped_block = 8U;
		bio.b_block_count = request_blocks;
		bio.b_data = block;
	}

	/* The driver ends every request before it returns. */
	request_ended = 0;
	error = device_state.disk->d_ops->submit(device_state.disk, &bio);
	CHECK(error == 0);
	CHECK(request_ended == 1);

	/* Reports the answer the request got. */
	return request_error;
}

/* Has one command bring a refusal of the target, and reports what the driver answers to it. */
static int
bring(
	unsigned opcode,
	const struct refusal *refusal)
{
	int error;

	arm_refusal(opcode, refusal);

	/* The control worker polls; the others are requests. */
	if (opcode == TARGET_READY)
		error = control_step();
	else if (opcode == TARGET_SYNC)
		error = request(BIO_FLUSH);
	else if (opcode == TEST_OPCODE_WRITE)
		error = request(BIO_WRITE);
	else
		error = request(BIO_READ);

	/* The command met the refusal. */
	CHECK(target.fail_count == 0);
	return error;
}

/* Puts in a medium of a device that tells so much of its cache, and returns the disk published for it. */
static struct disk *
replace_medium(
	enum target_cache cache)
{
	struct disk *old;
	unsigned step;

	/* The control worker finds the new medium and publishes a disk for it. */
	old = device_state.disk;
	target.cache = cache;
	target.changed = 1;
	for (step = 0; step < 4U && device_state.disk == old; step++)
		(void)control_step();
	CHECK(device_state.disk != NULL);
	CHECK(device_state.disk != old);

	/* Succeeded: the new disk. */
	return device_state.disk;
}

/* Checks that writes and flushes are refused with one error without reaching the target, and reads go on. */
static void
expect_refused(
	int error)
{
	unsigned writes;
	unsigned flushes;
	unsigned repeat;
	int answer;

	writes = target.writes;
	flushes = target.flushes;

	/* The refusal does not wear off. */
	for (repeat = 0; repeat < TEST_REPEATS; repeat++) {
		answer = request(BIO_WRITE);
		CHECK(answer == error);
		answer = request(BIO_FLUSH);
		CHECK(answer == error);
	}

	/* None of them was sent to the device. */
	CHECK(target.writes == writes);
	CHECK(target.flushes == flushes);

	/* Reads are still served. */
	answer = request(BIO_READ);
	CHECK(answer == 0);
}

/* Tells whether the target does not know a command, for what it tells of its cache. */
static int
target_refuses(
	const uint8_t *cdb)
{
	/* A target with a caching page knows every command. */
	if (target.cache == TARGET_CACHE_TOLD)
		return 0;

	/* The others cannot flush, and answer for every page at most. */
	if (cdb[0] == TARGET_SYNC)
		return 1;
	if (cdb[0] != TARGET_MODE_SENSE)
		return 0;
	if (target.cache == TARGET_CACHE_SILENT || (cdb[2] & 0x3fU) != 0x3fU)
		return 1;

	/* The reply with every page is given. */
	return 0;
}

/*
 * Runs one SCSI command on the target.
 *
 * Reports the transport's error, 0 when the target answered; *check is then
 * the SCSI status (0: GOOD, 2: CHECK CONDITION), and *moved the bytes of data.
 */
static int
target_run(
	const uint8_t *cdb,
	uint8_t *buffer,
	size_t length,
	size_t *moved,
	int *check)
{
	static const struct refusal unknown = { 2U, 0x70U, 0x05U, 0x20U, 0x00U, 0, 0 };
	int refused;

	*moved = 0;
	*check = 0;

	/* Counts what would change the medium and every opcode seen. */
	target.seen[cdb[0]]++;
	if (cdb[0] == TEST_OPCODE_WRITE)
		target.writes++;
	if (cdb[0] == TARGET_SYNC)
		target.flushes++;

	/* The failure armed for this command. */
	if (target.fail_count != 0 && cdb[0] == target.fail_opcode) {
		target.fail_count--;
		if (!target.refuse)
			return target.fail_error;

		/* The target takes the data and answers that it did not carry the command out. */
		sense_refusal = 1;
		*moved = length;
		*check = target.refusal.status;
		return 0;
	}

	/* A command the target does not know: ILLEGAL REQUEST, INVALID COMMAND OPERATION CODE. */
	refused = target_refuses(cdb);
	if (refused) {
		target.refusal = unknown;
		sense_refusal = 1;
		*check = 2;
		return 0;
	}

	/* A replaced medium is told once, by the first command after it that asks. */
	if (target.changed && cdb[0] == TARGET_READY) {
		target.changed = 0;
		sense_pending = 1;
		*check = 2;
		return 0;
	}

	/* A medium that left is told by the sense of the flush that meets it. */
	if (target.absent && cdb[0] == TARGET_SYNC) {
		sense_absent = 1;
		*check = 2;
		return 0;
	}

	/* Answers with the data the command asks for. */
	switch (cdb[0]) {
	case TARGET_READY:
	case TARGET_SYNC:
		break;
	case TARGET_SENSE:
		CHECK(length >= 18U);
		*moved = target_sense(buffer);
		break;
	case TARGET_INQUIRY:
		/* A disk, whose medium can be removed or not. */
		CHECK(length == 36U);
		kern_memset(buffer, 0, length);
		if (target.removable)
			buffer[1] = 0x80U;

		*moved = length;
		break;
	case TARGET_MODE_SENSE:
		/* The caching page, with the write cache on. */
		CHECK(length >= 24U);
		kern_memset(buffer, 0, length);
		buffer[0] = 23U;
		buffer[4] = 0x08U;
		buffer[5] = 18U;
		buffer[6] = 0x04U;
		*moved = 24U;

		/* A write protected medium, in a reply that holds no caching page. */
		if (target.cache == TARGET_CACHE_PROTECTED) {
			buffer[0] = 3U;
			buffer[2] = 0x80U;
			*moved = 4U;
		}
		break;
	case TARGET_CAPACITY:
		/* 0x10000 blocks. */
		CHECK(length == 8U);
		kern_memset(buffer, 0, length);
		buffer[2] = 0xffU;
		buffer[3] = 0xffU;
		buffer[6] = TEST_BLOCK_SIZE >> 8;
		*moved = length;
		break;
	case TEST_OPCODE_READ:
		kern_memset(buffer, 0, length);
		*moved = length;
		break;
	case TEST_OPCODE_WRITE:
		*moved = length;
		break;
	default:
		CHECK(!"a command the target does not know");
		break;
	}

	/* Succeeded: the target answered GOOD. */
	return 0;
}

/*
 * Writes the sense of the last refusal: what was armed, or the medium may have
 * changed, or left, or nothing.  Returns its length, 18 bytes unless the
 * descriptor format holds an information descriptor.
 */
static size_t
target_sense(
	uint8_t *sense)
{
	size_t length;
	size_t offset;
	unsigned i;
	int has_block;

	length = 18U;
	kern_memset(sense, 0, 18U);
	sense[0] = 0x70U;
	sense[7] = 10U;

	/* The sense that was armed, in the descriptor or in the fixed format. */
	if (sense_refusal) {
		sense[0] = target.refusal.response;
		has_block = target.refusal.block_valid || target.refusal.block != 0;
		if (target.refusal.response >= 0x72U) {
			sense[1] = target.refusal.key;
			sense[2] = target.refusal.asc;
			sense[3] = target.refusal.ascq;
			sense[7] = 0;

			/* The information descriptor, perhaps after one of another type. */
			if (has_block) {
				offset = 8U;
				if (sense_shape == SENSE_AFTER_OTHER)
					offset += 12U;

				kern_memset(sense, 0, offset + 12U);
				sense[0] = target.refusal.response;
				sense[1] = target.refusal.key;
				sense[2] = target.refusal.asc;
				sense[3] = target.refusal.ascq;
				sense[7] = (uint8_t)(offset + 4U);
				if (sense_shape == SENSE_AFTER_OTHER) {
					sense[8] = 0x01U;
					sense[9] = 0x0aU;
				}

				sense[offset] = 0x00U;
				sense[offset + 1U] = 0x0aU;
				if (target.refusal.block_valid)
					sense[offset + 2U] = 0x80U;
				for (i = 0; i < 8U; i++)
					sense[offset + 4U + i] = (uint8_t)(target.refusal.block >> ((7U - i) * 8U));

				length = offset + 12U;
				if (sense_shape == SENSE_CUT)
					length = offset + 8U;
			}
		} else {
			sense[2] = target.refusal.key;
			sense[12] = target.refusal.asc;
			sense[13] = target.refusal.ascq;

			/* The information field of the fixed format, four bytes from byte 3. */
			if (has_block) {
				if (target.refusal.block_valid)
					sense[0] |= 0x80U;
				for (i = 0; i < 4U; i++)
					sense[3U + i] = (uint8_t)(target.refusal.block >> ((3U - i) * 8U));
			}
		}
		sense_refusal = 0;
	}

	/* UNIT ATTENTION, not ready to ready change. */
	if (sense_pending) {
		sense[2] = 0x06U;
		sense[12] = 0x28U;
		sense_pending = 0;
	}

	/* NOT READY, medium not present. */
	if (sense_absent) {
		sense[2] = 0x02U;
		sense[12] = 0x3aU;
		sense_absent = 0;
	}

	/* Reports how much of the sense there is. */
	return length;
}

/*
 * The disk layer.
 */

struct disk *
disk_alloc(void)
{
	CHECK(disks_used < sizeof(disks) / sizeof(disks[0]));
	return &disks[disks_used++];
}

int
disk_alloc_sd_name(
	struct disk *disk)
{
	disk->d_name[0] = 's';
	return 0;
}

int
disk_create(
	struct disk *disk)
{
	(void)disk;
	return 0;
}

int
disk_destroy(
	struct disk *disk)
{
	(void)disk;
	return 0;
}

int
disk_open(
	struct disk *disk)
{
	(void)disk;
	return 0;
}

void
disk_close(
	struct disk *disk)
{
	(void)disk;
}

void
disk_set_identity(
	struct disk *disk,
	const struct disk_identity *identity)
{
	(void)disk;
	(void)identity;
}

void
disk_set_stats_kind(
	struct disk *disk,
	uint32_t kind)
{
	(void)disk;
	(void)kind;
}

int
disk_media_status(
	const struct disk *disk)
{
	return disk->d_media_revoked != 0 ? ENXIO : 0;
}

void
disk_media_revoke(
	struct disk *disk)
{
	if (disk != NULL)
		disk->d_media_revoked = 1;
}

void
disk_media_gone(
	struct disk *disk)
{
	if (disk != NULL)
		disk->d_media_revoked = 1;
}

void
disk_persistence_forget(
	struct disk *disk)
{
	if (disk != NULL)
		proofs_forgotten++;
}

void
bio_complete(
	struct bio *bio,
	int error,
	size_t transferred)
{
	(void)bio;
	(void)transferred;
	request_error = error;
	request_ended++;
}

int
partition_reload(
	struct disk *disk)
{
	(void)disk;
	return 0;
}

int
partition_retire_media(
	struct disk *disk)
{
	CHECK(disk->d_media_revoked != 0);
	return 0;
}

/*
 * The rest of the kernel.  The test runs on one thread, so a lock only
 * checks that it is not taken twice.
 */

void
mutex_lock(
	struct mutex *mutex)
{
	CHECK(mutex->locked == 0);
	mutex->locked = 1;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	CHECK(mutex->locked == 1);
	mutex->locked = 0;
}

void
kern_logf(
	const char *format,
	...)
{
	/* Counts the line that says why a disk takes no more writes. */
	if (strstr(format, "the disk refuses writes until") != NULL)
		refusals_said++;

	/* Counts the line that names a write the medium did not take. */
	if (strstr(format, "the medium did not take a write") != NULL)
		bad_writes_said++;

	/* Counts the line that says what a write failed with that puts others in doubt. */
	if (strstr(format, "a write failed (lba=") != NULL)
		elsewhere_said++;

	/* Counts the lines of the command blocks that could not be sent. */
	if (strstr(format, "BOT CBW error=%d actual=") != NULL)
		unsent_said++;
	if (strstr(format, "more times") != NULL)
		repeats_said++;
}

void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	/* The lines counted above are failures, which are never diagnostics. */
	(void)log_class;
	(void)format;
}

enum drv_usb_device_state
drv_usb_device_state(
	const struct drv_usb_device *device)
{
	(void)device;
	return DRV_USB_STATE_CONFIGURED;
}

#ifdef TEST_DRIVER_UAS

/*
 * The UAS transport.
 */

int
drv_usb_uas_transport_execute(
	struct drv_usb_uas_transport *transport,
	unsigned lun,
	const void *cdb,
	size_t cdb_length,
	enum drv_usb_uas_direction direction,
	void *buffer,
	size_t length,
	unsigned timeout_ms,
	struct drv_usb_uas_result *result)
{
	unsigned opcode;
	int check;
	int error;

	(void)lun;
	(void)cdb_length;
	(void)direction;
	CHECK(timeout_ms != 0);
	kern_memset(result, 0, sizeof(*result));

	/* Keeps the limit the command was given. */
	opcode = ((const uint8_t *)cdb)[0];
	if (first_limit[opcode] == 0)
		first_limit[opcode] = timeout_ms;
	last_limit[opcode] = timeout_ms;

	/* Runs the command; a failed transfer stops the transport. */
	error = target_run(cdb, buffer, length, &result->transferred, &check);
	if (error != 0) {
		transport->stopped = 1;
		return error;
	}

	/* A refused command brings its sense with it. */
	if (check != 0) {
		result->status = (uint8_t)check;
		result->sense_length = target_sense(result->sense);
	}

	/* Succeeded: the command has a status. */
	return 0;
}

int
drv_usb_uas_transport_recover(
	struct drv_usb_uas_transport *transport,
	unsigned timeout_ms)
{
	(void)timeout_ms;
	if (recover_error != 0)
		return recover_error;
	transport->stopped = 0;
	return 0;
}

int
drv_usb_uas_transport_stop(
	struct drv_usb_uas_transport *transport)
{
	transport->stopped = 1;
	return 0;
}

int
drv_usb_uas_transport_init(
	struct drv_usb_uas_transport *transport,
	struct drv_usb_device *device,
	struct drv_usb_endpoint *pipes[4],
	size_t capacity)
{
	(void)device;
	(void)pipes;
	transport->capacity = capacity;
	transport->stopped = 0;
	return 0;
}

int
drv_usb_device_reset(
	struct drv_usb_device *device)
{
	(void)device;
	return 0;
}

int
drv_usb_device_is_tearing_down(
	const struct drv_usb_device *device)
{
	(void)device;
	return 0;
}

#else

/*
 * The USB transfers of the Bulk-Only Transport.
 */

struct drv_usb_urb *
drv_usb_urb_alloc(
	struct drv_usb_device *device,
	struct drv_usb_endpoint *endpoint,
	unsigned iso_count)
{
	struct drv_usb_urb *urb;

	(void)device;
	(void)endpoint;
	(void)iso_count;

	/* The driver takes three at a time and gives all of them back. */
	urb = &urbs[urbs_used % 3U];
	urbs_used++;
	return urb;
}

void
drv_usb_urb_free(
	struct drv_usb_urb *urb)
{
	(void)urb;
}

int
drv_usb_urb_reserve_sync(
	struct drv_usb_urb *urb,
	size_t capacity)
{
	(void)urb;
	(void)capacity;
	return 0;
}

int
drv_usb_urb_reserve_transfer(
	struct drv_usb_urb *urb,
	size_t capacity)
{
	(void)urb;
	(void)capacity;
	return 0;
}

int
drv_usb_urb_setup(
	struct drv_usb_urb *urb,
	void *buffer,
	size_t length,
	unsigned flags,
	unsigned timeout,
	drv_usb_urb_callback_t callback,
	void *argument)
{
	(void)flags;
	CHECK(timeout != 0);
	CHECK(callback == NULL);
	CHECK(argument == NULL);
	urb->buffer = buffer;
	urb->length = length;
	return 0;
}

int
drv_usb_urb_setup_control_flags(
	struct drv_usb_urb *urb,
	const struct drv_usb_control_request *control,
	void *buffer,
	size_t length,
	unsigned flags,
	unsigned timeout,
	drv_usb_urb_callback_t callback,
	void *argument)
{
	int error;

	/* The class reset puts the device back to waiting for a CBW. */
	CHECK(control->request == USB_MASS_STORAGE_RESET);
	current_stage = BOT_STAGE_CBW;
	error = drv_usb_urb_setup(urb, buffer, length, flags, timeout, callback, argument);
	return error;
}

/* Carries one stage of a command: the CBW, its data, or the CSW, in which a failure is seen. */
int
drv_usb_urb_submit(
	struct drv_usb_urb *urb)
{
	struct bot_csw csw;
	size_t moved;
	int error;

	urb->error = 0;
	urb->actual = urb->length;

	/* A control transfer carries nothing here. */
	if (urb == device_state.control_urb)
		return 0;

	/* The command block opens a command. */
	if (current_stage == BOT_STAGE_CBW) {
		/* A device that is gone takes none. */
		if (unsent_error != 0) {
			urb->error = unsent_error;
			urb->actual = 0;
			return 0;
		}

		CHECK(urb == device_state.bulk_out_urb);
		CHECK(urb->length == sizeof(current_cbw));
		kern_memcpy(&current_cbw, urb->buffer, sizeof(current_cbw));
		current_failed = 0;
		current_stage = BOT_STAGE_CSW;
		if (get_le32(current_cbw.transfer_length) != 0)
			current_stage = BOT_STAGE_DATA;
		return 0;
	}

	/* The data runs the command on the target. */
	if (current_stage == BOT_STAGE_DATA) {
		error = target_run(current_cbw.command, urb->buffer, urb->length, &moved, &current_failed);
		urb->error = error;
		urb->actual = moved;
		current_residue = (uint32_t)(urb->length - moved);
		current_stage = BOT_STAGE_CSW;

		/* A command whose data failed is given up by the target as well. */
		if (error != 0)
			current_stage = BOT_STAGE_CBW;

		return 0;
	}

	/* A command without data runs when its status is asked for. */
	CHECK(urb == device_state.bulk_in_urb);
	CHECK(urb->length == sizeof(csw));
	if (get_le32(current_cbw.transfer_length) == 0) {
		current_residue = 0;
		error = target_run(current_cbw.command, NULL, 0, &moved, &current_failed);
		if (error != 0) {
			urb->error = error;
			urb->actual = 0;
			current_stage = BOT_STAGE_CBW;
			return 0;
		}
	}

	/* A REQUEST SENSE takes its time as its status arrives, after its last transfer was given one. */
	if (current_cbw.command[0] == TARGET_SENSE)
		test_ticks += sense_ticks;

	/* The status closes the command. */
	put_le32(csw.signature, BOT_CSW_SIGNATURE);
	kern_memcpy(csw.tag, current_cbw.tag, sizeof(csw.tag));
	put_le32(csw.residue, current_residue);
	csw.status = current_failed ? 1U : 0U;
	kern_memcpy(urb->buffer, &csw, sizeof(csw));
	current_stage = BOT_STAGE_CBW;
	return 0;
}

int
drv_usb_urb_wait_reusable(
	struct drv_usb_urb *urb)
{
	return urb->error;
}

size_t
drv_usb_urb_actual_length(
	const struct drv_usb_urb *urb)
{
	return urb->actual;
}

int
drv_usb_endpoint_clear_halt(
	struct drv_usb_endpoint *endpoint)
{
	(void)endpoint;
	return 0;
}

unsigned
drv_usb_interface_number(
	const struct drv_usb_interface *interface)
{
	(void)interface;
	return 0;
}

unsigned
drv_usb_device_hcd_capabilities(
	const struct drv_usb_device *device)
{
	(void)device;
	return 0;
}

int
drv_usb_trace_enabled(
	uint64_t bits)
{
	(void)bits;
	return 0;
}

const struct partition *
partition_at(
	unsigned index)
{
	(void)index;
	return NULL;
}

int
kern_root_mounted(void)
{
	return 1;
}

void
io_stats_record(
	enum io_stat_event event,
	uint64_t bytes)
{
	(void)event;
	(void)bytes;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

/* Time stands still, unless a scenario lets a REQUEST SENSE take some. */
uint64_t
clock_ticks(void)
{
	return test_ticks;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

#endif
