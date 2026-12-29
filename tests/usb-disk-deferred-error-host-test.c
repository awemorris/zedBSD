/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the SCSI errors a USB UAS disk tells of during the recovery
 * of its transport: deferred errors, and a medium that may be another one.
 */

#include "../src/drivers/usb/usb-uas-disk.c"
#include "../src/drivers/usb/usb-uas-transport.c"
#include "../src/drivers/usb/usb-uas.c"
#include <stdio.h>

void abort(void);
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

#define FAKE_READ		0x88U
#define FAKE_WRITE		0x8aU
#define FAKE_SYNC		0x35U
#define TEST_BLOCK_SIZE		512U
#define TEST_BLOCKS		64U
#define MAX_LOG_COMMANDS	32U

/* One fake URB submitted by the UAS transport. */
struct drv_usb_urb {
	unsigned pipe;
	void *buffer;
	size_t length;
	size_t actual;
	unsigned limit;
	int status;
	int owned;
};

/* One scenario entry in the test table. */
struct scenario {
	const char *name;
	void (*run)(void);
};

/* Fake URB pool for the four UAS pipes. */
static struct drv_usb_urb fake_urbs[4];

/* Driver disk owner and published disk handle under test. */
static struct uas_disk owner_state;
static struct disk test_disk;

/* Simulated millisecond clock. */
static uint64_t now;

/* Last command IU accepted by the fake device. */
static unsigned current_opcode;
static uint16_t current_tag;
static int current_is_tmf;
static uint16_t tmf_tag;
static uint16_t tmf_target_tag;
static int ready_sent;

/* Behavior controls for the fake device. */
static int stall_next_read;
static int stale_iu_pending;
static uint8_t stale_scsi_status;
static uint8_t stale_sense[320];
static size_t stale_sense_len;
static int stale_bad_length;
static int abort_should_fail;

/* Recorded command opcodes that reached the fake device. */
static uint8_t seen_opcodes[MAX_LOG_COMMANDS];
static unsigned seen_count;

/* Counters for driver side effects and BIO completion. */
static unsigned forgot_persistence;
static unsigned refusals_said;
static int request_error;
static int request_ended;

static void reset_env(void);
static void fill_fixed_sense(uint8_t *buf, size_t *len, uint8_t resp, uint8_t key, uint8_t asc, uint8_t ascq);
static void fill_desc_sense(uint8_t *buf, size_t *len, uint8_t resp, uint8_t key, uint8_t asc, uint8_t ascq);
static int submit_bio(enum bio_op op, uint64_t lba, uint32_t count, void *data);
static void step_device(void);
static void scenario_recover_lost_71(void);
static void scenario_recover_lost_73(void);
static void scenario_recover_abort_fail_71(void);
static void scenario_recover_recovered_error(void);
static void scenario_recover_current_70(void);
static void scenario_recover_non_check_condition(void);
static void scenario_recover_bad_length(void);
static void scenario_recover_long_sense(void);
static void expect_medium_closed(uint8_t resp, uint8_t key, uint8_t asc, int pending, int abort_fails);
static void scenario_recover_changed_medium(void);
static void scenario_recover_absent_medium(void);
static void scenario_recover_other_attention(void);
static void scenario_recover_changed_abort_fail(void);

static const struct scenario scenarios[] = {
	{ "recover-lost-71", scenario_recover_lost_71 },
	{ "recover-lost-73", scenario_recover_lost_73 },
	{ "recover-abort-fail-71", scenario_recover_abort_fail_71 },
	{ "recover-recovered-error", scenario_recover_recovered_error },
	{ "recover-current-70", scenario_recover_current_70 },
	{ "recover-non-check-condition", scenario_recover_non_check_condition },
	{ "recover-bad-length", scenario_recover_bad_length },
	{ "recover-long-sense", scenario_recover_long_sense },
	{ "recover-changed-medium", scenario_recover_changed_medium },
	{ "recover-absent-medium", scenario_recover_absent_medium },
	{ "recover-other-attention", scenario_recover_other_attention },
	{ "recover-changed-abort-fail", scenario_recover_changed_abort_fail }
};

/*
 * Lists or runs the requested host test scenario.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned i;
	unsigned count;

	count = (unsigned)(sizeof(scenarios) / sizeof(scenarios[0]));

	/* Lists every scenario name when invoked without arguments. */
	if (argc < 2) {
		for (i = 0; i < count; i++)
			printf("%s\n", scenarios[i].name);
		return 0;
	}

	/* Runs the named scenario. */
	for (i = 0; i < count; i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			scenarios[i].run();
			printf("%s: PASS\n", scenarios[i].name);
			return 0;
		}
	}

	printf("FAIL: unknown scenario %s\n", argv[1]);
	return 1;
}

/* Resets fake device, transport, and disk state for a fresh scenario. */
static void
reset_env(void)
{
	unsigned i;

	kern_memset(fake_urbs, 0, sizeof(fake_urbs));
	for (i = 0; i < 4; i++)
		fake_urbs[i].pipe = i;

	kern_memset(&owner_state, 0, sizeof(owner_state));
	kern_memset(&test_disk, 0, sizeof(test_disk));

	for (i = 0; i < 4; i++)
		owner_state.transport.urbs[i] = &fake_urbs[i];
	owner_state.transport.capacity = 65536U;
	owner_state.transport.next_tag = 1;
	owner_state.transport.stopped = 0;
	owner_state.transport.super_speed = 0;

	owner_state.disk = &test_disk;
	owner_state.blocks = TEST_BLOCKS;
	owner_state.block_size = TEST_BLOCK_SIZE;
	owner_state.policy = DRV_USB_SCSI_FLUSH_SYNC_CACHE;

	test_disk.d_data = &owner_state;
	test_disk.d_block_size = TEST_BLOCK_SIZE;
	test_disk.d_block_count = TEST_BLOCKS;
	test_disk.d_name[0] = 's';
	test_disk.d_name[1] = 'd';
	test_disk.d_name[2] = '0';
	test_disk.d_name[3] = '\0';

	now = 1;
	current_opcode = 0;
	current_tag = 0;
	current_is_tmf = 0;
	tmf_tag = 0;
	tmf_target_tag = 0;
	ready_sent = 0;

	stall_next_read = 0;
	stale_iu_pending = 0;
	stale_scsi_status = 2;
	kern_memset(stale_sense, 0, sizeof(stale_sense));
	stale_sense_len = 0;
	stale_bad_length = 0;
	abort_should_fail = 0;

	kern_memset(seen_opcodes, 0, sizeof(seen_opcodes));
	seen_count = 0;
	forgot_persistence = 0;
	refusals_said = 0;
	request_error = 0;
	request_ended = 0;
}

/* Encodes an 18-byte fixed-format sense buffer. */
static void
fill_fixed_sense(
	uint8_t *buf,
	size_t *len,
	uint8_t resp,
	uint8_t key,
	uint8_t asc,
	uint8_t ascq)
{
	kern_memset(buf, 0, 18);
	buf[0] = resp;
	buf[2] = key;
	buf[7] = 10;
	buf[12] = asc;
	buf[13] = ascq;
	*len = 18;
}

/* Encodes an 8-byte descriptor-format sense buffer. */
static void
fill_desc_sense(
	uint8_t *buf,
	size_t *len,
	uint8_t resp,
	uint8_t key,
	uint8_t asc,
	uint8_t ascq)
{
	kern_memset(buf, 0, 8);
	buf[0] = resp;
	buf[1] = key;
	buf[2] = asc;
	buf[3] = ascq;
	*len = 8;
}

/* Submits one BIO to the UAS disk driver and returns its completion error. */
static int
submit_bio(
	enum bio_op op,
	uint64_t lba,
	uint32_t count,
	void *data)
{
	struct bio bio;
	int before;

	kern_memset(&bio, 0, sizeof(bio));
	bio.b_op = op;
	bio.b_mapped_block = lba;
	bio.b_block_count = count;
	bio.b_data = data;

	before = request_ended;
	(void)uas_submit(&test_disk, &bio);
	CHECK(request_ended == before + 1);
	return request_error;
}

/* Advances the fake UAS device for any pending status or data URB. */
static void
step_device(void)
{
	struct drv_usb_urb *status;
	struct drv_usb_urb *data;
	uint8_t *buf;
	size_t declared;

	status = &fake_urbs[1];

	/* Handles a pending Task Management Function (ABORT TASK). */
	if (current_is_tmf) {
		if (status->status != DRV_USB_URB_PENDING)
			return;

		buf = status->buffer;
		kern_memset(buf, 0, status->length);

		if (stale_iu_pending) {
			stale_iu_pending = 0;
			buf[0] = 3;
			buf[2] = (uint8_t)(tmf_target_tag >> 8);
			buf[3] = (uint8_t)tmf_target_tag;
			buf[6] = stale_scsi_status;
			declared = stale_bad_length ? stale_sense_len + 4U : stale_sense_len;
			buf[14] = (uint8_t)(declared >> 8);
			buf[15] = (uint8_t)declared;
			if (stale_sense_len > 0)
				kern_memcpy(buf + 16, stale_sense, stale_sense_len);
			status->actual = 16U + stale_sense_len;
			status->status = DRV_USB_URB_COMPLETE;
			status->owned = 0;
			return;
		}

		/* Sends the TMF Response IU (complete or failed). */
		buf[0] = 4;
		buf[2] = (uint8_t)(tmf_tag >> 8);
		buf[3] = (uint8_t)tmf_tag;
		buf[7] = abort_should_fail ? 5 : 0;
		status->actual = 8;
		status->status = DRV_USB_URB_COMPLETE;
		status->owned = 0;
		return;
	}

	/* Handles normal High-Speed UAS commands. */
	data = &fake_urbs[current_opcode == FAKE_READ ? 2 : 3];
	if (status->status == DRV_USB_URB_PENDING) {
		if ((current_opcode == FAKE_READ || current_opcode == FAKE_WRITE) &&
		    !ready_sent) {
			buf = status->buffer;
			buf[0] = current_opcode == FAKE_READ ? 6 : 7;
			buf[1] = 0;
			buf[2] = (uint8_t)(current_tag >> 8);
			buf[3] = (uint8_t)current_tag;
			status->actual = 4;
			status->status = DRV_USB_URB_COMPLETE;
			status->owned = 0;
			ready_sent = 1;
			return;
		}

		buf = status->buffer;
		kern_memset(buf, 0, 16);
		buf[0] = 3;
		buf[2] = (uint8_t)(current_tag >> 8);
		buf[3] = (uint8_t)current_tag;
		buf[6] = 0;
		status->actual = 16;
		status->status = DRV_USB_URB_COMPLETE;
		status->owned = 0;
	}

	if ((current_opcode == FAKE_READ || current_opcode == FAKE_WRITE) &&
	    data->status == DRV_USB_URB_PENDING) {
		if (current_opcode == FAKE_READ && stall_next_read) {
			stall_next_read = 0;
			data->status = DRV_USB_URB_STALL;
			data->owned = 0;
			return;
		}
		data->actual = data->length;
		data->status = DRV_USB_URB_COMPLETE;
		data->owned = 0;
	}
}

/* Stale 71h deferred medium error during read recovery blocks writes and flushes. */
static void
scenario_recover_lost_71(void)
{
	uint8_t buf[TEST_BLOCK_SIZE];
	unsigned before_writes;
	int error;

	reset_env();
	kern_memset(buf, 0, sizeof(buf));

	/* Fails a read so the transport stops with a failed tag. */
	stall_next_read = 1;
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error != 0);
	CHECK(owner_state.transport.stopped != 0);
	CHECK(owner_state.flush_error == 0);

	/* Arms a stale 71h deferred MEDIUM ERROR before the ABORT response. */
	stale_iu_pending = 1;
	stale_scsi_status = 2;
	fill_fixed_sense(stale_sense, &stale_sense_len, 0x71U, 0x03U, 0x0cU, 0x00U);

	/* Next read recovers, observes the stale deferred error, and still completes. */
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error == 0);
	CHECK(owner_state.flush_error == EIO);
	CHECK(forgot_persistence == 1);
	CHECK(refusals_said == 1);

	/* Subsequent write and flush are refused without reaching the device. */
	before_writes = seen_count;
	error = submit_bio(BIO_WRITE, 0, 1, buf);
	CHECK(error == EROFS);
	error = submit_bio(BIO_FLUSH, 0, 0, NULL);
	CHECK(error == EROFS);
	CHECK(seen_count == before_writes);

	/* Subsequent read continues to succeed. */
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error == 0);
}

/* Stale 73h descriptor deferred error during read recovery blocks writes and flushes. */
static void
scenario_recover_lost_73(void)
{
	uint8_t buf[TEST_BLOCK_SIZE];
	unsigned before_writes;
	int error;

	reset_env();
	kern_memset(buf, 0, sizeof(buf));

	stall_next_read = 1;
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error != 0);

	stale_iu_pending = 1;
	stale_scsi_status = 2;
	fill_desc_sense(stale_sense, &stale_sense_len, 0x73U, 0x03U, 0x0cU, 0x00U);

	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error == 0);
	CHECK(owner_state.flush_error == EIO);
	CHECK(forgot_persistence == 1);

	before_writes = seen_count;
	error = submit_bio(BIO_WRITE, 0, 1, buf);
	CHECK(error == EROFS);
	error = submit_bio(BIO_FLUSH, 0, 0, NULL);
	CHECK(error == EROFS);
	CHECK(seen_count == before_writes);
}

/* Even if ABORT TASK fails after the stale sense, the deferred loss is recorded. */
static void
scenario_recover_abort_fail_71(void)
{
	uint8_t buf[TEST_BLOCK_SIZE];
	unsigned before_writes;
	int error;

	reset_env();
	kern_memset(buf, 0, sizeof(buf));

	stall_next_read = 1;
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error != 0);

	stale_iu_pending = 1;
	stale_scsi_status = 2;
	abort_should_fail = 1;
	fill_fixed_sense(stale_sense, &stale_sense_len, 0x71U, 0x03U, 0x0cU, 0x00U);

	/* Recovery fails on the ABORT response, yet the lost write is still recorded. */
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error == EIO);
	CHECK(owner_state.flush_error == EIO);
	CHECK(forgot_persistence == 1);

	/* Later write and flush are refused with EROFS without touching the device. */
	before_writes = seen_count;
	error = submit_bio(BIO_WRITE, 0, 1, buf);
	CHECK(error == EROFS);
	error = submit_bio(BIO_FLUSH, 0, 0, NULL);
	CHECK(error == EROFS);
	CHECK(seen_count == before_writes);
}

/* Negative guard 1: stale 71h RECOVERED ERROR does not refuse writes. */
static void
scenario_recover_recovered_error(void)
{
	uint8_t buf[TEST_BLOCK_SIZE];
	int error;

	reset_env();
	kern_memset(buf, 0, sizeof(buf));

	stall_next_read = 1;
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error != 0);

	stale_iu_pending = 1;
	stale_scsi_status = 2;
	fill_fixed_sense(stale_sense, &stale_sense_len, 0x71U, 0x01U, 0x17U, 0x00U);

	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error == 0);
	CHECK(owner_state.flush_error == 0);
	CHECK(forgot_persistence == 0);

	error = submit_bio(BIO_WRITE, 0, 1, buf);
	CHECK(error == 0);
	error = submit_bio(BIO_FLUSH, 0, 0, NULL);
	CHECK(error == 0);
}

/* Negative guard 2: stale 70h current error does not refuse writes. */
static void
scenario_recover_current_70(void)
{
	uint8_t buf[TEST_BLOCK_SIZE];
	int error;

	reset_env();
	kern_memset(buf, 0, sizeof(buf));

	stall_next_read = 1;
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error != 0);

	stale_iu_pending = 1;
	stale_scsi_status = 2;
	fill_fixed_sense(stale_sense, &stale_sense_len, 0x70U, 0x03U, 0x11U, 0x00U);

	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error == 0);
	CHECK(owner_state.flush_error == 0);
	CHECK(forgot_persistence == 0);

	error = submit_bio(BIO_WRITE, 0, 1, buf);
	CHECK(error == 0);
}

/* Negative guard 3a: stale Sense IU without CHECK CONDITION is ignored. */
static void
scenario_recover_non_check_condition(void)
{
	uint8_t buf[TEST_BLOCK_SIZE];
	int error;

	reset_env();
	kern_memset(buf, 0, sizeof(buf));

	stall_next_read = 1;
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error != 0);

	stale_iu_pending = 1;
	stale_scsi_status = 0x08U;
	fill_fixed_sense(stale_sense, &stale_sense_len, 0x71U, 0x03U, 0x0cU, 0x00U);

	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error == 0);
	CHECK(owner_state.transport.recovered_sense_length == 0);
	CHECK(owner_state.flush_error == 0);
	CHECK(forgot_persistence == 0);

	error = submit_bio(BIO_WRITE, 0, 1, buf);
	CHECK(error == 0);
}

/* Negative guard 3b: stale Sense IU with mismatched length is not copied. */
static void
scenario_recover_bad_length(void)
{
	uint8_t buf[TEST_BLOCK_SIZE];
	int error;

	reset_env();
	kern_memset(buf, 0, sizeof(buf));

	stall_next_read = 1;
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error != 0);

	stale_iu_pending = 1;
	stale_scsi_status = 2;
	stale_bad_length = 1;
	fill_fixed_sense(stale_sense, &stale_sense_len, 0x71U, 0x03U, 0x0cU, 0x00U);

	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error == EIO);
	CHECK(owner_state.transport.recovered_sense_length == 0);
	CHECK(owner_state.flush_error == 0);
	CHECK(forgot_persistence == 0);
}

/* A stale sense longer than the kept record is truncated to it and still read. */
static void
scenario_recover_long_sense(void)
{
	uint8_t buf[TEST_BLOCK_SIZE];
	int error;

	reset_env();
	kern_memset(buf, 0, sizeof(buf));

	stall_next_read = 1;
	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error != 0);

	/* A 71h deferred MEDIUM ERROR with 282 bytes after the fixed part. */
	stale_iu_pending = 1;
	stale_scsi_status = 2;
	kern_memset(stale_sense, 0xff, sizeof(stale_sense));
	fill_fixed_sense(stale_sense, &stale_sense_len, 0x71U, 0x03U, 0x0cU, 0x00U);
	stale_sense_len = 300;

	error = submit_bio(BIO_READ, 0, 1, buf);
	CHECK(error == 0);
	CHECK(owner_state.transport.recovered_sense_length == 252U);
	CHECK(owner_state.flush_error == EIO);
	CHECK(forgot_persistence == 1);
}

/*
 * Fails a read, brings one stale sense during the recovery that the next
 * request starts, and expects that request and all later ones to end without
 * a command to the device.  Each kind of request starts the recovery once.
 */
static void
expect_medium_closed(
	uint8_t resp,
	uint8_t key,
	uint8_t asc,
	int pending,
	int abort_fails)
{
	static const enum bio_op ops[] = { BIO_READ, BIO_WRITE, BIO_FLUSH };
	uint8_t buf[TEST_BLOCK_SIZE];
	unsigned before;
	unsigned first;
	unsigned next;
	int error;

	kern_memset(buf, 0, sizeof(buf));
	for (first = 0; first < 3; first++) {
		reset_env();

		/* Fails a read so the transport stops with a failed tag. */
		stall_next_read = 1;
		error = submit_bio(BIO_READ, 0, 1, buf);
		CHECK(error != 0);
		CHECK(owner_state.transport.stopped != 0);
		CHECK(test_disk.d_media_revoked == 0);

		/* Arms the stale sense in front of the ABORT response. */
		stale_iu_pending = 1;
		abort_should_fail = abort_fails;
		if (resp == 0x72U) {
			fill_desc_sense(stale_sense, &stale_sense_len, resp, key, asc, 0x00U);
		} else {
			fill_fixed_sense(stale_sense, &stale_sense_len, resp, key, asc, 0x00U);
		}

		/* The request that recovers the transport meets a closed medium. */
		before = seen_count;
		error = submit_bio(ops[first], 0, 1, buf);
		CHECK(error == ENXIO);
		CHECK(test_disk.d_media_revoked != 0);
		CHECK(owner_state.media_pending == pending);

		/* So does every later one, and no command reached the device. */
		for (next = 0; next < 3; next++) {
			error = submit_bio(ops[next], 0, 1, buf);
			CHECK(error == ENXIO);
		}
		CHECK(seen_count == before);

		/* The log does not speak of refused writes: the medium is gone. */
		CHECK(refusals_said == 0);
	}
}

/* A medium that may be another one takes nothing meant for the old one. */
static void
scenario_recover_changed_medium(void)
{
	expect_medium_closed(0x70U, 0x06U, 0x28U, 1, 0);
	expect_medium_closed(0x72U, 0x06U, 0x28U, 1, 0);
}

/* A medium that was taken out closes the disk, whichever key tells of it. */
static void
scenario_recover_absent_medium(void)
{
	expect_medium_closed(0x70U, 0x02U, 0x3aU, 1, 0);
	expect_medium_closed(0x70U, 0x06U, 0x3aU, 1, 0);
}

/* A reset of the device and an attention told late close the disk as well. */
static void
scenario_recover_other_attention(void)
{
	expect_medium_closed(0x70U, 0x06U, 0x29U, 0, 0);
	expect_medium_closed(0x71U, 0x06U, 0x28U, 0, 0);
}

/* The disk is closed even when the ABORT TASK fails after the sense. */
static void
scenario_recover_changed_abort_fail(void)
{
	expect_medium_closed(0x70U, 0x06U, 0x28U, 1, 1);
}

/*
 * Kernel and USB core stubs.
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
	if (strstr(format, "the disk refuses writes until") != NULL)
		refusals_said++;
}

int
disk_media_status(
	const struct disk *disk)
{
	return disk->d_media_revoked != 0 ? ENXIO : 0;
}

void
disk_media_gone(
	struct disk *disk)
{
	disk->d_media_revoked = 1;
}

void
disk_persistence_forget(
	struct disk *disk)
{
	(void)disk;
	forgot_persistence++;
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

uint64_t
clock_ticks(void)
{
	return now;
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

void
kern_thread_yield(void)
{
	now++;
	step_device();
}

void
kern_thread_sleep_until(
	uint64_t deadline)
{
	if (deadline > now)
		now = deadline;
	else
		now++;
	step_device();
}

int
drv_usb_urb_setup_stream(
	struct drv_usb_urb *urb,
	unsigned stream_id,
	void *buffer,
	size_t length,
	unsigned flags,
	unsigned timeout,
	drv_usb_urb_callback_t callback,
	void *argument)
{
	(void)stream_id;
	(void)flags;
	(void)callback;
	(void)argument;
	if (urb->status == DRV_USB_URB_PENDING || urb->owned)
		return EBUSY;
	urb->buffer = buffer;
	urb->length = length;
	urb->limit = timeout;
	urb->actual = 0;
	urb->status = DRV_USB_URB_IDLE;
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
	return drv_usb_urb_setup_stream(urb, 0, buffer, length, flags, timeout, callback, argument);
}

int
drv_usb_urb_submit(
	struct drv_usb_urb *urb)
{
	const uint8_t *bytes;

	urb->status = DRV_USB_URB_PENDING;
	urb->owned = 1;
	if (urb->pipe != 0)
		return 0;

	bytes = urb->buffer;
	if (bytes[0] == 5) {
		current_is_tmf = 1;
		tmf_tag = (uint16_t)(((unsigned)bytes[2] << 8) | bytes[3]);
		tmf_target_tag = (uint16_t)(((unsigned)bytes[6] << 8) | bytes[7]);
	} else {
		current_is_tmf = 0;
		current_tag = (uint16_t)(((unsigned)bytes[2] << 8) | bytes[3]);
		current_opcode = bytes[16];
		ready_sent = 0;
		if (seen_count < MAX_LOG_COMMANDS)
			seen_opcodes[seen_count++] = (uint8_t)current_opcode;
	}

	urb->actual = urb->length;
	urb->status = DRV_USB_URB_COMPLETE;
	urb->owned = 0;
	return 0;
}

int
drv_usb_urb_cancel(
	struct drv_usb_urb *urb)
{
	if (urb->status != DRV_USB_URB_PENDING)
		return EINVAL;
	urb->status = DRV_USB_URB_CANCELLED;
	urb->owned = 0;
	return 0;
}

int
drv_usb_urb_wait_reusable(
	struct drv_usb_urb *urb)
{
	uint64_t deadline;

	deadline = now + urb->limit;
	while (urb->status == DRV_USB_URB_PENDING && now < deadline) {
		now++;
		step_device();
	}

	if (urb->status == DRV_USB_URB_PENDING) {
		(void)drv_usb_urb_cancel(urb);
		urb->status = DRV_USB_URB_TIMEOUT;
	}

	if (urb->status == DRV_USB_URB_COMPLETE)
		return 0;
	if (urb->status == DRV_USB_URB_STALL)
		return EPIPE;
	if (urb->status == DRV_USB_URB_CANCELLED)
		return EIO;
	return ETIMEDOUT;
}

int
drv_usb_urb_drain(
	struct drv_usb_urb *urb,
	unsigned timeout_ms)
{
	if (urb->owned) {
		now += timeout_ms;
		return ETIMEDOUT;
	}
	return 0;
}

enum drv_usb_urb_status
drv_usb_urb_status(
	const struct drv_usb_urb *urb)
{
	return urb->status;
}

size_t
drv_usb_urb_actual_length(
	const struct drv_usb_urb *urb)
{
	return urb->actual;
}

struct drv_usb_device *
drv_usb_urb_device(
	const struct drv_usb_urb *urb)
{
	(void)urb;
	return owner_state.device;
}

int
drv_usb_device_is_tearing_down(
	const struct drv_usb_device *device)
{
	(void)device;
	return 0;
}

int
drv_usb_device_reset(
	struct drv_usb_device *device)
{
	(void)device;
	return EIO;
}

void
drv_usb_urb_free(
	struct drv_usb_urb *urb)
{
	(void)urb;
}
