/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How the UAS disk driver and its transport run commands, over fake URBs.
 *
 * The driver is built as it is, included below: src/drivers/usb/usb-uas-disk.c,
 * usb-uas-transport.c and usb-uas.c.  The device is the fake URB queue in this
 * file: it reads the command IU, and answers with READY, data and sense IUs on
 * the pipes (with streams on SuperSpeed) as it is told to.  Time is a count of
 * milliseconds that the fake waits and yields move on; a command is given the
 * limit the driver chooses for it.
 *
 * Without an argument the scenarios are listed:
 *
 *   alone-high-early   a write refused before its data, High Speed
 *   alone-high-late    a write refused after its data, High Speed
 *   alone-high-race    a write refused while its data is under way, High Speed
 *   alone-super-early  the same three on SuperSpeed; the last one also has the
 *   alone-super-late   data end while its cancellation is asked for
 *   alone-super-race
 *   stop-high-stall    the data pipe stalls
 *   stop-super-stall
 *   stop-super-cancel  the data cannot be cancelled after a refusal
 *   stuck-cancel       nothing answers and nothing can be cancelled (SuperSpeed)
 *   foreign-block-high a refused write names a block outside its range
 *   foreign-block-super
 *   slow-write-high    a write answers after 20 seconds
 *   slow-write-super
 *   slow-flush-high    a cache flush answers after 50 seconds
 *   slow-flush-super
 *   silent-write-high  a write is never answered
 *   silent-write-super
 *   silent-command     the command IU of a flush is never taken (SuperSpeed)
 *   slow-sleeps        how a SuperSpeed wait passes the time
 *   unplugged          the device is taken away during a SuperSpeed wait
 *
 * Build and run it with tests/usb-uas-transport-host-test.sh.  The last line
 * of a scenario that passes is "NAME: PASS".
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

/* The SCSI commands the device knows. */
#define FAKE_READ		0x88U
#define FAKE_WRITE		0x8aU
#define FAKE_SYNC		0x35U

/* The request: its blocks and their size. */
#define TEST_LBA		8U
#define TEST_BLOCKS		8U
#define TEST_BLOCK_SIZE		512U

/* The limits the design gives, in milliseconds. */
#define TEST_RW_LIMIT		30000U
#define TEST_IU_LIMIT		5000U

/* What the device does with a command of one opcode. */
enum mode {
	MODE_GOOD,
	MODE_CHECK_EARLY,
	MODE_CHECK_LATE,
	MODE_CANCEL_RACE,
	MODE_CANCEL_FAIL,
	MODE_STUCK,
	MODE_DATA_STALL,
	MODE_NO_ANSWER,
	MODE_NO_COMMAND,
	MODE_SLOW
};

/* One transfer as the driver described it, how it ended, and its limit. */
struct drv_usb_urb {
	unsigned pipe;
	void *buffer;
	size_t length;
	size_t actual;
	unsigned stream;
	unsigned limit;
	int status;
	int owned;
};

/* One name a scenario is asked for by, the function that runs it, and its speed. */
struct scenario {
	const char *name;
	void (*run)(void);
	int super_speed;
};

/* The four pipes of the device: command, status, data-in and data-out. */
static struct drv_usb_urb fake_urbs[4];

/* The driver's state of the one device and the disk it published. */
static struct uas_disk owner_state;
static struct disk test_disk;

/* The speed of the scenario, and the behavior armed for one opcode. */
static int fake_super_speed;
static unsigned armed_opcode;
static enum mode armed_mode;
static unsigned armed_delay;

/* The command under way: its opcode, its tag, and the tag the next one must have. */
static unsigned current_opcode;
static unsigned current_tag;
static unsigned expected_tag;
static int ready_sent;
static uint64_t answer_at;

/* The time in milliseconds, and when the device is taken away (0: never). */
static uint64_t now;
static uint64_t unplug_at;
static int torn;

/* How often the driver yielded and slept, and what it was told to wait for the command IU. */
static unsigned yields;
static unsigned sleeps;
static unsigned command_limit;

/* How often the driver said a disk refuses writes, and that a write met a bad medium. */
static unsigned refusals_said;
static unsigned bad_writes_said;
static unsigned writes_seen;

/* The first byte of the data the device took. */
static uint8_t taken;

/* The sense of a refusal: whether the information is valid, and its value. */
static uint8_t info_valid;
static uint32_t info_block;

/* The answer of the last request, and how often one ended. */
static int request_error;
static int request_ended;

static void scenario_alone_high_early(void);
static void scenario_alone_high_late(void);
static void scenario_alone_high_race(void);
static void scenario_alone_super_early(void);
static void scenario_alone_super_late(void);
static void scenario_alone_super_race(void);
static void scenario_stop_stall(void);
static void scenario_stop_cancel(void);
static void scenario_stuck_cancel(void);
static void scenario_foreign_block(void);
static void scenario_slow_write(void);
static void scenario_slow_flush(void);
static void scenario_silent_write(void);
static void scenario_silent_command(void);
static void scenario_slow_sleeps(void);
static void scenario_unplugged(void);
static void alone(enum mode mode);
static void setup(int super_speed);
static void arm(unsigned opcode, enum mode mode, unsigned delay);
static int request(enum bio_op op, uint8_t fill);
static enum mode current_mode(void);
static void command_taken(const uint8_t *wire);
static void put_status(struct drv_usb_urb *urb, uint8_t scsi_status);
static void put_ready(struct drv_usb_urb *urb);
static void complete_data(struct drv_usb_urb *urb);
static void device_step(void);
static void step_super(void);
static void step_high(void);
static void expect_refused(void);
static void expect_retired(void);

/* The scenarios by name. */
static const struct scenario scenarios[] = {
	{ "alone-high-early", scenario_alone_high_early, 0 },
	{ "alone-high-late", scenario_alone_high_late, 0 },
	{ "alone-high-race", scenario_alone_high_race, 0 },
	{ "alone-super-early", scenario_alone_super_early, 1 },
	{ "alone-super-late", scenario_alone_super_late, 1 },
	{ "alone-super-race", scenario_alone_super_race, 1 },
	{ "stop-high-stall", scenario_stop_stall, 0 },
	{ "stop-super-stall", scenario_stop_stall, 1 },
	{ "stop-super-cancel", scenario_stop_cancel, 1 },
	{ "stuck-cancel", scenario_stuck_cancel, 1 },
	{ "foreign-block-high", scenario_foreign_block, 0 },
	{ "foreign-block-super", scenario_foreign_block, 1 },
	{ "slow-write-high", scenario_slow_write, 0 },
	{ "slow-write-super", scenario_slow_write, 1 },
	{ "slow-flush-high", scenario_slow_flush, 0 },
	{ "slow-flush-super", scenario_slow_flush, 1 },
	{ "silent-write-high", scenario_silent_write, 0 },
	{ "silent-write-super", scenario_silent_write, 1 },
	{ "silent-command", scenario_silent_command, 1 },
	{ "slow-sleeps", scenario_slow_sleeps, 1 },
	{ "unplugged", scenario_unplugged, 1 },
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
			setup(scenarios[index].super_speed);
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

/* A write refused before its data, High Speed. */
static void
scenario_alone_high_early(void)
{
	alone(MODE_CHECK_EARLY);
}

/* A write refused after its data, High Speed. */
static void
scenario_alone_high_late(void)
{
	alone(MODE_CHECK_LATE);
}

/* A write refused while its data is under way, High Speed. */
static void
scenario_alone_high_race(void)
{
	alone(MODE_CANCEL_RACE);
}

/* A write refused before its data, SuperSpeed. */
static void
scenario_alone_super_early(void)
{
	alone(MODE_CHECK_EARLY);
}

/* A write refused after its data, SuperSpeed. */
static void
scenario_alone_super_late(void)
{
	alone(MODE_CHECK_LATE);
}

/* A write refused whose data ends while it is being cancelled, SuperSpeed. */
static void
scenario_alone_super_race(void)
{
	alone(MODE_CANCEL_RACE);
}

/*
 * Ten writes that meet a bad sector: each answers EIO soon, and the writes,
 * flushes and reads between them go on, with the tags in order.
 */
static void
alone(
	enum mode mode)
{
	uint64_t before;
	unsigned round;
	int error;

	for (round = 0; round < 10U; round++) {
		/* The write that meets the bad sector. */
		arm(FAKE_WRITE, mode, 0);
		before = now;
		error = request(BIO_WRITE, 0xee);
		CHECK(error == EIO);
		CHECK(now - before < 500U);
		CHECK(owner_state.flush_error == 0);
		CHECK(owner_state.transport.stopped == 0);

		/* The next write goes to the device with its own bytes. */
		arm(FAKE_WRITE, MODE_GOOD, 0);
		error = request(BIO_WRITE, (uint8_t)(round + 1U));
		CHECK(error == 0);
		CHECK(taken == round + 1U);
		if (round % 2U != 0) {
			error = request(BIO_FLUSH, 0);
			CHECK(error == 0);
		}

		if (round % 3U == 0) {
			error = request(BIO_READ, 0);
			CHECK(error == 0);
		}
	}

	/* Every write reached the device once. */
	CHECK(bad_writes_said == 10U);
	CHECK(refusals_said == 0U);
	CHECK(writes_seen == 20U);
}

/* A stall of the data pipe stops the transport, and the disk refuses. */
static void
scenario_stop_stall(void)
{
	int error;

	arm(FAKE_WRITE, MODE_DATA_STALL, 0);
	error = request(BIO_WRITE, 0xee);
	CHECK(error == EPIPE);
	expect_refused();
}

/* Data that cannot be cancelled after a refusal stops the transport. */
static void
scenario_stop_cancel(void)
{
	int error;

	arm(FAKE_WRITE, MODE_CANCEL_FAIL, 0);
	error = request(BIO_WRITE, 0xee);
	CHECK(error == ETIMEDOUT);
	expect_refused();
}

/*
 * When nothing answers and nothing can be cancelled, the write still ends a few
 * seconds after its limit, not after several limits.
 */
static void
scenario_stuck_cancel(void)
{
	uint64_t before;
	int error;

	arm(FAKE_WRITE, MODE_STUCK, 0);
	before = now;
	error = request(BIO_WRITE, 0xee);
	CHECK(error == ETIMEDOUT);
	CHECK(now - before >= TEST_RW_LIMIT);
	CHECK(now - before < TEST_RW_LIMIT + 6000U);
	expect_refused();
}

/* A refusal that names a block outside the write does not stay with it. */
static void
scenario_foreign_block(void)
{
	int error;

	/* The device names block 4000 for a write of the blocks 8 to 15. */
	info_valid = 1;
	info_block = 4000U;
	arm(FAKE_WRITE, MODE_CHECK_EARLY, 0);
	error = request(BIO_WRITE, 0xee);
	CHECK(error == EIO);
	CHECK(bad_writes_said == 0U);
	expect_refused();
}

/* A write that answers after twenty seconds succeeds. */
static void
scenario_slow_write(void)
{
	uint64_t before;
	int error;

	arm(FAKE_WRITE, MODE_SLOW, 20000U);
	before = now;
	error = request(BIO_WRITE, 0x5a);
	CHECK(error == 0);
	CHECK(now - before >= 20000U);
	CHECK(taken == 0x5a);
	CHECK(owner_state.flush_error == 0);
}

/* A cache flush that answers after fifty seconds succeeds. */
static void
scenario_slow_flush(void)
{
	uint64_t before;
	int error;

	arm(FAKE_SYNC, MODE_SLOW, 50000U);
	before = now;
	error = request(BIO_FLUSH, 0);
	CHECK(error == 0);
	CHECK(now - before >= 50000U);
	CHECK(owner_state.flush_error == 0);
}

/* A write that is never answered ends at its limit, and the disk refuses. */
static void
scenario_silent_write(void)
{
	uint64_t before;
	int error;

	arm(FAKE_WRITE, MODE_NO_ANSWER, 0);
	before = now;
	error = request(BIO_WRITE, 0xee);
	CHECK(error == ETIMEDOUT);
	CHECK(now - before >= TEST_RW_LIMIT);
	CHECK(now - before < TEST_RW_LIMIT + 6000U);
	expect_retired();
	expect_refused();
}

/* The wait for the command IU of a flush is short, whatever the flush may take. */
static void
scenario_silent_command(void)
{
	uint64_t before;
	int error;

	arm(FAKE_SYNC, MODE_NO_COMMAND, 0);
	before = now;
	error = request(BIO_FLUSH, 0);
	CHECK(error == ETIMEDOUT);
	CHECK(command_limit == TEST_IU_LIMIT);
	CHECK(now - before >= TEST_IU_LIMIT);
	CHECK(now - before < TEST_IU_LIMIT + 1000U);
}

/* A SuperSpeed wait yields for its first 20 ms, one a millisecond here, and then sleeps. */
static void
scenario_slow_sleeps(void)
{
	int error;

	arm(FAKE_WRITE, MODE_NO_ANSWER, 0);
	error = request(BIO_WRITE, 0xee);
	CHECK(error == ETIMEDOUT);
	CHECK(yields == 20U);
	CHECK(sleeps >= 29000U);
}

/* A device taken away during a wait ends the command at once. */
static void
scenario_unplugged(void)
{
	int error;

	arm(FAKE_WRITE, MODE_NO_ANSWER, 0);
	unplug_at = now + 5000U;
	error = request(BIO_WRITE, 0xee);
	CHECK(error == ENODEV);
	CHECK(torn != 0);
	CHECK(now - unplug_at < 1000U);
	expect_retired();
}

/* Sets up a published disk over fake URBs of one speed. */
static void
setup(
	int super_speed)
{
	unsigned index;

	fake_super_speed = super_speed;
	now = 1;
	expected_tag = 1;

	/* The transport as init leaves it, over the fake URBs. */
	for (index = 0; index < 4U; index++) {
		fake_urbs[index].pipe = index;
		owner_state.transport.urbs[index] = &fake_urbs[index];
	}
	owner_state.transport.super_speed = super_speed;
	owner_state.transport.next_tag = 1;
	owner_state.transport.capacity = 65536;

	/* The disk as publishing leaves it. */
	test_disk.d_data = &owner_state;
	owner_state.disk = &test_disk;
	owner_state.blocks = 65536;
	owner_state.block_size = TEST_BLOCK_SIZE;
	owner_state.policy = DRV_USB_SCSI_FLUSH_SYNC_CACHE;
}

/* Says what the device does with the next commands of one opcode. */
static void
arm(
	unsigned opcode,
	enum mode mode,
	unsigned delay)
{
	armed_opcode = opcode;
	armed_mode = mode;
	armed_delay = delay;
}

/* Sends one request to the disk and reports its answer. */
static int
request(
	enum bio_op op,
	uint8_t fill)
{
	static uint8_t block[TEST_BLOCKS * TEST_BLOCK_SIZE];
	struct bio bio;
	int ended;
	int error;

	/* Describes the request; a flush names no block. */
	kern_memset(&bio, 0, sizeof(bio));
	kern_memset(block, fill, sizeof(block));
	bio.b_op = op;
	bio.b_disk = &test_disk;
	if (op != BIO_FLUSH) {
		bio.b_mapped_block = TEST_LBA;
		bio.b_block_count = TEST_BLOCKS;
		bio.b_data = block;
	}

	/* The driver ends every request before it returns. */
	taken = 0;
	ended = request_ended;
	error = uas_submit(&test_disk, &bio);
	CHECK(error == 0);
	CHECK(request_ended == ended + 1);

	/* Reports the answer the request got. */
	return request_error;
}

/* Checks that the disk refuses writes and flushes, and said so once. */
static void
expect_refused(void)
{
	int error;

	CHECK(owner_state.flush_error != 0);
	CHECK(refusals_said == 1U);
	error = request(BIO_WRITE, 1);
	CHECK(error == EROFS);
	error = request(BIO_FLUSH, 0);
	CHECK(error == EROFS);
}

/*
 * Checks that the status and the data URB of a write that was given up are
 * back from the controller.
 */
static void
expect_retired(void)
{
	CHECK(fake_urbs[1].status != DRV_USB_URB_PENDING);
	CHECK(fake_urbs[1].owned == 0);
	CHECK(fake_urbs[3].status != DRV_USB_URB_PENDING);
	CHECK(fake_urbs[3].owned == 0);
}

/* The behavior the device has for the command under way. */
static enum mode
current_mode(void)
{
	/* Only the armed opcode is treated specially. */
	if (current_opcode == armed_opcode)
		return armed_mode;

	/* Every other command goes through. */
	return MODE_GOOD;
}

/* Reads a command IU: checks that its tag is the one that follows the last. */
static void
command_taken(
	const uint8_t *wire)
{
	unsigned last;

	current_tag = (unsigned)(wire[2] << 8) | wire[3];
	current_opcode = wire[16];
	ready_sent = 0;

	/* A tag runs from 1 to 3 on SuperSpeed and to 65535 else. */
	CHECK(current_tag == expected_tag);
	last = fake_super_speed ? 3U : 65535U;
	expected_tag = current_tag == last ? 1U : current_tag + 1U;

	if (current_opcode == FAKE_WRITE)
		writes_seen++;

	answer_at = 0;
	if (current_mode() == MODE_SLOW)
		answer_at = now + armed_delay;
}

/* Ends a status URB with a Sense IU of the given SCSI status. */
static void
put_status(
	struct drv_usb_urb *urb,
	uint8_t scsi_status)
{
	uint8_t *bytes;

	bytes = urb->buffer;
	kern_memset(bytes, 0, urb->length);
	bytes[0] = 3;
	bytes[2] = (uint8_t)(current_tag >> 8);
	bytes[3] = (uint8_t)current_tag;
	bytes[6] = scsi_status;
	urb->actual = 16;

	/* A current MEDIUM ERROR in the fixed format, with the information when told. */
	if (scsi_status != 0) {
		bytes[15] = 18;
		bytes[16] = 0x70;
		if (info_valid != 0) {
			bytes[16] = 0xf0;
			bytes[19] = (uint8_t)(info_block >> 24);
			bytes[20] = (uint8_t)(info_block >> 16);
			bytes[21] = (uint8_t)(info_block >> 8);
			bytes[22] = (uint8_t)info_block;
		}

		bytes[18] = 0x03;
		bytes[23] = 10;
		bytes[28] = 0x0c;
		urb->actual = 34;
	}

	urb->status = DRV_USB_URB_COMPLETE;
	urb->owned = 0;
}

/* Ends a status URB with the READY IU of the command's direction. */
static void
put_ready(
	struct drv_usb_urb *urb)
{
	uint8_t *bytes;

	bytes = urb->buffer;
	bytes[0] = current_opcode == FAKE_READ ? 6 : 7;
	bytes[1] = 0;
	bytes[2] = (uint8_t)(current_tag >> 8);
	bytes[3] = (uint8_t)current_tag;
	urb->actual = 4;
	urb->status = DRV_USB_URB_COMPLETE;
	urb->owned = 0;
	ready_sent = 1;
}

/* Moves all of a data URB. */
static void
complete_data(
	struct drv_usb_urb *urb)
{
	taken = *(uint8_t *)urb->buffer;
	urb->actual = urb->length;
	urb->status = DRV_USB_URB_COMPLETE;
	urb->owned = 0;
}

/* One step of the device, taken whenever time moves on. */
static void
device_step(void)
{
	/* The device may be taken away while it is being waited for. */
	if (unplug_at != 0 && now >= unplug_at)
		torn = 1;

	/* A slow device does nothing until it answers. */
	if (answer_at != 0 && now < answer_at)
		return;

	switch (current_mode()) {
	case MODE_NO_ANSWER:
	case MODE_NO_COMMAND:
	case MODE_STUCK:
		return;
	default:
		break;
	}

	if (fake_super_speed)
		step_super();
	else
		step_high();
}

/* On SuperSpeed the status and the data are queued together, with streams. */
static void
step_super(void)
{
	struct drv_usb_urb *status;
	struct drv_usb_urb *data;
	int has_data;
	enum mode mode;

	status = &fake_urbs[1];
	data = &fake_urbs[current_opcode == FAKE_READ ? 2 : 3];
	has_data = current_opcode == FAKE_READ || current_opcode == FAKE_WRITE;
	mode = current_mode();
	if (status->status == DRV_USB_URB_PENDING)
		CHECK(status->stream == current_tag);
	if (has_data && data->status == DRV_USB_URB_PENDING)
		CHECK(data->stream == current_tag);

	switch (mode) {
	case MODE_GOOD:
	case MODE_SLOW:
	case MODE_CHECK_LATE:
		if (has_data && data->status == DRV_USB_URB_PENDING) {
			complete_data(data);
			return;
		}

		if (status->status == DRV_USB_URB_PENDING)
			put_status(status, mode == MODE_CHECK_LATE ? 2 : 0);
		break;
	case MODE_CHECK_EARLY:
	case MODE_CANCEL_RACE:
	case MODE_CANCEL_FAIL:
		if (status->status == DRV_USB_URB_PENDING && data->status == DRV_USB_URB_PENDING)
			put_status(status, 2);
		break;
	case MODE_DATA_STALL:
		if (data->status == DRV_USB_URB_PENDING) {
			data->status = DRV_USB_URB_STALL;
			data->owned = 0;
		}
		break;
	default:
		break;
	}
}

/* On High Speed the device asks for the data with a READY IU and then answers. */
static void
step_high(void)
{
	struct drv_usb_urb *status;
	struct drv_usb_urb *data;
	int has_data;
	enum mode mode;

	status = &fake_urbs[1];
	data = &fake_urbs[current_opcode == FAKE_READ ? 2 : 3];
	has_data = current_opcode == FAKE_READ || current_opcode == FAKE_WRITE;
	mode = current_mode();
	if (status->status == DRV_USB_URB_PENDING) {
		if (mode == MODE_CHECK_EARLY || mode == MODE_CANCEL_RACE) {
			put_status(status, 2);
			return;
		}

		if (has_data && !ready_sent) {
			put_ready(status);
			return;
		}

		put_status(status, mode == MODE_CHECK_LATE ? 2 : 0);
	}

	if (has_data && data->status == DRV_USB_URB_PENDING) {
		if (mode == MODE_DATA_STALL) {
			data->status = DRV_USB_URB_STALL;
			data->owned = 0;
			return;
		}

		complete_data(data);
	}
}

/*
 * The kernel the driver is built against.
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
	if (strstr(format, "the medium did not take a write") != NULL)
		bad_writes_said++;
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

/* A yield takes a millisecond, in which the device takes a step. */
void
kern_thread_yield(void)
{
	yields++;
	now++;
	device_step();
}

void
kern_thread_sleep_until(
	uint64_t deadline)
{
	sleeps++;
	if (deadline > now)
		now = deadline;
	else
		now++;

	device_step();
}

/*
 * The URBs.
 */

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
	(void)flags;
	(void)callback;
	(void)argument;
	if (urb->status == DRV_USB_URB_PENDING || urb->owned)
		return EBUSY;

	urb->buffer = buffer;
	urb->length = length;
	urb->stream = stream_id;
	urb->limit = timeout;
	urb->actual = 0;
	urb->status = DRV_USB_URB_IDLE;
	if (urb->pipe == 0)
		command_limit = timeout;

	/* Succeeded. */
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
	int error;

	error = drv_usb_urb_setup_stream(urb, 0, buffer, length, flags, timeout, callback, argument);
	return error;
}

/* The command pipe takes a command IU at once, unless the device is told not to. */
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
	command_taken(bytes);
	if (current_mode() == MODE_NO_COMMAND)
		return 0;

	urb->actual = urb->length;
	urb->status = DRV_USB_URB_COMPLETE;
	urb->owned = 0;

	/* Succeeded. */
	return 0;
}

int
drv_usb_urb_cancel(
	struct drv_usb_urb *urb)
{
	enum mode mode;

	if (urb->status != DRV_USB_URB_PENDING)
		return EINVAL;

	mode = current_mode();
	if (mode == MODE_CANCEL_RACE && urb->pipe == 3) {
		complete_data(urb);
		return EBUSY;
	}

	if (mode == MODE_CANCEL_FAIL && urb->pipe == 3)
		return EIO;
	if (mode == MODE_STUCK && urb->pipe != 0)
		return EIO;

	urb->status = DRV_USB_URB_CANCELLED;
	urb->owned = 0;

	/* Succeeded. */
	return 0;
}

/*
 * Waits as the core does: the limit counts from this call, then the transfer is
 * cancelled; one that cannot be cancelled takes another second to give up.
 */
int
drv_usb_urb_wait_reusable(
	struct drv_usb_urb *urb)
{
	uint64_t deadline;
	int error;

	deadline = now + urb->limit;
	while (urb->status == DRV_USB_URB_PENDING && now < deadline) {
		now++;
		device_step();
	}

	if (urb->status == DRV_USB_URB_PENDING) {
		error = drv_usb_urb_cancel(urb);
		if (error != 0) {
			now += 1000U;
			return error;
		}

		urb->status = DRV_USB_URB_TIMEOUT;
	}

	switch (urb->status) {
	case DRV_USB_URB_COMPLETE:
		return 0;
	case DRV_USB_URB_STALL:
		return EPIPE;
	case DRV_USB_URB_CANCELLED:
		return EIO;
	default:
		break;
	}

	/* The transfer was given up at its limit. */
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

	/* Succeeded. */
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
	return torn;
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
