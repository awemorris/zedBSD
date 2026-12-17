/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the speaker amplifier's identification and of its reset: the
 * order and the addresses of the register reads, the choice between the two
 * tables of status words, the checks of the values, the polls and their
 * limits, and the reset's two writes, against the SoundWire manager model
 * with the codec behind it, the model of the codec's SPI master and two
 * models of the amplifier.
 *
 * The expected values are worked out by hand.  A frame to the amplifier is
 * a 32-bit big-endian address, with the top bit set for a read, two bytes of
 * padding and the big-endian value, so reading REVID (address 4) sends
 * 80 00 00 04 00 00 and receives four bytes, and writing 0x02000007 to
 * the mailbox (address 0x11020) sends 00 01 10 20 00 00 02 00 00 07.  The
 * identification reads, in order:
 *   - IRQ1_STATUS (0xE004) twice, a millisecond apart, then waits 2.2 ms;
 *   - REVID (4), whose low byte 0xB0 selects the first table of status words
 *     and any other value the second;
 *   - the firmware boot state (0x28021E0 for the first table, 0x2803D20 for
 *     the second) until it is 2 or more and below 0xFFFF;
 *   - DEVID (0), whose low 24 bits must be 0x35A54, 0x35A56 or 0x35A57;
 *   - DSP_RESTRICT_STS1 (0x190F0), whose low three bits make it secured;
 *   - OTPID (0x10);
 *   - PROTECTION_STATUS (0x34000D8), whose bit 0 says no firmware is loaded;
 *   - FW_VER (0x2800010), which 0x00030404 makes version 3.4.4.
 * The reset writes the mailbox (0x11020) with 0x02000007, waits 4.7 ms,
 * writes the raw mailbox (0x11000) with 0x0A000000, waits 4.7 ms, and then
 * polls MBOX_2 (0x11024) until it is neither 0 nor all ones, polls the boot
 * state and reads the identification again.
 */

#include <errno.h>
#include <string.h>

#include "ampmodel.h"
#include "check.h"
#include "fake-kern.h"
#include "sdwmodel.h"

#include "ace-internal.h"

#define WINDOW		0x30100U

#define A_DEVID		0x00000000U
#define A_REVID		0x00000004U
#define A_OTPID		0x00000010U
#define A_IRQ1		0x0000E004U
#define A_MBOX_1_RAW	0x00011000U
#define A_MBOX_1	0x00011020U
#define A_MBOX_2	0x00011024U
#define A_RESTRICT	0x000190F0U
#define A_FW_VER	0x02800010U
#define A_PROTECTION	0x034000D8U
#define A_B0_HALO	0x028021E0U
#define A_B0_PM		0x02804308U
#define A_B2_HALO	0x02803D20U
#define A_B2_PM		0x02804678U

static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

static struct sdwmodel model;
static struct sdw_cdns cdns;
static struct sdw_bus bus;
static struct cs42l43 codec;
static struct ampspi spi;
static struct cs35l56 amp[2];
static struct mutex amp_mutex;

struct want {
	unsigned write;
	uint32_t address;
	uint32_t value;
};

static void
hook_trouble(
	void *context,
	unsigned dev_num)
{
	(void)context;
	(void)dev_num;
}

/*
 * The configuration of an amplifier that is awake and has booted: the later
 * revision, the supported part, no firmware loaded before a reset and
 * firmware 3.4.4 after it.
 */
static struct ampspi_amp_config
config_default(void)
{
	struct ampspi_amp_config config;

	memset(&config, 0, sizeof(config));
	config.devid = 0x00035A56U;
	config.revid = 0x000000B2U;
	config.otpid = 0x00000005U;
	config.restrict_sts = 0;
	config.protection_before = 0x00000001U;
	config.protection_after = 0;
	config.fw_ver_before = 0;
	config.fw_ver_after = 0x00030404U;
	config.halo_before = 5;
	config.halo_after = 3;
	config.mbox_delay_us = 20000;
	config.boot_delay_us = 60000;
	return config;
}

/*
 * Builds the world: a started bus with the codec numbered 1, its SPI master
 * set up, and the two amplifiers with the configurations given.
 */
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
	CHECK_EQ_INT(sdw_bus_init(&bus, &cdns, sdwmodel_io(&model), WINDOW, &hooks), 0);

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
}

static void
world_free(void)
{
	sdwmodel_set_sleep_hook(&model, NULL, NULL);
	sdwmodel_free(&model);
}

static int
identify(
	unsigned index,
	struct cs35l56_identity *identity)
{
	int error;

	mutex_lock(&amp_mutex);
	error = cs35l56_identify(&amp[index], identity);
	mutex_unlock(&amp_mutex);
	return error;
}

static int
probe_reset(
	unsigned index,
	struct cs35l56_identity *after)
{
	int error;

	mutex_lock(&amp_mutex);
	error = cs35l56_probe_reset(&amp[index], after);
	mutex_unlock(&amp_mutex);
	return error;
}

/*
 * Checks the accesses made since first against the list.
 */
static void
check_accesses(
	unsigned first,
	const struct want *want,
	unsigned count)
{
	unsigned index;

	CHECK_EQ_INT(spi.access_count - first, count);
	for (index = 0; index < count && first + index < spi.access_count; index++) {
		if (spi.accesses[first + index].write != want[index].write ||
		    spi.accesses[first + index].address != want[index].address ||
		    (want[index].write && spi.accesses[first + index].value != want[index].value))
			fake_fail(__FILE__, __LINE__,
				  "access %u: got %s 0x%x = 0x%x, want %s 0x%x = 0x%x", index,
				  spi.accesses[first + index].write ? "write" : "read",
				  (unsigned)spi.accesses[first + index].address,
				  (unsigned)spi.accesses[first + index].value,
				  want[index].write ? "write" : "read",
				  (unsigned)want[index].address, (unsigned)want[index].value);
	}
}

static void
test_identify(void)
{
	static const struct want order[] = {
		{ 0, A_IRQ1, 0 },
		{ 0, A_IRQ1, 0 },
		{ 0, A_REVID, 0 },
		{ 0, A_B2_HALO, 0 },
		{ 0, A_DEVID, 0 },
		{ 0, A_RESTRICT, 0 },
		{ 0, A_OTPID, 0 },
		{ 0, A_PROTECTION, 0 },
		{ 0, A_FW_VER, 0 }
	};
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	unsigned first;

	/* The later revision, the first amplifier on the GPIO select. */
	config = config_default();
	world(&config, &config);
	first = spi.access_count;
	memset(&identity, 0xFF, sizeof(identity));
	CHECK_EQ_INT(identify(0, &identity), 0);
	check_accesses(first, order, 9);
	CHECK_EQ_U32(identity.devid, 0x00035A56U);
	CHECK_EQ_U32(identity.revid, 0xB2U);
	CHECK_EQ_U32(identity.otpid, 5);
	CHECK_EQ_INT(identity.secured, 0);
	CHECK_EQ_U32(identity.fw_ver, 0);
	CHECK_EQ_INT(identity.fw_missing, 1);
	CHECK_EQ_INT(identity.b2_table, 1);
	CHECK_EQ_INT(amp[0].state, CS35L56_IDENTIFIED);
	CHECK_EQ_U32(amp[0].halo_state_reg, A_B2_HALO);
	CHECK_EQ_U32(amp[0].pm_state_reg, A_B2_PM);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 cs gpio devid 0x35a56 rev 0xb2 otp 0x5 secured no fw 0 missing 1\n"), 1);
	CHECK_EQ_INT(fake_log_count("treated as b2"), 0);

	/* Each read was a frame on the first chip select, and the reads are framed as the amplifier wants. */
	CHECK_EQ_INT(spi.frame_count - first, 9);
	CHECK_EQ_INT(spi.frames[first + 2].cs, 0);
	CHECK_EQ_INT(spi.frames[first + 2].tx_len, 6);
	CHECK_EQ_INT(spi.frames[first + 2].rx_len, 4);
	CHECK_EQ_INT(spi.frames[first + 2].tx[0], 0x80);
	CHECK_EQ_INT(spi.frames[first + 2].tx[1], 0x00);
	CHECK_EQ_INT(spi.frames[first + 2].tx[2], 0x00);
	CHECK_EQ_INT(spi.frames[first + 2].tx[3], 0x04);
	CHECK_EQ_INT(spi.frames[first + 2].tx[4], 0x00);
	CHECK_EQ_INT(spi.frames[first + 2].tx[5], 0x00);
	CHECK_EQ_INT(spi.frames[first + 3].tx[0], 0x82);
	CHECK_EQ_INT(spi.frames[first + 3].tx[1], 0x80);
	CHECK_EQ_INT(spi.frames[first + 3].tx[2], 0x3D);
	CHECK_EQ_INT(spi.frames[first + 3].tx[3], 0x20);

	/* The wake reads are a millisecond apart and the port gets 2.2 ms before the next read. */
	CHECK(spi.accesses[first + 1].time_us - spi.accesses[first].time_us >= 1000U);
	CHECK(spi.accesses[first + 2].time_us - spi.accesses[first + 1].time_us >= 2200U);

	/* The second amplifier is on the other chip select. */
	first = spi.access_count;
	CHECK_EQ_INT(identify(1, &identity), 0);
	check_accesses(first, order, 9);
	CHECK_EQ_INT(spi.frames[first + 4].cs, 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 cs native devid 0x35a56 rev 0xb2 otp 0x5 secured no fw 0 missing 1\n"), 1);
	world_free();
}

static void
test_b0(void)
{
	static const struct want order[] = {
		{ 0, A_IRQ1, 0 },
		{ 0, A_IRQ1, 0 },
		{ 0, A_REVID, 0 },
		{ 0, A_B0_HALO, 0 },
		{ 0, A_DEVID, 0 },
		{ 0, A_RESTRICT, 0 },
		{ 0, A_OTPID, 0 },
		{ 0, A_PROTECTION, 0 },
		{ 0, A_FW_VER, 0 }
	};
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	struct cs35l56_identity after;
	unsigned first;

	/* The first revision keeps the first table: the second table's words are not in the amplifier. */
	config = config_default();
	config.revid = 0x000000B0U;
	world(&config, NULL);
	first = spi.access_count;
	CHECK_EQ_INT(identify(0, &identity), 0);
	check_accesses(first, order, 9);
	CHECK_EQ_U32(identity.revid, 0xB0U);
	CHECK_EQ_INT(identity.b2_table, 0);
	CHECK_EQ_U32(amp[0].halo_state_reg, A_B0_HALO);
	CHECK_EQ_U32(amp[0].pm_state_reg, A_B0_PM);
	CHECK_EQ_INT(fake_log_count("treated as b2"), 0);
	CHECK_EQ_INT(fake_log_count("rev 0xb0 "), 1);

	/* The reset polls the same table. */
	first = spi.access_count;
	memset(&after, 0xFF, sizeof(after));
	CHECK_EQ_INT(probe_reset(0, &after), 0);
	CHECK_EQ_U32(after.revid, 0xB0U);
	CHECK_EQ_INT(after.b2_table, 0);
	CHECK_EQ_U32(after.fw_ver, 0x00030404U);
	world_free();

	/* The high bits of the revision register are not part of the revision. */
	config = config_default();
	config.revid = 0x0000A5B0U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_U32(identity.revid, 0xB0U);
	CHECK_EQ_INT(identity.b2_table, 0);
	world_free();
}

static void
test_other_revision(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	struct cs35l56_identity after;

	/* A revision that is neither is handled as the later one and logged. */
	config = config_default();
	config.revid = 0x000000B1U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_U32(identity.revid, 0xB1U);
	CHECK_EQ_INT(identity.b2_table, 1);
	CHECK_EQ_U32(amp[0].halo_state_reg, A_B2_HALO);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 rev 0xb1 treated as b2\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 cs gpio devid 0x35a56 rev 0xb1 "), 1);
	CHECK_EQ_INT(probe_reset(0, &after), 0);
	CHECK_EQ_U32(after.revid, 0xB1U);
	CHECK_EQ_INT(after.b2_table, 1);
	world_free();

	/* The log names the revision that was read. */
	config = config_default();
	config.revid = 0x00000001U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 rev 0x1 treated as b2\n"), 1);
	world_free();

	/* A revision of 0xB2 is the later one and needs no log. */
	config = config_default();
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(fake_log_count("treated as b2"), 0);
	world_free();
}

static void
test_devid(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	unsigned first;
	unsigned later;

	/* The other supported parts. */
	config = config_default();
	config.devid = 0x00035A54U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_U32(identity.devid, 0x00035A54U);
	world_free();

	config.devid = 0x00035A57U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_U32(identity.devid, 0x00035A57U);
	world_free();

	/* Only the low 24 bits are the part. */
	config.devid = 0xAB035A56U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_U32(identity.devid, 0x00035A56U);
	world_free();

	/* A part that is not one of them is refused and nothing more is read. */
	config.devid = 0x00035A55U;
	world(&config, NULL);
	first = spi.access_count;
	CHECK_EQ_INT(identify(0, &identity), ENODEV);
	CHECK_EQ_INT(amp[0].state, CS35L56_ABSENT);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 unknown devid 0x35a55\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 cs "), 0);
	later = spi.access_count;
	CHECK_EQ_INT(later - first, 5);
	CHECK_EQ_U32(spi.accesses[later - 1U].address, A_DEVID);
	world_free();

	config.devid = 0x00035A58U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), ENODEV);
	world_free();

	config.devid = 0x00045A56U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), ENODEV);
	world_free();

	config.devid = 0;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), ENODEV);
	world_free();
}

static void
test_values(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;

	/* The firmware version is the word the amplifier gives: 0x00030404 is 3.4.4. */
	config = config_default();
	config.fw_ver_before = 0x00030404U;
	config.protection_before = 0;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_U32(identity.fw_ver, 0x00030404U);
	CHECK_EQ_U32((identity.fw_ver >> 16) & 0xFFU, 3);
	CHECK_EQ_U32((identity.fw_ver >> 8) & 0xFFU, 4);
	CHECK_EQ_U32(identity.fw_ver & 0xFFU, 4);
	CHECK_EQ_INT(identity.fw_missing, 0);
	CHECK_EQ_INT(fake_log_count("secured no fw 0x30404 missing 0\n"), 1);
	world_free();

	/* Any of the low three bits of the restriction status makes it secured; the other bits do not. */
	config = config_default();
	config.restrict_sts = 0x00000001U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(identity.secured, 1);
	CHECK_EQ_INT(fake_log_count("secured yes fw 0 missing 1\n"), 1);
	world_free();

	config.restrict_sts = 0x00000002U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(identity.secured, 1);
	world_free();

	config.restrict_sts = 0x00000004U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(identity.secured, 1);
	world_free();

	config.restrict_sts = 0xFFFFFFF8U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(identity.secured, 0);
	world_free();

	/* Bit 0 of the protection status is the missing firmware; the others are not. */
	config = config_default();
	config.protection_before = 0x00000003U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(identity.fw_missing, 1);
	world_free();

	config.protection_before = 0xFFFFFFFEU;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(identity.fw_missing, 0);
	world_free();

	/* The OTP id is the whole register. */
	config = config_default();
	config.otpid = 0xDEADBEEFU;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_U32(identity.otpid, 0xDEADBEEFU);
	CHECK_EQ_INT(fake_log_count("otp 0xdeadbeef "), 1);
	world_free();
}

static void
test_waits(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	uint64_t before;
	uint64_t spent;
	unsigned first;
	unsigned halo_reads;
	unsigned index;

	/* An amplifier that sleeps wakes on the two reads and is read after the port is ready. */
	config = config_default();
	config.asleep = 1;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_U32(identity.devid, 0x00035A56U);
	world_free();

	/* A firmware that boots after 200 ms is waited for. */
	config = config_default();
	config.halo_delay_us = 200000;
	world(&config, NULL);
	before = fake_clock_us();
	CHECK_EQ_INT(identify(0, &identity), 0);
	spent = fake_clock_us() - before;
	CHECK(spent >= 200000U && spent < 250000U);
	world_free();

	/* One that does not boot is given up on after 250 ms, with nothing more read. */
	config = config_default();
	config.halo_before = 0;
	world(&config, NULL);
	first = spi.access_count;
	before = fake_clock_us();
	CHECK_EQ_INT(identify(0, &identity), ETIMEDOUT);
	spent = fake_clock_us() - before;
	CHECK(spent >= 250000U && spent < 300000U);
	CHECK_EQ_INT(amp[0].state, CS35L56_ABSENT);
	halo_reads = 0;
	for (index = first + 3U; index < spi.access_count; index++) {
		if (spi.accesses[index].address == A_B2_HALO)
			halo_reads++;
		else
			fake_fail(__FILE__, __LINE__, "access %u is 0x%x", index,
				  (unsigned)spi.accesses[index].address);
	}
	CHECK(halo_reads >= 100U);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 firmware boot not done: "), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 cs "), 0);
	world_free();

	/* A state of 1 is not a boot; 2 is; all ones read as 0xFFFF is not. */
	config = config_default();
	config.halo_before = 1;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), ETIMEDOUT);
	world_free();

	config.halo_before = 2;
	world(&config, NULL);
	first = spi.access_count;
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(spi.access_count - first, 9);
	world_free();

	config.halo_before = 0xFFFEU;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	world_free();

	config.halo_before = 0xFFFFU;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), ETIMEDOUT);
	world_free();

	config.halo_before = 0xFFFFFFFFU;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), ETIMEDOUT);
	world_free();
}

static void
sleep_hook(
	void *context)
{
	(void)context;

	/* While the amplifier resets, the bus stays taken. */
	if (fake_clock_us() < spi.quiet_until_us) {
		if (cs42l43_spi_trylock(&codec) == 0) {
			cs42l43_spi_unlock(&codec);
			fake_fail(__FILE__, __LINE__, "the SPI bus was free during the reset");
		}
	}
}

static void
test_reset(void)
{
	static const struct want tail[] = {
		{ 0, A_REVID, 0 },
		{ 0, A_DEVID, 0 },
		{ 0, A_RESTRICT, 0 },
		{ 0, A_OTPID, 0 },
		{ 0, A_PROTECTION, 0 },
		{ 0, A_FW_VER, 0 }
	};
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	struct cs35l56_identity after;
	unsigned first;
	unsigned index;
	unsigned mbox_reads;
	unsigned halo_reads;
	unsigned count;

	config = config_default();
	world(&config, &config);
	CHECK_EQ_INT(identify(0, &identity), 0);
	sdwmodel_set_sleep_hook(&model, sleep_hook, NULL);
	first = spi.access_count;
	memset(&after, 0xFF, sizeof(after));
	CHECK_EQ_INT(probe_reset(0, &after), 0);

	/* The reset is two writes in a row on the bus, then the polls, then the reads again. */
	CHECK_EQ_INT(spi.accesses[first].write, 1);
	CHECK_EQ_U32(spi.accesses[first].address, A_MBOX_1);
	CHECK_EQ_U32(spi.accesses[first].value, 0x02000007U);
	CHECK_EQ_INT(spi.accesses[first + 1U].write, 1);
	CHECK_EQ_U32(spi.accesses[first + 1U].address, A_MBOX_1_RAW);
	CHECK_EQ_U32(spi.accesses[first + 1U].value, 0x0A000000U);
	CHECK_EQ_INT(spi.frame_count - spi.access_count, 0);
	CHECK(spi.accesses[first + 1U].time_us - spi.accesses[first].time_us >= 4700U);
	CHECK(spi.accesses[first + 2U].time_us - spi.accesses[first + 1U].time_us >= 4700U);

	/* The frames are as the amplifier wants them. */
	CHECK_EQ_INT(spi.frames[first].tx_len, 10);
	CHECK_EQ_INT(spi.frames[first].rx_len, 0);
	CHECK_EQ_INT(spi.frames[first].tx[0], 0x00);
	CHECK_EQ_INT(spi.frames[first].tx[1], 0x01);
	CHECK_EQ_INT(spi.frames[first].tx[2], 0x10);
	CHECK_EQ_INT(spi.frames[first].tx[3], 0x20);
	CHECK_EQ_INT(spi.frames[first].tx[4], 0x00);
	CHECK_EQ_INT(spi.frames[first].tx[5], 0x00);
	CHECK_EQ_INT(spi.frames[first].tx[6], 0x02);
	CHECK_EQ_INT(spi.frames[first].tx[7], 0x00);
	CHECK_EQ_INT(spi.frames[first].tx[8], 0x00);
	CHECK_EQ_INT(spi.frames[first].tx[9], 0x07);
	CHECK_EQ_INT(spi.frames[first + 1U].tx[1], 0x01);
	CHECK_EQ_INT(spi.frames[first + 1U].tx[2], 0x10);
	CHECK_EQ_INT(spi.frames[first + 1U].tx[3], 0x00);
	CHECK_EQ_INT(spi.frames[first + 1U].tx[6], 0x0A);
	CHECK_EQ_INT(spi.frames[first + 1U].tx[7], 0x00);

	/* Then the mailbox is polled, then the boot state, in that order and only those. */
	index = first + 2U;
	mbox_reads = 0;
	while (index < spi.access_count && spi.accesses[index].address == A_MBOX_2) {
		CHECK_EQ_INT(spi.accesses[index].write, 0);
		mbox_reads++;
		index++;
	}
	CHECK(mbox_reads >= 2U);
	CHECK(spi.accesses[index - 1U].value != 0U);
	halo_reads = 0;
	while (index < spi.access_count && spi.accesses[index].address == A_B2_HALO) {
		CHECK_EQ_INT(spi.accesses[index].write, 0);
		halo_reads++;
		index++;
	}
	CHECK(halo_reads >= 2U);
	CHECK(spi.accesses[index - 1U].value >= 2U);
	count = spi.access_count - index;
	CHECK_EQ_INT(count, 6);
	check_accesses(index, tail, 6);

	/* What was read again is what the amplifier says after the reset. */
	CHECK_EQ_U32(after.devid, 0x00035A56U);
	CHECK_EQ_U32(after.revid, 0xB2U);
	CHECK_EQ_U32(after.otpid, 5);
	CHECK_EQ_INT(after.secured, 0);
	CHECK_EQ_U32(after.fw_ver, 0x00030404U);
	CHECK_EQ_INT(after.fw_missing, 0);
	CHECK_EQ_INT(after.b2_table, 1);
	CHECK_EQ_INT(amp[0].state, CS35L56_IDENTIFIED);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 after reset fw 0x30404 missing 0 secured no state identified\n"), 1);

	/* The value before the reset is not the value after it. */
	CHECK_EQ_U32(identity.fw_ver, 0);
	CHECK_EQ_INT(identity.fw_missing, 1);

	/* The second amplifier does the same on its select. */
	first = spi.access_count;
	CHECK_EQ_INT(identify(1, &identity), 0);
	CHECK_EQ_INT(probe_reset(1, &after), 0);
	CHECK_EQ_U32(after.fw_ver, 0x00030404U);
	CHECK_EQ_INT(spi.frames[first + 9U].cs, 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 after reset fw 0x30404 missing 0 secured no state identified\n"), 1);
	world_free();

	/* A secured amplifier says so after the reset as well. */
	config = config_default();
	config.restrict_sts = 4;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(probe_reset(0, &after), 0);
	CHECK_EQ_INT(after.secured, 1);
	CHECK_EQ_INT(fake_log_count("missing 0 secured yes state identified\n"), 1);
	world_free();

	/* A firmware that stays missing after the reset. */
	config = config_default();
	config.protection_after = 0x00000001U;
	config.fw_ver_after = 0;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(probe_reset(0, &after), 0);
	CHECK_EQ_INT(after.fw_missing, 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 after reset fw 0 missing 1 secured no state identified\n"), 1);
	world_free();

	/* A firmware that was there before the reset and is gone after it. */
	config = config_default();
	config.protection_before = 0;
	config.fw_ver_before = 0x00030404U;
	config.protection_after = 1;
	config.fw_ver_after = 0;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(identity.fw_missing, 0);
	CHECK_EQ_INT(probe_reset(0, &after), 0);
	CHECK_EQ_INT(after.fw_missing, 1);
	CHECK_EQ_U32(after.fw_ver, 0);
	world_free();
}

static void
test_reset_failures(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	struct cs35l56_identity after;
	uint64_t before;
	uint64_t spent;

	/* A mailbox that does not answer in 250 ms. */
	config = config_default();
	config.mbox_delay_us = 400000;
	config.boot_delay_us = 400000;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	before = fake_clock_us();
	CHECK_EQ_INT(probe_reset(0, &after), ETIMEDOUT);
	spent = fake_clock_us() - before;
	CHECK(spent >= 250000U + 9400U && spent < 300000U);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 reset did not complete: "), 1);
	CHECK_EQ_INT(fake_log_count("after reset"), 0);
	world_free();

	/* A mailbox that answers and a firmware that does not boot. */
	config = config_default();
	config.mbox_delay_us = 1000;
	config.boot_delay_us = 400000;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(probe_reset(0, &after), ETIMEDOUT);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 firmware boot not done after reset: "), 1);
	CHECK_EQ_INT(fake_log_count("after reset fw"), 0);
	world_free();

	/* A firmware that boots late but in time. */
	config = config_default();
	config.mbox_delay_us = 100000;
	config.boot_delay_us = 220000;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(probe_reset(0, &after), 0);
	world_free();

	/* A part that is another one after the reset is refused. */
	config = config_default();
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	ampmodel_set(&spi.amp[0], A_DEVID, 0x00035A56U);
	spi.amp[0].reg[0].reset_value = 0x00035A55U;
	CHECK_EQ_INT(probe_reset(0, &after), ENODEV);
	world_free();

	/* A master that does not answer fails the reset and no later step is made. */
	config = config_default();
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	spi.stuck = 1;
	CHECK_EQ_INT(probe_reset(0, &after), ETIMEDOUT);
	CHECK_EQ_INT(spi.write_count > 0U, 1);
	world_free();
}

static void
test_errors(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	struct cs35l56_identity after;
	struct cs35l56 unbound;
	unsigned first;

	config = config_default();
	world(&config, NULL);

	/* Missing arguments and an amplifier that was never bound. */
	mutex_lock(&amp_mutex);
	first = spi.access_count;
	CHECK_EQ_INT(cs35l56_identify(NULL, &identity), EINVAL);
	CHECK_EQ_INT(cs35l56_identify(&amp[0], NULL), EINVAL);
	memset(&unbound, 0, sizeof(unbound));
	CHECK_EQ_INT(cs35l56_identify(&unbound, &identity), EINVAL);
	CHECK_EQ_INT(cs35l56_probe_reset(NULL, &after), EINVAL);
	CHECK_EQ_INT(cs35l56_probe_reset(&amp[0], NULL), EINVAL);
	CHECK_EQ_INT(cs35l56_probe_reset(&unbound, &after), EINVAL);

	/* A reset before the identification is refused: the status words are not known. */
	CHECK_EQ_INT(cs35l56_probe_reset(&amp[0], &after), EINVAL);
	mutex_unlock(&amp_mutex);
	CHECK_EQ_INT(spi.access_count - first, 0);

	/* Both need the amplifier lock. */
	fake_expect_begin();
	CHECK_EQ_INT(cs35l56_identify(&amp[0], &identity), EINVAL);
	CHECK_EQ_U32(fake_expect_end(), 1);
	CHECK_EQ_INT(identify(0, &identity), 0);
	fake_expect_begin();
	CHECK_EQ_INT(cs35l56_probe_reset(&amp[0], &after), EINVAL);
	CHECK_EQ_U32(fake_expect_end(), 1);
	CHECK_EQ_INT(spi.access_count - first, 9);

	/* The bind leaves the amplifier absent. */
	CHECK_EQ_INT(amp[1].state, CS35L56_ABSENT);
	CHECK_EQ_INT(amp[1].index, 1);
	CHECK_EQ_INT(amp[1].cs, 1);
	CHECK(amp[1].codec == &codec);
	CHECK(amp[1].amp_mutex == &amp_mutex);
	CHECK_EQ_U32(amp[1].halo_state_reg, 0);
	world_free();

	/* A master that does not answer fails the identification at its first read that counts. */
	config = config_default();
	world(&config, NULL);
	spi.stuck = 1;
	CHECK_EQ_INT(identify(0, &identity), ETIMEDOUT);
	CHECK_EQ_INT(amp[0].state, CS35L56_ABSENT);
	CHECK_EQ_U32(amp[0].halo_state_reg, 0);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 cs "), 0);
	world_free();
}

static void
test_pauses(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	struct cs35l56_identity after;
	unsigned index;
	unsigned count;

	/* The identification sleeps twice and only twice: a millisecond between the wake reads, then 2.2 ms. */
	config = config_default();
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(model.sleep_log_count, 2);
	CHECK_EQ_INT(model.sleep_log[0], 1000);
	CHECK_EQ_INT(model.sleep_log[1], 2200);

	/* The reset sleeps 4.7 ms after each of its two writes, and then a millisecond per poll. */
	CHECK_EQ_INT(probe_reset(0, &after), 0);
	count = model.sleep_log_count;
	CHECK(count >= 2U + 2U + 10U);
	CHECK_EQ_INT(model.sleep_log[2], 4700);
	CHECK_EQ_INT(model.sleep_log[3], 4700);
	for (index = 4; index < count && index < 256U; index++)
		CHECK_EQ_INT(model.sleep_log[index], 1000);
	world_free();
}

static void
test_answers(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	struct cs35l56_identity after;

	/* All ones is a bus that reads as nothing, not an answer. */
	config = config_default();
	config.mbox_answer = 0xFFFFFFFFU;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(probe_reset(0, &after), ETIMEDOUT);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 reset did not complete: "), 1);
	world_free();

	/* Any other nonzero word is. */
	config.mbox_answer = 0xFFFFFFFEU;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(probe_reset(0, &after), 0);
	world_free();

	config.mbox_answer = 0x80000000U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(probe_reset(0, &after), 0);
	world_free();

	config.mbox_answer = 0x00000002U;
	world(&config, NULL);
	CHECK_EQ_INT(identify(0, &identity), 0);
	CHECK_EQ_INT(probe_reset(0, &after), 0);
	world_free();
}

static void
test_bad_binds(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	struct cs35l56_identity after;
	struct cs35l56 odd;

	config = config_default();
	world(&config, NULL);
	CHECK_EQ_U32(amp[0].pm_state_reg, 0);
	CHECK_EQ_U32(amp[0].halo_state_reg, 0);

	/* An amplifier with a codec and no lock, or a lock and no codec, is not usable. */
	odd = amp[0];
	odd.amp_mutex = NULL;
	CHECK_EQ_INT(cs35l56_identify(&odd, &identity), EINVAL);
	CHECK_EQ_INT(cs35l56_probe_reset(&odd, &after), EINVAL);
	odd = amp[0];
	odd.codec = NULL;
	odd.ctrl = NULL;
	CHECK_EQ_INT(cs35l56_identify(&odd, &identity), EINVAL);
	CHECK_EQ_INT(cs35l56_probe_reset(&odd, &after), EINVAL);
	odd = amp[0];
	odd.halo_state_reg = 0x1234U;
	odd.codec = NULL;
	odd.ctrl = NULL;
	CHECK_EQ_INT(cs35l56_probe_reset(&odd, &after), EINVAL);
	odd = amp[0];
	odd.halo_state_reg = 0x1234U;
	odd.amp_mutex = NULL;
	CHECK_EQ_INT(cs35l56_probe_reset(&odd, &after), EINVAL);
	CHECK_EQ_INT(spi.access_count, 0);
	world_free();
}

/*
 * Makes one command to the codec fail, in turn each command of an
 * operation, and checks that an operation that reports success did all its
 * reads and writes.  The two wake reads are the exception: their answers are
 * not looked at.
 */
static void
sweep(
	int kind)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	struct cs35l56_identity after;
	unsigned skip;
	unsigned step;
	unsigned limit;
	unsigned failed;
	unsigned writes;
	unsigned index;
	unsigned first;
	int error;

	config = config_default();
	config.mbox_delay_us = 3000;
	config.boot_delay_us = 6000;
	step = kind == 0 ? 3U : 7U;
	limit = kind == 0 ? 3000U : 12000U;
	failed = 0;
	for (skip = 0; skip < limit; skip += step) {
		world(&config, NULL);
		if (kind == 1)
			CHECK_EQ_INT(identify(0, &identity), 0);
		first = spi.access_count;
		model.peripheral[0].fail_skip = skip;
		model.peripheral[0].nak_count = 1;
		fake_expect_begin();
		if (kind == 0)
			error = identify(0, &identity);
		else
			error = probe_reset(0, &after);
		(void)fake_expect_end();
		if (model.peripheral[0].nak_count != 0U) {
			world_free();
			break;
		}
		if (error != 0) {
			failed++;
			if (error != EIO)
				fake_fail(__FILE__, __LINE__, "kind %d: a failure at %u was reported as %d", kind,
					  skip, error);
		} else if (kind == 0) {
			if (spi.access_count - first < 7U ||
			    spi.accesses[spi.access_count - 1U].address != A_FW_VER)
				fake_fail(__FILE__, __LINE__, "identify: success after a failure at %u", skip);
		} else {
			writes = 0;
			for (index = first; index < spi.access_count; index++) {
				if (spi.accesses[index].write)
					writes++;
			}
			if (writes != 2U || spi.access_count - first < 10U ||
			    spi.accesses[spi.access_count - 1U].address != A_FW_VER)
				fake_fail(__FILE__, __LINE__, "reset: success after a failure at %u", skip);
		}
		world_free();
	}
	CHECK(failed >= 10U);
}

static void
test_failures(void)
{
	sweep(0);
	sweep(1);
}

static void
test_last_look(void)
{
	struct ampspi_amp_config config;
	struct cs35l56_identity identity;
	uint64_t started;
	uint64_t first;
	unsigned index;
	unsigned back;

	/* The poll of the boot state starts where the frame of its first read does. */
	config = config_default();
	world(&config, NULL);
	model.per_word_us = 100;
	ampmodel_set(&spi.amp[0], A_B2_HALO, 0);
	started = fake_clock_us();
	CHECK_EQ_INT(identify(0, &identity), ETIMEDOUT);
	first = 0;
	for (index = 0; index < spi.access_count; index++) {
		if (spi.accesses[index].address == A_B2_HALO) {
			first = spi.accesses[index].begin_us - started;
			break;
		}
	}
	CHECK(first > 0U);
	world_free();

	/*
	 * A firmware that boots at any time up to the 250 ms that are waited
	 * is seen, whichever look at its state the boot falls between: the look
	 * made after the time ran out sees a boot that came in time.
	 */
	for (back = 0; back <= 16000U; back += 500U) {
		config = config_default();
		world(&config, NULL);
		model.per_word_us = 100;
		ampmodel_set(&spi.amp[0], A_B2_HALO, 0);
		started = fake_clock_us();
		spi.chip[0].first_boot_pending = 1;
		spi.chip[0].first_boot_at_us = started + first + 250000U - back;
		CHECK_EQ_INT(identify(0, &identity), 0);
		world_free();
	}
}

int
main(void)
{
	fake_kern_reset();
	test_identify();
	test_b0();
	test_other_revision();
	test_devid();
	test_values();
	test_waits();
	test_reset();
	test_reset_failures();
	test_errors();
	test_pauses();
	test_answers();
	test_bad_binds();
	test_failures();
	test_last_look();
	return fake_kern_finish() != 0;
}
