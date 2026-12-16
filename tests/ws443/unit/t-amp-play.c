/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the speaker amplifier's start, firmware download, playback,
 * protection check, suspend and shutdown, against the SoundWire manager
 * model with the codec behind it, the model of the codec's SPI master and two
 * models of the amplifier whose firmware takes mailbox commands, whose power
 * state moves, and whose memories hold what is written.
 *
 * The expected register traces are written out by hand.  A start reads the
 * identity (nine reads, the first two to wake the amplifier), masks the
 * interrupts nothing listens to, reads the 12 unique-identifier bytes, resets
 * the amplifier with two writes and nothing in between, waits for it, and
 * only then writes the registers the reset put back and the serial port's
 * values.  A download of a missing firmware shuts the firmware down, writes
 * the program image in transfers of at most 1 KiB, reads the algorithm list
 * from the firmware's memory, writes the tuning image where the algorithms
 * are, resets, writes the registers again and tells the firmware to read its
 * tuning; a running firmware is neither shut down nor reset.
 *
 * The level word is a signed 10-bit number of quarter decibels in bits 15:6,
 * so -8 is 1016 = 0x3F8, giving 0xFE00; -20 is 1004 = 0x3EC, giving 0xFB00;
 * -1 is 0x3FF, giving 0xFFC0; and the lowest level, -400, is 624 = 0x270,
 * giving 0x9C00.
 */

#include <errno.h>
#include <pthread.h>
#include <string.h>

#include "ampmodel.h"
#include "check.h"
#include "fake-kern.h"
#include "sdwmodel.h"

#include "ace-internal.h"

#define WINDOW		0x30100U

/* The amplifier's registers and the values of the firmware's commands. */
#define A_DEVID		0x00000000U
#define A_REVID		0x00000004U
#define A_OTPID		0x00000010U
#define A_IRQ1		0x0000E004U
#define A_EINT_1	0x0000E010U
#define A_EINT_4	0x0000E01CU
#define A_EINT_8	0x0000E02CU
#define A_MASK_1	0x0000E090U
#define A_MASK_8	0x0000E0ACU
#define A_MASK_18	0x0000E0D4U
#define A_MASK_20	0x0000E0DCU
#define A_MBOX_1_RAW	0x00011000U
#define A_MBOX_1	0x00011020U
#define A_MBOX_2	0x00011024U
#define A_RESTRICT	0x000190F0U
#define A_OTP		0x000300D4U
#define A_DP3_1		0x00004C70U
#define A_DP3_2		0x00004C74U
#define A_DP3_3		0x00004C78U
#define A_DP3_4		0x00004C7CU
#define A_ASP_EN1	0x00004800U
#define A_ASP_CTL1	0x00004804U
#define A_ASP_CTL2	0x00004808U
#define A_ASP_CTL3	0x0000480CU
#define A_ASP_FR1	0x00004810U
#define A_ASP_FR5	0x00004820U
#define A_ASP_DAT1	0x00004830U
#define A_ASP_DAT5	0x00004840U
#define A_ASP_TX1	0x00004C20U
#define A_ASP_TX2	0x00004C24U
#define A_ASP_TX3	0x00004C28U
#define A_ASP_TX4	0x00004C2CU
#define A_FW_VER	0x02800010U
#define A_ALG_LIST	0x02800000U
#define A_MUTE		0x03400024U
#define A_VOLUME	0x0340002CU
#define A_POSTURE	0x03400094U
#define A_PS		0x03400150U
#define A_PROTECTION	0x034000D8U
#define A_B2_HALO	0x02803D20U
#define A_B2_PM		0x02804678U

/* The source of the tweeter part of the sound, the first transmit output of the signal processor. */
#define SRC_DSP1TX1	0x00000032U

#define CMD_RESET	0x02000007U
#define CMD_PING	0x0A000000U
#define CMD_PREVENT	0x02000003U
#define CMD_SHUTDOWN	0x02000005U
#define CMD_PLAY	0x0B000001U
#define CMD_PAUSE	0x0B000002U
#define CMD_REINIT	0x0B000003U

/* Where the images put their data, worked out by hand in the comments below. */
#define PM_BASE		0x03800000U

static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

static struct sdwmodel model;
static struct sdw_cdns cdns;
static struct sdw_bus bus;
static struct cs42l43 codec;
static struct ampspi spi;
static struct cs35l56 amp[2];
static struct mutex amp_mutex;

/* One thing the trace of register accesses must show. */
enum want_kind {
	T_READ,
	T_WRITE,
	T_POLL,
	T_RUN,
	T_READ_RUN
};

/*
 * T_READ and T_WRITE: one access.  T_POLL: one or more reads of the address.
 * T_RUN: value consecutive word writes from the address.  T_READ_RUN: value
 * consecutive word reads from the address.
 */
struct want {
	enum want_kind kind;
	uint32_t address;
	uint32_t value;
};

#define RD(address)		{ T_READ, (address), 0 }
#define WR(address, value)	{ T_WRITE, (address), (value) }
#define POLL(address)		{ T_POLL, (address), 0 }
#define WRUN(address, count)	{ T_RUN, (address), (count) }
#define RRUN(address, count)	{ T_READ_RUN, (address), (count) }

/* The state of the cancel port of a test. */
struct cancel_state {
	unsigned calls;
	unsigned stop_at;
};

static int trace_broken;

/*
 * The manager model is one fake with no locks of its own, so every access to
 * it goes through one host mutex.  A test with several threads relies on it
 * only for the model's own counters: what the driver does is ordered by the
 * driver's locks.
 */
static struct drv_ace_io real_io;
static struct drv_ace_io locked_io;
static pthread_mutex_t io_mutex = PTHREAD_MUTEX_INITIALIZER;

static uint32_t
locked_read32(
	void *context,
	uint32_t offset)
{
	uint32_t value;

	(void)context;
	pthread_mutex_lock(&io_mutex);
	value = real_io.read32(real_io.context, offset);
	pthread_mutex_unlock(&io_mutex);
	return value;
}

static void
locked_write32(
	void *context,
	uint32_t offset,
	uint32_t value)
{
	(void)context;
	pthread_mutex_lock(&io_mutex);
	real_io.write32(real_io.context, offset, value);
	pthread_mutex_unlock(&io_mutex);
}

static void
locked_spin_us(
	void *context,
	unsigned microseconds)
{
	(void)context;
	pthread_mutex_lock(&io_mutex);
	real_io.spin_us(real_io.context, microseconds);
	pthread_mutex_unlock(&io_mutex);
}

static void
locked_sleep_us(
	void *context,
	unsigned microseconds)
{
	(void)context;
	pthread_mutex_lock(&io_mutex);
	real_io.sleep_us(real_io.context, microseconds);
	pthread_mutex_unlock(&io_mutex);
}

static uint64_t
locked_now_us(
	void *context)
{
	uint64_t value;

	(void)context;
	pthread_mutex_lock(&io_mutex);
	value = real_io.now_us(real_io.context);
	pthread_mutex_unlock(&io_mutex);
	return value;
}

static void
hook_trouble(
	void *context,
	unsigned dev_num)
{
	(void)context;
	(void)dev_num;
}

static int
cancel_requested(
	void *context)
{
	struct cancel_state *state;

	state = (struct cancel_state *)context;
	state->calls++;
	if (state->stop_at != 0U && state->calls >= state->stop_at)
		return 1;
	return 0;
}

/* The unique identifier bytes of an amplifier: seed, seed + 1, ... */
static void
otp_fill(
	struct ampspi_amp_config *config,
	uint8_t seed)
{
	unsigned index;

	for (index = 0; index < 12U; index++)
		config->otp[index] = (uint8_t)(seed + index);
}

/*
 * An amplifier that is awake, booted and runs firmware 3.4.4 after a reset:
 * a start finds it needs only its tuning written again.
 */
static struct ampspi_amp_config
config_reinit(
	uint8_t seed)
{
	struct ampspi_amp_config config;

	memset(&config, 0, sizeof(config));
	config.devid = 0x00035A56U;
	config.revid = 0x000000B2U;
	config.otpid = 0x00000005U;
	config.protection_before = 0;
	config.protection_after = 0;
	config.fw_ver_before = 0x00030404U;
	config.fw_ver_after = 0x00030404U;
	config.halo_before = 5;
	config.halo_after = 3;
	config.mbox_delay_us = 20000;
	config.boot_delay_us = 60000;
	config.cmd_delay_us = 500;
	config.ps_delay_us = 2000;
	otp_fill(&config, seed);
	return config;
}

/*
 * An amplifier that has no firmware before and after a reset, until a
 * program image is written, and then reports none missing.
 */
static struct ampspi_amp_config
config_patch(
	uint8_t seed)
{
	struct ampspi_amp_config config;

	config = config_reinit(seed);
	config.protection_before = 1;
	config.protection_after = 1;
	config.fw_ver_before = 0;
	config.fw_ver_after = 0x00010203U;
	config.patched_protection = 0;
	config.patched_protection_set = 1;
	return config;
}

static void
world(
	const struct ampspi_amp_config *first,
	const struct ampspi_amp_config *second)
{
	struct sdw_bus_hooks hooks;
	struct sdw_bus_shape shape;
	struct sdw_adr expected;
	unsigned dev_num;

	fake_log_clear();
	memset(&cdns, 0, sizeof(cdns));
	memset(&bus, 0, sizeof(bus));
	memset(&codec, 0, sizeof(codec));
	memset(amp, 0, sizeof(amp));
	memset(&amp_mutex, 0, sizeof(amp_mutex));
	sdwmodel_init(&model);
	sdwmodel_cadence_init(&model, WINDOW);
	sdwmodel_attach(&model, 0, codec_id);

	hooks.trouble = hook_trouble;
	hooks.context = NULL;
	real_io = *sdwmodel_io(&model);
	locked_io = real_io;
	locked_io.read32 = locked_read32;
	locked_io.write32 = locked_write32;
	locked_io.spin_us = locked_spin_us;
	locked_io.sleep_us = locked_sleep_us;
	locked_io.now_us = locked_now_us;
	CHECK_EQ_INT(sdw_bus_init(&bus, &cdns, &locked_io, WINDOW, &hooks), 0);

	memset(&shape, 0, sizeof(shape));
	shape.rows = 50;
	shape.columns = 8;
	shape.frame_rate_hz = 48000;
	shape.mclk_hz = 19200000;
	shape.clock_hz = 19200000;
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);

	memset(&expected, 0, sizeof(expected));
	expected.version = 3;
	expected.manufacturer = 0x01FA;
	expected.part = 0x4243;
	expected.class_code = 1;
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	cs42l43_bind(&codec, &bus, dev_num);
	(void)mutex_init(&amp_mutex, LOCK_RANK_DEVICE, "amp_mutex");

	ampspi_init(&spi, &model, 0);
	spi.lock = &codec.spi_mutex;
	ampspi_amp_setup(&spi, 0, first);
	if (second != NULL)
		ampspi_amp_setup(&spi, 1, second);
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);

	cs35l56_bind(&amp[0], &codec, 0, 0, &amp_mutex);
	cs35l56_bind(&amp[1], &codec, 1, 1, &amp_mutex);
	trace_broken = 0;
}

static void
world_free(void)
{
	sdwmodel_set_sleep_hook(&model, NULL, NULL);
	sdwmodel_free(&model);
}

/*
 * Checks the accesses from pos against a part of the expected trace and
 * returns where the next part starts.  After the first mismatch the rest of
 * the trace is not looked at, so one error does not hide in a flood.
 */
static unsigned
trace_part(
	int line,
	unsigned pos,
	const struct want *want,
	unsigned count)
{
	const struct ampspi_access *access;
	unsigned index;
	unsigned word;
	unsigned seen;

	for (index = 0; index < count; index++) {
		if (trace_broken)
			return pos;
		switch (want[index].kind) {
		case T_READ:
		case T_WRITE:
			if (pos >= spi.access_count) {
				fake_fail(__FILE__, line, "trace item %u: no access left", index);
				trace_broken = 1;
				return pos;
			}
			access = &spi.accesses[pos];
			if (access->write != (want[index].kind == T_WRITE ? 1U : 0U) ||
			    access->address != want[index].address ||
			    (want[index].kind == T_WRITE && access->value != want[index].value)) {
				fake_fail(__FILE__, line,
					  "trace item %u: got %s 0x%x = 0x%x, want %s 0x%x = 0x%x",
					  index, access->write ? "write" : "read",
					  (unsigned)access->address, (unsigned)access->value,
					  want[index].kind == T_WRITE ? "write" : "read",
					  (unsigned)want[index].address,
					  (unsigned)want[index].value);
				trace_broken = 1;
				return pos;
			}
			pos++;
			break;
		case T_POLL:
			seen = 0;
			while (pos < spi.access_count && !spi.accesses[pos].write &&
			       spi.accesses[pos].address == want[index].address) {
				pos++;
				seen++;
			}
			if (seen == 0U) {
				fake_fail(__FILE__, line, "trace item %u: no poll read of 0x%x", index,
					  (unsigned)want[index].address);
				trace_broken = 1;
				return pos;
			}
			break;
		case T_RUN:
		case T_READ_RUN:
			for (word = 0; word < want[index].value; word++) {
				if (pos >= spi.access_count ||
				    spi.accesses[pos].write != (want[index].kind == T_RUN ? 1U : 0U) ||
				    spi.accesses[pos].address != want[index].address + 4U * word) {
					fake_fail(__FILE__, line,
						  "trace item %u: word %u of the run at 0x%x is wrong "
						  "(position %u of %u)", index, word,
						  (unsigned)want[index].address, pos,
						  spi.access_count);
					trace_broken = 1;
					return pos;
				}
				pos++;
			}
			break;
		}
	}
	return pos;
}

#define PART(pos, table) \
	trace_part(__LINE__, (pos), (table), (unsigned)(sizeof(table) / sizeof((table)[0])))

/* Checks that the trace ended exactly where the accesses did. */
static void
trace_end(
	int line,
	unsigned pos)
{
	if (!trace_broken && pos != spi.access_count)
		fake_fail(__FILE__, line, "%u accesses after the trace ended",
			  spi.access_count - pos);
	trace_broken = 0;
}

#define TRACE_END(pos) trace_end(__LINE__, (pos))

/* The nine reads of the identification, and what a start does after them. */
static const struct want identify_part[] = {
	RD(A_IRQ1), RD(A_IRQ1), RD(A_REVID), POLL(A_B2_HALO), RD(A_DEVID),
	RD(A_RESTRICT), RD(A_OTPID), RD(A_PROTECTION), RD(A_FW_VER)
};

/* The masks, then the unique identifier. */
static const struct want mask_part[] = {
	WR(A_MASK_20, 0xFFFFFFFFU),
	RD(A_MASK_1), WR(A_MASK_1, 0x7FFFFFFFU),
	RD(A_MASK_8), WR(A_MASK_8, 0x7FFFFFFFU),
	RRUN(A_OTP, 3)
};

/* The reset: two writes and nothing between, then the wait for the mailbox. */
static const struct want reset_part[] = {
	WR(A_MBOX_1, CMD_RESET), WR(A_MBOX_1_RAW, CMD_PING), POLL(A_MBOX_2)
};

/* What is written after a reset. */
static const struct want after_reset_part[] = {
	POLL(A_B2_HALO),
	WR(A_MBOX_1, CMD_PREVENT), POLL(A_MBOX_1),
	WR(A_DP3_1, 0x18), WR(A_DP3_2, 0x19), WR(A_DP3_3, 0x29), WR(A_DP3_4, 0x28),
	WR(A_MASK_18, 0x1F7DF0FFU),
	WR(A_MUTE, 0), WR(A_VOLUME, 0), WR(A_POSTURE, 0),
	WR(A_MASK_20, 0xFFFFFFFFU), WR(A_MASK_1, 0x7FFFFFFFU), WR(A_MASK_8, 0x7FFFFFFFU),
	RD(A_ASP_CTL3), WR(A_ASP_CTL3, 0x3)
};

static const struct want protect_part[] = {
	RD(A_PROTECTION), RD(A_FW_VER)
};

/* The serial port of this wiring. */
static const struct want asp_part[] = {
	WR(A_ASP_EN1, 0), WR(A_ASP_CTL1, 0x21), WR(A_ASP_CTL2, 0x10100244U),
	WR(A_ASP_CTL3, 0x3), WR(A_ASP_FR1, 0x3F3F0100U), WR(A_ASP_FR5, 0x003F0100U),
	WR(A_ASP_DAT1, 0x18), WR(A_ASP_DAT5, 0x10),
	WR(A_ASP_TX1, 0), WR(A_ASP_TX2, 0), WR(A_ASP_TX3, 0), WR(A_ASP_TX4, 0),
	WR(A_ASP_TX1, SRC_DSP1TX1)
};

/* The whole of a start. */
static unsigned
trace_start(
	unsigned pos)
{
	pos = PART(pos, identify_part);
	pos = PART(pos, mask_part);
	pos = PART(pos, reset_part);
	pos = PART(pos, after_reset_part);
	pos = PART(pos, protect_part);
	pos = PART(pos, asp_part);
	return pos;
}

/* The shutdown of a missing firmware. */
static const struct want shutdown_part[] = {
	WR(A_MBOX_1, CMD_SHUTDOWN), POLL(A_MBOX_1), POLL(A_B2_PM)
};

/*
 * The program image of the download: 2500 bytes of program at 0x03800000
 * (transfers of 1024, 1024 and 452 bytes, so 256, 256 and 113 words), the
 * algorithm list of 92 bytes (23 words) at the start of the unpacked X
 * memory, and 8 bytes at word 4 of the packed Y memory, whose address is
 * (0x02C00000 + 3 * 4) & ~3 = 0x02C0000C.
 */
static const struct want patch_wmfw_part[] = {
	WRUN(0x03800000U, 256), WRUN(0x03800400U, 256), WRUN(0x03800800U, 113),
	WRUN(0x02800000U, 23), WRUN(0x02C0000CU, 2)
};

/* The program image of a running firmware: 8 bytes at unpacked X word 0x100. */
static const struct want reinit_wmfw_part[] = {
	WRUN(0x02800400U, 2)
};

/*
 * The algorithm list is read: the header of 40 bytes, the word after the two
 * entries (0x02800028 + 2 * 24 = 0x02800058), then the 48 bytes of entries.
 */
static const struct want algs_part[] = {
	RRUN(A_ALG_LIST, 10), RD(0x02800058U), RRUN(0x02800028U, 12)
};

/*
 * The tuning blocks, each where its algorithm puts it.  The algorithms are
 * 0xAAA1 with bases 0x300 (X) and 0x400 (Y) words, 0xBBB2 with 0x500 and
 * 0x600, and the firmware itself, 0xFAFA, with 0x100 and 0x200.
 *   unpacked X, 0xAAA1, byte 8: 0x02800000 + 4 * 0x300 + 8 = 0x02800C08;
 *   unpacked Y, 0xBBB2, byte 0: 0x03400000 + 4 * 0x600 = 0x03401800 (2 words);
 *   packed X, 0xBBB2, byte 4: ((0x02000000 + 3 * 0x500) & ~3) + 4 = 0x02000F04;
 *   packed Y, 0xAAA1, byte 0: (0x02C00000 + 3 * 0x400) & ~3 = 0x02C00C00;
 *   absolute 0x4C70;
 *   unpacked X, 0xFAFA, byte 0x10: 0x02800000 + 4 * 0x100 + 0x10 = 0x02800410.
 * A block of an algorithm the firmware does not have and a program block are
 * skipped.
 */
static const struct want bin_part[] = {
	WRUN(0x02800C08U, 1), WRUN(0x03401800U, 2), WRUN(0x02000F04U, 1),
	WRUN(0x02C00C00U, 1), WRUN(A_DP3_1, 1), WRUN(0x02800410U, 1)
};

static const struct want missing_part[] = {
	RD(A_PROTECTION), WR(A_PROTECTION, 0x4)
};

static const struct want reinit_part[] = {
	WR(A_MBOX_1, CMD_REINIT), POLL(A_MBOX_1)
};

/*
 * The trace of a firmware download: a missing firmware is shut down, written
 * and reset; a running one is written.  wmfw and bin say which files were
 * given; still_missing says the amplifier reports its firmware missing after
 * the reset.
 */
static unsigned
trace_apply(
	unsigned pos,
	int patch,
	int wmfw,
	int bin,
	int still_missing)
{
	if (patch)
		pos = PART(pos, shutdown_part);
	if (wmfw && patch)
		pos = PART(pos, patch_wmfw_part);
	else if (wmfw)
		pos = PART(pos, reinit_wmfw_part);
	if (bin) {
		pos = PART(pos, algs_part);
		pos = PART(pos, bin_part);
	}
	if (patch) {
		pos = PART(pos, reset_part);
		pos = PART(pos, after_reset_part);
		pos = PART(pos, asp_part);
		pos = PART(pos, protect_part);
		if (still_missing)
			pos = PART(pos, missing_part);
	}
	pos = PART(pos, reinit_part);
	return pos;
}

/* Fills the bytes of a test image: byte i is i + 7 * (i >> 8) + seed. */
static uint8_t
pattern_byte(
	unsigned index,
	uint8_t seed)
{
	return (uint8_t)(index + 7U * (index >> 8) + seed);
}

/* The image data of the downloads. */
#define IMAGE_MAX	4096U

struct image {
	uint8_t bytes[IMAGE_MAX];
	size_t length;
};

static void
put_le(
	uint8_t *bytes,
	uint32_t value,
	unsigned width)
{
	unsigned index;

	for (index = 0; index < width; index++)
		bytes[index] = (uint8_t)(value >> (8 * index));
}

static void
put_be(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

static void
wmfw_begin(
	struct image *image)
{
	memset(image, 0, sizeof(*image));
	memcpy(image->bytes, "WMFW", 4);
	put_le(image->bytes + 4, 40, 4);
	image->bytes[8] = 1;
	image->bytes[10] = 4;
	image->bytes[11] = 3;
	image->length = 40;
}

static void
wmfw_region(
	struct image *image,
	uint32_t offset,
	uint8_t type,
	const uint8_t *data,
	uint32_t length)
{
	uint8_t *at;

	at = image->bytes + image->length;
	put_le(at, offset, 3);
	at[3] = type;
	put_le(at + 4, length, 4);
	memcpy(at + 8, data, length);
	image->length += 8U + length;
}

static void
bin_begin(
	struct image *image)
{
	memset(image, 0, sizeof(*image));
	memcpy(image->bytes, "WMDR", 4);
	put_le(image->bytes + 4, 16, 4);
	image->bytes[11] = 1;
	image->length = 16;
}

static void
bin_block(
	struct image *image,
	uint32_t offset16,
	uint32_t type,
	uint32_t algorithm,
	const uint8_t *data,
	uint32_t length)
{
	uint8_t *at;

	at = image->bytes + image->length;
	put_le(at, offset16, 2);
	put_le(at + 2, type, 2);
	put_le(at + 4, algorithm, 4);
	put_le(at + 8, 1, 4);
	put_le(at + 12, 0, 4);
	put_le(at + 16, length, 4);
	memcpy(at + 20, data, length);
	image->length += 20U + ((length + 3U) & ~3U);
}

/*
 * The 92 bytes of the algorithm list the firmware keeps at the start of its
 * unpacked X memory: the header (the firmware 0xFAFA with bases 0x100 and
 * 0x200 words, the version word 0x00030404 and two algorithms), the two
 * entries and the terminator.
 */
static void
alg_list_bytes(
	uint8_t *list)
{
	memset(list, 0, 92);
	put_be(list + 12, 0xFAFAU);
	put_be(list + 16, 0x00030404U);
	put_be(list + 20, 0x100U);
	put_be(list + 28, 0x200U);
	put_be(list + 36, 2U);
	put_be(list + 40, 0xAAA1U);
	put_be(list + 48, 0x300U);
	put_be(list + 56, 0x400U);
	put_be(list + 64, 0xBBB2U);
	put_be(list + 72, 0x500U);
	put_be(list + 80, 0x600U);
	put_be(list + 88, 0x00BEDEADU);
}

/* The program image of a missing firmware. */
static struct image patch_wmfw;
/* The program image written into a running firmware. */
static struct image reinit_wmfw;
/* The tuning image. */
static struct image tuning;

static void
images_build(void)
{
	static uint8_t program[2500];
	uint8_t list[92];
	uint8_t eight[8];
	uint8_t four[4];
	unsigned index;

	for (index = 0; index < sizeof(program); index++)
		program[index] = pattern_byte(index, 0x10);
	alg_list_bytes(list);
	for (index = 0; index < 8U; index++)
		eight[index] = pattern_byte(index, 0x80);

	wmfw_begin(&patch_wmfw);
	wmfw_region(&patch_wmfw, 0, 0xFE, eight, 8);
	wmfw_region(&patch_wmfw, 0, 0x10, program, sizeof(program));
	wmfw_region(&patch_wmfw, 0, 5, list, 92);
	wmfw_region(&patch_wmfw, 4, 0x12, eight, 8);
	wmfw_region(&patch_wmfw, 0, 0xFF, four, 0);

	wmfw_begin(&reinit_wmfw);
	wmfw_region(&reinit_wmfw, 0x100, 5, eight, 8);
	wmfw_region(&reinit_wmfw, 0, 0xFE, eight, 4);

	for (index = 0; index < 4U; index++)
		four[index] = (uint8_t)(0xC1 + index);
	bin_begin(&tuning);
	bin_block(&tuning, 8, 5, 0xAAA1, four, 4);
	bin_block(&tuning, 0, 6, 0xBBB2, eight, 8);
	bin_block(&tuning, 4, 0x11, 0xBBB2, four, 4);
	bin_block(&tuning, 0, 0x12, 0xAAA1, four, 4);
	bin_block(&tuning, 0x4C70, 0xF000, 0, four, 4);
	bin_block(&tuning, 0, 5, 0xDEAD, four, 4);
	bin_block(&tuning, 0, 0x10, 0xAAA1, four, 4);
	bin_block(&tuning, 0x10, 5, 0xFAFA, four, 4);
}

static void
image_of(
	struct ace_fw_image *out,
	struct image *image)
{
	out->data = image->bytes;
	out->size = image->length;
	out->reserved = 0;
}

/* Puts the algorithm list into the amplifier's memory, as a running firmware has it. */
static void
preload_alg_list(
	unsigned index)
{
	uint8_t list[92];
	unsigned word;
	uint32_t value;

	alg_list_bytes(list);
	for (word = 0; word < 23U; word++) {
		value = ((uint32_t)list[4U * word] << 24) | ((uint32_t)list[4U * word + 1U] << 16) |
			((uint32_t)list[4U * word + 2U] << 8) | (uint32_t)list[4U * word + 3U];
		CHECK_EQ_INT(ampmodel_write(&spi.amp[index], A_ALG_LIST + 4U * word, value), 0);
	}
}

/* The value of a word of an amplifier's memory, and whether it was written. */
static uint32_t
mem_word(
	unsigned index,
	uint32_t address,
	int *written)
{
	return ampmodel_mem_value(&spi.amp[index], address, written);
}

static int
start(
	unsigned index,
	struct cs35l56_fw_state *fw_state,
	const struct ace_cancel *cancel)
{
	int error;

	mutex_lock(&amp_mutex);
	error = cs35l56_start(&amp[index], fw_state, cancel);
	mutex_unlock(&amp_mutex);
	return error;
}

static int
apply(
	unsigned index,
	struct image *wmfw,
	struct image *bin,
	const struct ace_cancel *cancel)
{
	struct ace_fw_image wmfw_image;
	struct ace_fw_image bin_image;
	int error;

	if (wmfw != NULL)
		image_of(&wmfw_image, wmfw);
	if (bin != NULL)
		image_of(&bin_image, bin);
	mutex_lock(&amp_mutex);
	error = cs35l56_fw_apply(&amp[index], wmfw != NULL ? &wmfw_image : NULL,
				 bin != NULL ? &bin_image : NULL, NULL, cancel);
	mutex_unlock(&amp_mutex);
	return error;
}

/* Starts an amplifier whose firmware runs and applies nothing: it is READY. */
static void
make_ready(
	unsigned index)
{
	struct cs35l56_fw_state fw_state;

	CHECK_EQ_INT(start(index, &fw_state, NULL), 0);
	CHECK_EQ_INT(apply(index, NULL, NULL, NULL), 0);
	CHECK_EQ_INT(amp[index].state, CS35L56_READY);
}

static int
do_play(
	unsigned index)
{
	int error;

	mutex_lock(&amp_mutex);
	error = cs35l56_play(&amp[index]);
	mutex_unlock(&amp_mutex);
	return error;
}

static int
do_pause(
	unsigned index)
{
	int error;

	mutex_lock(&amp_mutex);
	error = cs35l56_pause(&amp[index]);
	mutex_unlock(&amp_mutex);
	return error;
}

static int
do_volume(
	unsigned index,
	int quarter_db)
{
	int error;

	mutex_lock(&amp_mutex);
	error = cs35l56_volume_set(&amp[index], quarter_db);
	mutex_unlock(&amp_mutex);
	return error;
}

static int
do_check(
	unsigned index,
	uint32_t *events)
{
	int error;

	mutex_lock(&amp_mutex);
	error = cs35l56_check(&amp[index], events);
	mutex_unlock(&amp_mutex);
	return error;
}

static int
do_suspend(
	unsigned index)
{
	int error;

	mutex_lock(&amp_mutex);
	error = cs35l56_suspend(&amp[index]);
	mutex_unlock(&amp_mutex);
	return error;
}

static int
do_shutdown(
	unsigned index)
{
	int error;

	mutex_lock(&amp_mutex);
	error = cs35l56_shutdown(&amp[index]);
	mutex_unlock(&amp_mutex);
	return error;
}

/* The value a register of an amplifier holds now. */
static uint32_t
reg_of(
	unsigned index,
	uint32_t address)
{
	return ampspi_amp_value(&spi, index, address);
}

/* The index of the first write of a value to an address from pos, or the access count. */
static unsigned
find_write(
	unsigned pos,
	uint32_t address,
	uint32_t value)
{
	while (pos < spi.access_count) {
		if (spi.accesses[pos].write && spi.accesses[pos].address == address &&
		    spi.accesses[pos].value == value)
			return pos;
		pos++;
	}
	return pos;
}

/* The pattern word at a byte index of a test image, in the order the amplifier stores it. */
static uint32_t
pattern_word(
	unsigned index,
	uint8_t seed)
{
	return ((uint32_t)pattern_byte(index, seed) << 24) |
	       ((uint32_t)pattern_byte(index + 1U, seed) << 16) |
	       ((uint32_t)pattern_byte(index + 2U, seed) << 8) |
	       (uint32_t)pattern_byte(index + 3U, seed);
}

static void
test_bind(void)
{
	struct ampspi_amp_config config;

	config = config_reinit(1);
	world(&config, NULL);
	CHECK_EQ_INT(amp[0].state, CS35L56_ABSENT);
	CHECK_EQ_INT(amp[0].fw_kind, CS35L56_FW_NONE);
	CHECK_EQ_INT(amp[0].volume, 0);
	CHECK_EQ_U32(amp[0].irq_mask_1, 0xFFFFFFFFU);
	CHECK_EQ_U32(amp[0].irq_mask_8, 0xFFFFFFFFU);
	CHECK_EQ_U32(amp[0].halo_state_reg, 0);
	world_free();
}

static void
test_fw_path(void)
{
	struct cs35l56_fw_state state;

	memset(&state, 0, sizeof(state));
	CHECK_EQ_INT(cs35l56_fw_path(NULL), CS35L56_FW_NONE);
	CHECK_EQ_INT(cs35l56_fw_path(&state), CS35L56_FW_NONE);
	state.fw_missing = 1;
	CHECK_EQ_INT(cs35l56_fw_path(&state), CS35L56_FW_NONE);
	state.valid = 1;
	CHECK_EQ_INT(cs35l56_fw_path(&state), CS35L56_FW_PATCH);
	state.fw_missing = 0;
	CHECK_EQ_INT(cs35l56_fw_path(&state), CS35L56_FW_REINIT);
}

/* A start of an amplifier with no firmware: every access in order, and what it leaves. */
static void
test_start_patch(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;
	unsigned index;
	unsigned pos;

	config = config_patch(1);
	world(&config, NULL);
	first = spi.access_count;
	memset(&fw_state, 0xFF, sizeof(fw_state));
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	pos = trace_start(first);
	TRACE_END(pos);

	CHECK_EQ_INT(amp[0].state, CS35L56_FW);
	CHECK_EQ_INT(amp[0].fw_kind, CS35L56_FW_PATCH);
	CHECK_EQ_U32(amp[0].irq_mask_1, 0x7FFFFFFFU);
	CHECK_EQ_U32(amp[0].irq_mask_8, 0x7FFFFFFFU);
	CHECK_EQ_INT(fw_state.valid, 1);
	CHECK_EQ_INT(fw_state.fw_missing, 1);
	CHECK_EQ_INT(fw_state.secured, 0);
	CHECK_EQ_U32(fw_state.revid, 0xB2);
	CHECK_EQ_U32(fw_state.fw_ver, 0x00010203U);
	for (index = 0; index < 12U; index++)
		CHECK_EQ_U32(fw_state.otp[index], 1 + index);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 after reset fw 0x10203 missing 1 secured no state starting\n"), 1);

	/* The registers hold what was written, and the reset's default is gone. */
	CHECK_EQ_U32(reg_of(0, A_MASK_1), 0x7FFFFFFFU);
	CHECK_EQ_U32(reg_of(0, A_MASK_8), 0x7FFFFFFFU);
	CHECK_EQ_U32(reg_of(0, A_MASK_18), 0x1F7DF0FFU);
	CHECK_EQ_U32(reg_of(0, A_MASK_20), 0xFFFFFFFFU);
	CHECK_EQ_U32(reg_of(0, A_MUTE), 0);
	CHECK_EQ_U32(reg_of(0, A_VOLUME), 0);
	CHECK_EQ_U32(reg_of(0, A_POSTURE), 0);
	CHECK_EQ_U32(reg_of(0, A_DP3_1), 0x18);
	CHECK_EQ_U32(reg_of(0, A_DP3_4), 0x28);
	CHECK_EQ_U32(reg_of(0, A_ASP_CTL1), 0x21);
	CHECK_EQ_U32(reg_of(0, A_ASP_CTL2), 0x10100244U);
	CHECK_EQ_U32(reg_of(0, A_ASP_CTL3), 0x3);
	CHECK_EQ_U32(reg_of(0, A_ASP_FR1), 0x3F3F0100U);
	CHECK_EQ_U32(reg_of(0, A_ASP_FR5), 0x003F0100U);
	CHECK_EQ_U32(reg_of(0, A_ASP_DAT1), 0x18);
	CHECK_EQ_U32(reg_of(0, A_ASP_DAT5), 0x10);
	CHECK_EQ_U32(reg_of(0, A_ASP_TX1), SRC_DSP1TX1);
	CHECK_EQ_U32(reg_of(0, A_ASP_TX2), 0);
	CHECK_EQ_U32(reg_of(0, A_ASP_TX3), 0);
	CHECK_EQ_U32(reg_of(0, A_ASP_TX4), 0);
	CHECK_EQ_U32(reg_of(0, A_ASP_EN1), 0);

	/* The reset was one write after the other with no other frame between them. */
	pos = find_write(first, A_MBOX_1, CMD_RESET);
	CHECK(pos + 1U < spi.access_count);
	CHECK_EQ_U32(spi.accesses[pos + 1U].address, A_MBOX_1_RAW);
	CHECK(spi.accesses[pos + 1U].time_us - spi.accesses[pos].time_us >= 4700U);
	CHECK(spi.accesses[pos + 2U].time_us - spi.accesses[pos + 1U].time_us >= 4700U);
	world_free();
}

/* An amplifier that runs firmware after the reset is on the other path. */
static void
test_start_reinit(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;
	unsigned pos;

	config = config_reinit(0x40);
	world(&config, NULL);
	first = spi.access_count;
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	pos = trace_start(first);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_FW);
	CHECK_EQ_INT(amp[0].fw_kind, CS35L56_FW_REINIT);
	CHECK_EQ_INT(fw_state.fw_missing, 0);
	CHECK_EQ_U32(fw_state.fw_ver, 0x00030404U);
	CHECK_EQ_U32(fw_state.otp[0], 0x40);
	CHECK_EQ_U32(fw_state.otp[11], 0x4B);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 after reset fw 0x30404 missing 0 secured no state starting\n"), 1);
	world_free();
}

/* The second amplifier is on the other chip select and has its own identifier bytes. */
static void
test_start_two_amps(void)
{
	struct ampspi_amp_config first_config;
	struct ampspi_amp_config second_config;
	struct cs35l56_fw_state state_a;
	struct cs35l56_fw_state state_b;
	unsigned first;
	unsigned index;

	first_config = config_reinit(1);
	second_config = config_patch(0x21);
	second_config.restrict_sts = 0x2;
	world(&first_config, &second_config);
	CHECK_EQ_INT(start(0, &state_a, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(start(1, &state_b, NULL), 0);
	CHECK_EQ_U32(state_a.otp[0], 1);
	CHECK_EQ_U32(state_b.otp[0], 0x21);
	CHECK_EQ_U32(state_b.otp[11], 0x2C);
	CHECK_EQ_INT(state_a.secured, 0);
	CHECK_EQ_INT(state_b.secured, 1);
	CHECK_EQ_INT(state_a.fw_missing, 0);
	CHECK_EQ_INT(state_b.fw_missing, 1);
	CHECK_EQ_INT(amp[0].fw_kind, CS35L56_FW_REINIT);
	CHECK_EQ_INT(amp[1].fw_kind, CS35L56_FW_PATCH);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 after reset fw 0x10203 missing 1 secured yes state starting\n"), 1);
	for (index = first; index < spi.access_count; index++)
		CHECK_EQ_INT(spi.accesses[index].amp, 1);

	/* The left amplifier sends the tweeter part on the first channel, the right one on the second. */
	CHECK_EQ_U32(reg_of(0, A_ASP_TX1), SRC_DSP1TX1);
	CHECK_EQ_U32(reg_of(0, A_ASP_TX2), 0);
	CHECK_EQ_U32(reg_of(1, A_ASP_TX1), 0);
	CHECK_EQ_U32(reg_of(1, A_ASP_TX2), SRC_DSP1TX1);
	CHECK_EQ_U32(reg_of(1, A_ASP_TX3), 0);
	CHECK_EQ_U32(reg_of(1, A_ASP_TX4), 0);
	world_free();
}

/* A start stops at the step that failed and says so. */
static void
test_start_failures(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	struct cancel_state cancel_state;
	struct ace_cancel cancel;
	unsigned first;
	unsigned pos;

	/* A part that is not the speaker amplifier: nothing is written. */
	config = config_reinit(1);
	config.devid = 0x00035A55U;
	world(&config, NULL);
	first = spi.access_count;
	CHECK_EQ_INT(start(0, &fw_state, NULL), ENODEV);
	CHECK_EQ_INT(amp[0].state, CS35L56_FAILED);
	CHECK_EQ_INT(fw_state.valid, 0);
	CHECK_EQ_INT(amp[0].fw_kind, CS35L56_FW_NONE);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 failed: 19\n"), 1);
	for (pos = first; pos < spi.access_count; pos++)
		CHECK_EQ_INT(spi.accesses[pos].write, 0);
	world_free();

	/* The mailbox never answers after the reset: 250 ms, then failed. */
	config = config_reinit(1);
	config.mbox_delay_us = 400000;
	world(&config, NULL);
	first = spi.access_count;
	CHECK_EQ_INT(start(0, &fw_state, NULL), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_FAILED);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 reset did not complete: 110\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 failed: 110\n"), 1);
	pos = find_write(first, A_MBOX_1_RAW, CMD_PING);
	CHECK(spi.accesses[spi.access_count - 1U].time_us - spi.accesses[pos].time_us >= 250000U);
	CHECK(spi.accesses[spi.access_count - 1U].time_us - spi.accesses[pos].time_us < 300000U);
	world_free();

	/* The firmware does not take the command that keeps it awake: 5 ms, then failed. */
	config = config_reinit(1);
	world(&config, NULL);
	spi.chip[0].config.mbox_stuck = 1;
	first = spi.access_count;
	CHECK_EQ_INT(start(0, &fw_state, NULL), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_FAILED);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 mailbox command 0x2000003 not taken\n"), 1);
	pos = find_write(first, A_MBOX_1, CMD_PREVENT);
	CHECK(pos < spi.access_count);
	CHECK(spi.accesses[spi.access_count - 1U].time_us - spi.accesses[pos].time_us >= 5000U);
	CHECK(spi.accesses[spi.access_count - 1U].time_us - spi.accesses[pos].time_us < 9000U);
	world_free();

	/* A stop request before the first write: nothing is written and the state is not failed. */
	config = config_reinit(1);
	world(&config, NULL);
	cancel_state.calls = 0;
	cancel_state.stop_at = 1;
	cancel.requested = cancel_requested;
	cancel.context = &cancel_state;
	first = spi.access_count;
	CHECK_EQ_INT(start(0, &fw_state, &cancel), ECANCELED);
	CHECK_EQ_INT(amp[0].state, CS35L56_STARTING);
	pos = PART(first, identify_part);
	TRACE_END(pos);
	CHECK_EQ_INT(fake_log_count("failed"), 0);
	world_free();

	/* A stop request while waiting for the reset: ECANCELED within a few ms of the reset. */
	config = config_reinit(1);
	world(&config, NULL);
	cancel_state.calls = 0;
	cancel_state.stop_at = 3;
	first = spi.access_count;
	CHECK_EQ_INT(start(0, &fw_state, &cancel), ECANCELED);
	CHECK_EQ_INT(amp[0].state, CS35L56_STARTING);
	CHECK_EQ_INT(fake_log_count("failed"), 0);
	pos = find_write(first, A_MBOX_1_RAW, CMD_PING);
	CHECK(spi.accesses[spi.access_count - 1U].time_us - spi.accesses[pos].time_us < 100000U);
	CHECK_EQ_INT(fw_state.valid, 0);
	world_free();
}

/* Arguments and state that fw_apply refuses. */
static void
test_apply_refused(void)
{
	struct ampspi_amp_config config;
	struct ace_fw_image image;
	unsigned first;

	config = config_patch(1);
	world(&config, NULL);
	first = spi.access_count;

	/* An amplifier that was not started has no path. */
	CHECK_EQ_INT(apply(0, &patch_wmfw, &tuning, NULL), EINVAL);
	CHECK_EQ_INT(amp[0].state, CS35L56_ABSENT);
	CHECK_EQ_U32(spi.access_count - first, 0);

	mutex_lock(&amp_mutex);
	image_of(&image, &tuning);
	CHECK_EQ_INT(cs35l56_fw_apply(NULL, &image, &image, NULL, NULL), EINVAL);
	memset(&amp[1], 0, sizeof(amp[1]));
	CHECK_EQ_INT(cs35l56_fw_apply(&amp[1], &image, &image, NULL, NULL), EINVAL);
	mutex_unlock(&amp_mutex);
	world_free();
}

/* The whole download of a missing firmware. */
static void
test_apply_patch(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;
	unsigned pos;
	unsigned index;
	int written;

	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	fake_log_clear();
	CHECK_EQ_INT(apply(0, &patch_wmfw, &tuning, NULL), 0);
	pos = trace_apply(first, 1, 1, 1, 0);
	TRACE_END(pos);

	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_U32(spi.chip[0].reinits, 1);
	CHECK_EQ_U32(spi.chip[0].patched, 1);
	CHECK_EQ_U32(spi.chip[0].down, 0);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 firmware patch in "), 1);
	CHECK_EQ_INT(fake_log_count("failed"), 0);
	CHECK_EQ_INT(fake_log_count("still reported missing"), 0);

	/* Two blocks have no place and are said so. */
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 no place for tuning type 0x5 algorithm 0xdead\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 no place for tuning type 0x10 algorithm 0xaaa1\n"), 1);
	CHECK_EQ_INT(fake_log_count("no place"), 2);

	/* The duration of the first four transfers is logged. */
	CHECK_EQ_INT(fake_log_count("cs35l56: xfer 1024 bytes in "), 2);
	CHECK_EQ_INT(fake_log_count("cs35l56: xfer 452 bytes in "), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: xfer 92 bytes in "), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: xfer "), 4);

	/* The program memory holds the program image's bytes: the first word, a word across the
	 * first transfer's end (byte 1024: 1024 + 7 * 4 + 0x10 = 1068 = 0x42C, so 0x2C), and the last. */
	CHECK_EQ_U32(mem_word(0, PM_BASE, &written), 0x10111213U);
	CHECK_EQ_INT(written, 1);
	CHECK_EQ_U32(mem_word(0, PM_BASE + 1020U, &written), pattern_word(1020, 0x10));
	CHECK_EQ_U32(mem_word(0, PM_BASE + 1024U, &written), 0x2C2D2E2FU);
	CHECK_EQ_U32(mem_word(0, PM_BASE + 2496U, &written), pattern_word(2496, 0x10));
	CHECK_EQ_INT(written, 1);
	mem_word(0, PM_BASE + 2500U, &written);
	CHECK_EQ_INT(written, 0);

	/* The packed Y memory has the 8 bytes: 0x80..0x87. */
	CHECK_EQ_U32(mem_word(0, 0x02C0000CU, &written), 0x80818283U);
	CHECK_EQ_U32(mem_word(0, 0x02C00010U, &written), 0x84858687U);

	/* The tuning went where the algorithms are. */
	CHECK_EQ_U32(mem_word(0, 0x02800C08U, &written), 0xC1C2C3C4U);
	CHECK_EQ_INT(written, 1);
	CHECK_EQ_U32(mem_word(0, 0x03401800U, &written), 0x80818283U);
	CHECK_EQ_U32(mem_word(0, 0x03401804U, &written), 0x84858687U);
	CHECK_EQ_U32(mem_word(0, 0x02000F04U, &written), 0xC1C2C3C4U);
	CHECK_EQ_U32(mem_word(0, 0x02C00C00U, &written), 0xC1C2C3C4U);
	CHECK_EQ_U32(mem_word(0, 0x02800410U, &written), 0xC1C2C3C4U);
	CHECK_EQ_INT(written, 1);

	/* After the reset the registers are written again and the serial port is as wired. */
	CHECK_EQ_U32(reg_of(0, A_MASK_1), 0x7FFFFFFFU);
	CHECK_EQ_U32(reg_of(0, A_MASK_8), 0x7FFFFFFFU);
	CHECK_EQ_U32(reg_of(0, A_MASK_18), 0x1F7DF0FFU);
	CHECK_EQ_U32(reg_of(0, A_MUTE), 0);
	CHECK_EQ_U32(reg_of(0, A_ASP_CTL1), 0x21);
	CHECK_EQ_U32(reg_of(0, A_ASP_CTL3), 0x3);
	CHECK_EQ_U32(reg_of(0, A_ASP_DAT1), 0x18);
	CHECK_EQ_U32(reg_of(0, A_PROTECTION), 0);

	/* The shutdown came first and the reset after the last write of the images. */
	pos = find_write(first, A_MBOX_1, CMD_SHUTDOWN);
	CHECK_EQ_U32(pos, first);
	index = find_write(first, A_MBOX_1, CMD_RESET);
	CHECK(index > find_write(first, 0x02800410U, 0xC1C2C3C4U));
	world_free();
}

/* The firmware reports itself missing after the download: said, and the flag is cleared. */
static void
test_apply_still_missing(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;
	unsigned pos;

	config = config_patch(1);
	config.patched_protection = 0x5;
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, &patch_wmfw, &tuning, NULL), 0);
	pos = trace_apply(first, 1, 1, 1, 1);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 firmware still reported missing after download\n"), 1);
	CHECK_EQ_U32(reg_of(0, A_PROTECTION), 0x4);
	world_free();
}

/* A download with the program image only, and with the tuning image only. */
static void
test_apply_one_file(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;
	unsigned pos;

	/* A missing firmware, program image only: no algorithm list is read. */
	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, &patch_wmfw, NULL, NULL), 0);
	pos = trace_apply(first, 1, 1, 0, 0);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	world_free();

	/* A running firmware, program image only: written, no shutdown, no reset. */
	config = config_reinit(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, &reinit_wmfw, NULL, NULL), 0);
	pos = trace_apply(first, 0, 1, 0, 0);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_U32(spi.chip[0].reinits, 1);
	CHECK_EQ_U32(spi.chip[0].down, 0);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 firmware reinit in "), 1);
	world_free();

	/* A running firmware, tuning image only: the algorithm list is in its memory. */
	config = config_reinit(1);
	world(&config, NULL);
	preload_alg_list(0);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, NULL, &tuning, NULL), 0);
	pos = trace_apply(first, 0, 0, 1, 0);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	world_free();
}

/*
 * A running firmware with both files: the program image is written into it
 * all the same, and there is no shutdown and no reset.
 */
static void
test_apply_reinit_both(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;
	unsigned pos;
	int written;

	config = config_reinit(1);
	world(&config, NULL);
	preload_alg_list(0);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, &reinit_wmfw, &tuning, NULL), 0);
	pos = trace_apply(first, 0, 1, 1, 0);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_U32(spi.chip[0].reinits, 1);
	CHECK_EQ_U32(find_write(first, A_MBOX_1, CMD_SHUTDOWN), spi.access_count);
	CHECK_EQ_U32(find_write(first, A_MBOX_1, CMD_RESET), spi.access_count);
	CHECK_EQ_U32(mem_word(0, 0x02800400U, &written), 0x80818283U);
	CHECK_EQ_U32(mem_word(0, 0x02800404U, &written), 0x84858687U);
	world_free();
}

/* Without files: the boot firmware only, or nothing to write to a running one. */
static void
test_apply_no_files(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;

	/* No program image for a missing firmware: ROM only, nothing is touched. */
	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	fake_log_clear();
	CHECK_EQ_INT(apply(0, NULL, &tuning, NULL), 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_ROM_ONLY);
	CHECK_EQ_U32(spi.access_count - first, 0);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 firmware rom in "), 1);
	world_free();

	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, NULL, NULL, NULL), 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_ROM_ONLY);
	CHECK_EQ_U32(spi.access_count - first, 0);
	world_free();

	/* An empty file is no file. */
	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	patch_wmfw.length -= 0;
	{
		struct ace_fw_image empty;

		empty.data = patch_wmfw.bytes;
		empty.size = 0;
		empty.reserved = 0;
		mutex_lock(&amp_mutex);
		CHECK_EQ_INT(cs35l56_fw_apply(&amp[0], &empty, NULL, NULL, NULL), 0);
		mutex_unlock(&amp_mutex);
	}
	CHECK_EQ_INT(amp[0].state, CS35L56_ROM_ONLY);
	CHECK_EQ_U32(spi.access_count - first, 0);
	world_free();

	/* A running firmware and no files: usable as it is, and nothing is written. */
	config = config_reinit(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	fake_log_clear();
	CHECK_EQ_INT(apply(0, NULL, NULL, NULL), 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_U32(spi.access_count - first, 0);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 firmware rom in "), 1);
	world_free();
}

/* A damaged file changes nothing on the amplifier. */
static void
test_apply_damaged(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	struct image bad_wmfw;
	struct image bad_bin;
	unsigned first;

	bad_wmfw = patch_wmfw;
	bad_wmfw.bytes[0] = 'X';
	bad_bin = tuning;
	bad_bin.bytes[11] = 0;

	/* A damaged program image. */
	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, &bad_wmfw, &tuning, NULL), EINVAL);
	CHECK_EQ_INT(amp[0].state, CS35L56_ROM_ONLY);
	CHECK_EQ_U32(spi.access_count - first, 0);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 program image is damaged: 22\n"), 1);
	world_free();

	/* A damaged tuning image next to a good program image: the program image is not written either. */
	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, &patch_wmfw, &bad_bin, NULL), EINVAL);
	CHECK_EQ_INT(amp[0].state, CS35L56_ROM_ONLY);
	CHECK_EQ_U32(spi.access_count - first, 0);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 tuning image is damaged: 22\n"), 1);
	world_free();

	/* A running firmware keeps running: the damaged files are refused the same way. */
	config = config_reinit(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, NULL, &bad_bin, NULL), EINVAL);
	CHECK_EQ_U32(spi.access_count - first, 0);
	world_free();
}

/* Each step of a download that can fail, and what it leaves. */
static void
test_apply_failures(void)
{
	static const struct want trace_1[] = { WR(A_MBOX_1, CMD_SHUTDOWN), POLL(A_MBOX_1) };
	static const struct want trace_2[] = { RRUN(A_ALG_LIST, 10) };

	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;
	unsigned pos;
	unsigned count;

	/* The firmware does not take the shutdown: nothing is written to its memories. */
	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	spi.chip[0].config.mbox_stuck = 1;
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, &patch_wmfw, &tuning, NULL), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_FAILED);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 mailbox command 0x2000005 not taken\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 failed: 110\n"), 1);
	pos = PART(first, trace_1);
	TRACE_END(pos);
	world_free();

	/* The firmware takes the shutdown but never reaches the shut-down state: 250 ms. */
	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	spi.chip[0].config.shutdown_stuck = 1;
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, &patch_wmfw, &tuning, NULL), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_FAILED);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 did not shut down: 110\n"), 1);
	CHECK(spi.accesses[spi.access_count - 1U].time_us - spi.accesses[first].time_us >= 250000U);
	CHECK(spi.accesses[spi.access_count - 1U].time_us - spi.accesses[first].time_us < 300000U);
	world_free();

	/* The algorithm list is not there: the tuning is refused, the amplifier marked failed. */
	config = config_reinit(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, NULL, &tuning, NULL), EINVAL);
	CHECK_EQ_INT(amp[0].state, CS35L56_FAILED);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 has no usable algorithm list: 22\n"), 1);
	pos = PART(first, trace_2);
	TRACE_END(pos);
	world_free();

	/* The reset after a download does not complete. */
	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	spi.chip[0].config.mbox_delay_us = 400000;
	CHECK_EQ_INT(apply(0, &patch_wmfw, &tuning, NULL), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_FAILED);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 reset did not complete: 110\n"), 1);
	world_free();

	/* The firmware does not take the command to read its tuning. */
	config = config_reinit(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	spi.chip[0].config.mbox_stuck = 1;
	CHECK_EQ_INT(apply(0, &reinit_wmfw, NULL, NULL), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_FAILED);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 mailbox command 0xb000003 not taken\n"), 1);
	world_free();

	/* No memory for the buffer of a transfer: nothing is touched. */
	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	fake_alloc_fail_nth(1);
	CHECK_EQ_INT(apply(0, &patch_wmfw, &tuning, NULL), ENOMEM);
	fake_alloc_fail_nth(0);
	CHECK_EQ_INT(amp[0].state, CS35L56_FAILED);
	CHECK_EQ_U32(spi.access_count - first, 0);
	CHECK_EQ_U32(fake_alloc_count(), 0);
	world_free();

	/* No memory for the algorithm list: the header was read and everything is freed. */
	config = config_reinit(1);
	world(&config, NULL);
	preload_alg_list(0);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	fake_alloc_fail_nth(2);
	CHECK_EQ_INT(apply(0, NULL, &tuning, NULL), ENOMEM);
	fake_alloc_fail_nth(0);
	CHECK_EQ_INT(amp[0].state, CS35L56_FAILED);
	count = spi.access_count - first;
	CHECK_EQ_U32(count, 10);
	CHECK_EQ_U32(fake_alloc_count(), 0);
	world_free();
}

/* A stop request ends a download between two transfers of 1 KiB at most. */
static void
test_apply_cancel_between_transfers(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	struct cancel_state cancel_state;
	struct ace_cancel cancel;
	unsigned first;
	unsigned stop;
	unsigned words;
	unsigned pos;
	int written;

	cancel.requested = cancel_requested;
	cancel.context = &cancel_state;

	/* The firmware answers at once, so the only stop checks are the ones before each transfer. */
	for (stop = 1; stop <= 4U; stop++) {
		config = config_patch(1);
		config.cmd_delay_us = 0;
		world(&config, NULL);
		CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
		cancel_state.calls = 0;
		cancel_state.stop_at = stop;
		first = spi.access_count;
		CHECK_EQ_INT(apply(0, &patch_wmfw, &tuning, &cancel), ECANCELED);
		CHECK_EQ_INT(amp[0].state, CS35L56_FW);
		CHECK_EQ_INT(fake_log_count("failed"), 0);

		/* Transfers before the stop were made whole: 256, 256, 113 words, then the list. */
		pos = PART(first, shutdown_part);
		words = spi.access_count - pos;
		if (stop == 1U)
			CHECK_EQ_U32(words, 0);
		if (stop == 2U)
			CHECK_EQ_U32(words, 256);
		if (stop == 3U)
			CHECK_EQ_U32(words, 512);
		if (stop == 4U)
			CHECK_EQ_U32(words, 625);
		trace_broken = 0;

		/* The memory shows the same. */
		mem_word(0, PM_BASE, &written);
		CHECK_EQ_INT(written, stop >= 2U);
		mem_word(0, PM_BASE + 1024U, &written);
		CHECK_EQ_INT(written, stop >= 3U);
		mem_word(0, PM_BASE + 2048U, &written);
		CHECK_EQ_INT(written, stop >= 4U);
		mem_word(0, A_ALG_LIST, &written);
		CHECK_EQ_INT(written, 0);

		/* No reset and no tuning command was sent. */
		CHECK_EQ_U32(find_write(first, A_MBOX_1, CMD_RESET), spi.access_count);
		CHECK_EQ_U32(find_write(first, A_MBOX_1, CMD_REINIT), spi.access_count);
		world_free();
	}
}

/* A stop request while waiting for the firmware to shut down ends the wait at once. */
static void
test_apply_cancel_in_poll(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	struct cancel_state cancel_state;
	struct ace_cancel cancel;
	unsigned first;
	unsigned pos;

	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	spi.chip[0].config.shutdown_stuck = 1;
	cancel.requested = cancel_requested;
	cancel.context = &cancel_state;
	cancel_state.calls = 0;
	cancel_state.stop_at = 5;
	first = spi.access_count;
	CHECK_EQ_INT(apply(0, &patch_wmfw, &tuning, &cancel), ECANCELED);
	CHECK_EQ_INT(amp[0].state, CS35L56_FW);
	pos = find_write(first, A_MBOX_1, CMD_SHUTDOWN);
	CHECK(spi.accesses[spi.access_count - 1U].time_us - spi.accesses[pos].time_us < 100000U);
	CHECK_EQ_U32(cancel_state.calls, 5);
	CHECK_EQ_INT(fake_log_count("did not shut down"), 0);
	world_free();
}

/* Level, play, pause. */
static void
test_play_pause(void)
{
	static const struct want trace_3[] = { WR(A_VOLUME, 0xFE00U) };
	static const struct want trace_4[] = {
		WR(A_VOLUME, 0xFE00U), WR(A_ASP_EN1, 0x30001U), WR(A_MBOX_1, CMD_PLAY),
		POLL(A_PS)
	};
	static const struct want trace_5[] = {
		WR(A_MBOX_1, CMD_PAUSE), POLL(A_MBOX_1), WR(A_ASP_EN1, 0)
	};

	struct ampspi_amp_config config;
	unsigned first;
	unsigned pos;

	config = config_reinit(1);
	world(&config, NULL);
	make_ready(0);

	/* A level set while ready is written at once: -8 quarter decibels is 0xFE00. */
	first = spi.access_count;
	CHECK_EQ_INT(do_volume(0, -8), 0);
	pos = PART(first, trace_3);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].volume, -8);

	/* The level is limited to 0 dB and to -100 dB. */
	first = spi.access_count;
	CHECK_EQ_INT(do_volume(0, 12), 0);
	CHECK_EQ_INT(amp[0].volume, 0);
	CHECK_EQ_U32(reg_of(0, A_VOLUME), 0);
	CHECK_EQ_INT(do_volume(0, -1), 0);
	CHECK_EQ_U32(reg_of(0, A_VOLUME), 0xFFC0U);
	CHECK_EQ_INT(do_volume(0, -400), 0);
	CHECK_EQ_U32(reg_of(0, A_VOLUME), 0x9C00U);
	CHECK_EQ_INT(do_volume(0, -401), 0);
	CHECK_EQ_INT(amp[0].volume, -400);
	CHECK_EQ_U32(reg_of(0, A_VOLUME), 0x9C00U);
	CHECK_EQ_INT(do_volume(0, -100000), 0);
	CHECK_EQ_INT(amp[0].volume, -400);
	CHECK_EQ_INT(do_volume(0, 0), 0);
	CHECK_EQ_U32(reg_of(0, A_VOLUME), 0);
	CHECK_EQ_INT(do_volume(0, -8), 0);

	/* Play writes the level, enables the receive channels, tells the firmware and waits for PS 0. */
	first = spi.access_count;
	CHECK_EQ_INT(do_play(0), 0);
	pos = PART(first, trace_4);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_PLAYING);
	CHECK_EQ_U32(spi.chip[0].plays, 1);
	CHECK_EQ_U32(reg_of(0, A_ASP_EN1), 0x30001U);
	CHECK_EQ_U32(reg_of(0, A_PS), 0);
	/* The wait took the time the firmware needed, not a fixed time: 2 ms and a poll step. */
	CHECK(spi.accesses[spi.access_count - 1U].time_us - spi.accesses[first + 2U].time_us >= 2000U);
	CHECK(spi.accesses[spi.access_count - 1U].time_us - spi.accesses[first + 2U].time_us < 5000U);

	/* Playing again does nothing. */
	first = spi.access_count;
	CHECK_EQ_INT(do_play(0), 0);
	CHECK_EQ_U32(spi.access_count - first, 0);

	/* A level set while playing is written at once. */
	CHECK_EQ_INT(do_volume(0, -20), 0);
	CHECK_EQ_U32(reg_of(0, A_VOLUME), 0xFB00U);

	/* Pause tells the firmware, waits for the mailbox, then takes the channels away. */
	first = spi.access_count;
	CHECK_EQ_INT(do_pause(0), 0);
	pos = PART(first, trace_5);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_U32(spi.chip[0].pauses, 1);
	CHECK_EQ_U32(reg_of(0, A_ASP_EN1), 0);

	/* The remembered level is written at the next play. */
	first = spi.access_count;
	CHECK_EQ_INT(do_play(0), 0);
	CHECK_EQ_U32(spi.accesses[first].address, A_VOLUME);
	CHECK_EQ_U32(spi.accesses[first].value, 0xFB00U);
	world_free();
}

/* The left amplifier enables the first transmit channel, the right one the second. */
static void
test_play_channels(void)
{
	struct ampspi_amp_config first_config;
	struct ampspi_amp_config second_config;

	first_config = config_reinit(1);
	second_config = config_reinit(1);
	world(&first_config, &second_config);
	make_ready(0);
	make_ready(1);
	CHECK_EQ_INT(do_play(0), 0);
	CHECK_EQ_INT(do_play(1), 0);
	CHECK_EQ_U32(reg_of(0, A_ASP_EN1), 0x30001U);
	CHECK_EQ_U32(reg_of(1, A_ASP_EN1), 0x30002U);
	CHECK_EQ_U32(reg_of(0, A_ASP_TX1), SRC_DSP1TX1);
	CHECK_EQ_U32(reg_of(1, A_ASP_TX2), SRC_DSP1TX1);
	CHECK_EQ_INT(do_pause(0), 0);
	CHECK_EQ_INT(do_pause(1), 0);
	CHECK_EQ_U32(reg_of(0, A_ASP_EN1), 0);
	CHECK_EQ_U32(reg_of(1, A_ASP_EN1), 0);
	world_free();
}

/* A level set before the firmware runs is kept and written at the first play. */
static void
test_volume_before_ready(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;

	config = config_reinit(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(do_volume(0, -20), 0);
	CHECK_EQ_U32(spi.access_count - first, 0);
	CHECK_EQ_INT(amp[0].volume, -20);
	CHECK_EQ_INT(apply(0, NULL, NULL, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(do_play(0), 0);
	CHECK_EQ_U32(spi.accesses[first].address, A_VOLUME);
	CHECK_EQ_U32(spi.accesses[first].value, 0xFB00U);
	world_free();
}

/* Play and pause refuse an amplifier that cannot do them. */
static void
test_play_refused(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;

	config = config_patch(1);
	world(&config, NULL);
	first = spi.access_count;

	/* Not started. */
	CHECK_EQ_INT(do_play(0), EINVAL);
	CHECK_EQ_INT(do_pause(0), EINVAL);
	/* Started, no firmware yet. */
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	first = spi.access_count;
	CHECK_EQ_INT(do_play(0), EINVAL);
	CHECK_EQ_INT(do_pause(0), EINVAL);
	/* ROM only. */
	CHECK_EQ_INT(apply(0, NULL, NULL, NULL), 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_ROM_ONLY);
	CHECK_EQ_INT(do_play(0), EINVAL);
	CHECK_EQ_INT(do_pause(0), EINVAL);
	CHECK_EQ_U32(spi.access_count - first, 0);
	world_free();
}

/* The firmware does not reach the playing power state: 50 ms, then the channels are taken back. */
static void
test_play_timeout(void)
{
	struct ampspi_amp_config config;
	unsigned first;
	unsigned pos;

	config = config_reinit(1);
	world(&config, NULL);
	make_ready(0);
	spi.chip[0].config.ps_stuck = 1;
	first = spi.access_count;
	CHECK_EQ_INT(do_play(0), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 did not reach power state 0: 110\n"), 1);
	pos = find_write(first, A_MBOX_1, CMD_PLAY);
	CHECK(spi.accesses[spi.access_count - 2U].time_us - spi.accesses[pos].time_us >= 50000U);
	CHECK(spi.accesses[spi.access_count - 2U].time_us - spi.accesses[pos].time_us < 55000U);
	CHECK_EQ_U32(spi.accesses[spi.access_count - 1U].address, A_ASP_EN1);
	CHECK_EQ_U32(spi.accesses[spi.access_count - 1U].value, 0);
	CHECK_EQ_U32(spi.accesses[spi.access_count - 1U].write, 1);
	CHECK_EQ_U32(reg_of(0, A_ASP_EN1), 0);
	world_free();
}

/* A pause the firmware does not take still takes the channels away. */
static void
test_pause_timeout(void)
{
	struct ampspi_amp_config config;
	unsigned first;
	unsigned pos;

	config = config_reinit(1);
	world(&config, NULL);
	make_ready(0);
	CHECK_EQ_INT(do_play(0), 0);
	spi.chip[0].config.mbox_stuck = 1;
	first = spi.access_count;
	CHECK_EQ_INT(do_pause(0), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_U32(reg_of(0, A_ASP_EN1), 0);
	CHECK_EQ_U32(spi.accesses[spi.access_count - 1U].address, A_ASP_EN1);
	pos = find_write(first, A_MBOX_1, CMD_PAUSE);
	CHECK(spi.accesses[spi.access_count - 2U].time_us - spi.accesses[pos].time_us >= 5000U);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 mailbox command 0xb000002 not taken\n"), 1);
	world_free();
}

/* The protection check reports and clears what the two latches hold. */
static void
test_check(void)
{
	static const struct want trace_6[] = { RD(A_EINT_1), RD(A_EINT_8) };
	static const struct want trace_7[] = { RD(A_EINT_1), RD(A_EINT_8) };
	static const struct want trace_8[] = { RD(A_EINT_1), WR(A_EINT_1, 0x80000000U), RD(A_EINT_8) };
	static const struct want trace_9[] = { RD(A_EINT_1), RD(A_EINT_8), WR(A_EINT_8, 0x80000000U) };
	static const struct want trace_10[] = {
		RD(A_EINT_1), WR(A_EINT_1, 0x80000000U), RD(A_EINT_8), WR(A_EINT_8, 0x80000000U)
	};

	struct ampspi_amp_config config;
	uint32_t events;
	unsigned first;
	unsigned pos;

	config = config_reinit(1);
	world(&config, NULL);
	make_ready(0);

	/* Nothing set: two reads, no write. */
	first = spi.access_count;
	events = 0xFF;
	CHECK_EQ_INT(do_check(0, &events), 0);
	CHECK_EQ_U32(events, 0);
	pos = PART(first, trace_6);
	TRACE_END(pos);

	/* Other bits of the latches are not the events. */
	ampmodel_set(&spi.amp[0], A_EINT_1, 0x7FFFFFFFU);
	ampmodel_set(&spi.amp[0], A_EINT_8, 0x7FFFFFFFU);
	first = spi.access_count;
	CHECK_EQ_INT(do_check(0, &events), 0);
	CHECK_EQ_U32(events, 0);
	pos = PART(first, trace_7);
	TRACE_END(pos);

	/* The short latch: reported and written back to clear. */
	ampmodel_set(&spi.amp[0], A_EINT_1, 0x80000000U);
	ampmodel_set(&spi.amp[0], A_EINT_8, 0);
	first = spi.access_count;
	CHECK_EQ_INT(do_check(0, &events), 0);
	CHECK_EQ_U32(events, 1);
	pos = PART(first, trace_8);
	TRACE_END(pos);

	/* The over-temperature latch. */
	ampmodel_set(&spi.amp[0], A_EINT_1, 0);
	ampmodel_set(&spi.amp[0], A_EINT_8, 0x80000000U);
	first = spi.access_count;
	CHECK_EQ_INT(do_check(0, &events), 0);
	CHECK_EQ_U32(events, 2);
	pos = PART(first, trace_9);
	TRACE_END(pos);

	/* Both. */
	ampmodel_set(&spi.amp[0], A_EINT_1, 0xFFFFFFFFU);
	ampmodel_set(&spi.amp[0], A_EINT_8, 0xFFFFFFFFU);
	first = spi.access_count;
	CHECK_EQ_INT(do_check(0, &events), 0);
	CHECK_EQ_U32(events, 3);
	pos = PART(first, trace_10);
	TRACE_END(pos);

	/* No result pointer. */
	mutex_lock(&amp_mutex);
	CHECK_EQ_INT(cs35l56_check(&amp[0], NULL), EINVAL);
	mutex_unlock(&amp_mutex);
	world_free();
}

/* Suspend from each state. */
static void
test_suspend(void)
{
	static const struct want trace_11[] = {
		WR(A_MBOX_1, CMD_PAUSE), POLL(A_MBOX_1), WR(A_ASP_EN1, 0),
		POLL(A_PS), WR(A_EINT_4, 0x2)
	};
	static const struct want trace_12[] = { RD(A_PS), WR(A_EINT_4, 0x2) };
	static const struct want trace_13[] = { RD(A_PS), WR(A_EINT_4, 0x2) };

	struct ampspi_amp_config config;
	struct cs35l56_fw_state fw_state;
	unsigned first;
	unsigned pos;

	/* From playing: pause first, then wait for power state 3, then clear the boot latch. */
	config = config_reinit(1);
	world(&config, NULL);
	make_ready(0);
	CHECK_EQ_INT(do_play(0), 0);
	first = spi.access_count;
	CHECK_EQ_INT(do_suspend(0), 0);
	pos = PART(first, trace_11);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_SUSPENDED);
	CHECK_EQ_U32(reg_of(0, A_PS), 3);
	world_free();

	/* From ready: the firmware is idle already. */
	config = config_reinit(1);
	world(&config, NULL);
	make_ready(0);
	first = spi.access_count;
	CHECK_EQ_INT(do_suspend(0), 0);
	pos = PART(first, trace_12);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_SUSPENDED);
	world_free();

	/* From ROM only. */
	config = config_patch(1);
	world(&config, NULL);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	CHECK_EQ_INT(apply(0, NULL, NULL, NULL), 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_ROM_ONLY);
	first = spi.access_count;
	CHECK_EQ_INT(do_suspend(0), 0);
	pos = PART(first, trace_13);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_SUSPENDED);
	world_free();

	/* A state with nothing running is not touched but is marked suspended. */
	config = config_reinit(1);
	world(&config, NULL);
	first = spi.access_count;
	CHECK_EQ_INT(do_suspend(0), 0);
	CHECK_EQ_U32(spi.access_count - first, 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_SUSPENDED);
	CHECK_EQ_INT(start(0, &fw_state, NULL), 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_FW);
	first = spi.access_count;
	CHECK_EQ_INT(do_suspend(0), 0);
	CHECK_EQ_U32(spi.access_count - first, 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_SUSPENDED);
	world_free();

	/* The firmware never idles: 300 ms, then the error, the latch is cleared, and it is suspended. */
	config = config_reinit(1);
	world(&config, NULL);
	make_ready(0);
	CHECK_EQ_INT(do_play(0), 0);
	spi.chip[0].config.ps_stuck = 1;
	first = spi.access_count;
	CHECK_EQ_INT(do_suspend(0), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_SUSPENDED);
	CHECK_EQ_U32(spi.accesses[spi.access_count - 1U].address, A_EINT_4);
	CHECK_EQ_U32(spi.accesses[spi.access_count - 1U].value, 2);
	pos = find_write(first, A_ASP_EN1, 0);
	CHECK(spi.accesses[spi.access_count - 2U].time_us - spi.accesses[pos].time_us >= 300000U);
	CHECK(spi.accesses[spi.access_count - 2U].time_us - spi.accesses[pos].time_us < 310000U);
	world_free();
}

/* The shutdown for a reboot: only a playing amplifier, and never waiting for the bus. */
static void
test_shutdown(void)
{
	static const struct want trace_14[] = {
		WR(A_MBOX_1, CMD_PAUSE), POLL(A_MBOX_1), WR(A_ASP_EN1, 0)
	};

	struct ampspi_amp_config config;
	unsigned first;
	unsigned pos;

	config = config_reinit(1);
	world(&config, NULL);
	make_ready(0);

	/* Ready: nothing to stop. */
	first = spi.access_count;
	CHECK_EQ_INT(do_shutdown(0), 0);
	CHECK_EQ_U32(spi.access_count - first, 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);

	/* Playing: pause, wait for the mailbox, channels off. */
	CHECK_EQ_INT(do_play(0), 0);
	first = spi.access_count;
	CHECK_EQ_INT(do_shutdown(0), 0);
	pos = PART(first, trace_14);
	TRACE_END(pos);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_U32(reg_of(0, A_ASP_EN1), 0);

	/* The bus is released after: a transfer can be made. */
	cs42l43_spi_lock(&codec);
	cs42l43_spi_unlock(&codec);

	/* The bus is busy: nothing is written and the amplifier keeps its state. */
	CHECK_EQ_INT(do_play(0), 0);
	first = spi.access_count;
	mutex_lock(&amp_mutex);
	cs42l43_spi_lock(&codec);
	CHECK_EQ_INT(cs35l56_shutdown(&amp[0]), EBUSY);
	cs42l43_spi_unlock(&codec);
	mutex_unlock(&amp_mutex);
	CHECK_EQ_U32(spi.access_count - first, 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_PLAYING);

	/* The firmware does not answer: the channels are taken away all the same. */
	spi.chip[0].config.mbox_stuck = 1;
	first = spi.access_count;
	CHECK_EQ_INT(do_shutdown(0), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_U32(spi.accesses[spi.access_count - 1U].address, A_ASP_EN1);
	CHECK_EQ_U32(reg_of(0, A_ASP_EN1), 0);
	world_free();
}

static const struct {
	const char *name;
	void (*run)(void);
} cases[] = {
	{ "bind", test_bind },
	{ "fw-path", test_fw_path },
	{ "start-patch", test_start_patch },
	{ "start-reinit", test_start_reinit },
	{ "start-two-amps", test_start_two_amps },
	{ "start-failures", test_start_failures },
	{ "apply-refused", test_apply_refused },
	{ "apply-patch", test_apply_patch },
	{ "apply-still-missing", test_apply_still_missing },
	{ "apply-one-file", test_apply_one_file },
	{ "apply-reinit-both", test_apply_reinit_both },
	{ "apply-no-files", test_apply_no_files },
	{ "apply-damaged", test_apply_damaged },
	{ "apply-failures", test_apply_failures },
	{ "apply-cancel-between-transfers", test_apply_cancel_between_transfers },
	{ "apply-cancel-in-poll", test_apply_cancel_in_poll },
	{ "play-pause", test_play_pause },
	{ "play-channels", test_play_channels },
	{ "volume-before-ready", test_volume_before_ready },
	{ "play-refused", test_play_refused },
	{ "play-timeout", test_play_timeout },
	{ "pause-timeout", test_pause_timeout },
	{ "check", test_check },
	{ "suspend", test_suspend },
	{ "shutdown", test_shutdown }
};

int
main(void)
{
	unsigned index;
	int failed;

	images_build();
	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index].run();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-amp-play: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	if (failed == 0)
		printf("t-amp-play: all passed\n");
	return failed;
}
