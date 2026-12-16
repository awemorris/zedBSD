/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the codec's identification: the reads of the device id, the
 * revisions, the processor's firmware and BIOS revisions and the hardware
 * lock, against the SoundWire manager model with one peripheral.
 *
 * The expected numbers are worked out by hand from the layout of the
 * processor's revision register (firmware major in bits 3:0, minor in bits
 * 7:4, subminor in bits 15:8; BIOS major in bits 19:16, minor in bits 23:20,
 * subminor in bits 31:24), packed as 0xMmss:
 *   - the ROM revision 2.0.1 is 0x0102 in the register and 0x2001 packed;
 *   - firmware 2.1.3 is 0x0312 in the register and 0x2103 packed, patched;
 *   - firmware 2.2.0 is 0x0022 in the register and 0x2200 packed, the first
 *     firmware that is the shadow image;
 *   - BIOS 1.0.2 is 0x02010000 in the register and 0x1002 packed, the first
 *     BIOS that is the shadow image; BIOS 1.0.1 is 0x01010000 and 0x1001.
 * A command word is the operation (2 read, 3 write) in bits 31:28, the device
 * number in bits 27:24, the address in bits 23:8 and the data in bits 7:0, so
 * a 32-bit access to an address is four words at address, address + 1, + 2
 * and + 3.
 */

#include <errno.h>
#include <string.h>

#include "check.h"
#include "fake-kern.h"
#include "sdwmodel.h"

#include "ace-internal.h"

#define WINDOW		0x30100U

static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

static struct sdwmodel model;
static struct sdw_cdns cdns;
static struct sdw_bus bus;
static struct cs42l43 codec;

static void
hook_trouble(
	void *context,
	unsigned dev_num)
{
	(void)context;
	(void)dev_num;
}

/*
 * Builds the world: a started bus with the codec numbered 1, the identity
 * registers holding the values the test gives.
 */
static void
world(
	uint32_t devid,
	uint32_t revid,
	uint32_t otp,
	uint32_t mcu,
	uint32_t boot)
{
	struct sdw_bus_hooks hooks;
	struct sdw_bus_shape shape;
	struct sdw_adr expected;
	unsigned dev_num;

	fake_log_clear();
	memset(&cdns, 0, sizeof(cdns));
	memset(&bus, 0, sizeof(bus));
	memset(&codec, 0, sizeof(codec));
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
	CHECK_EQ_INT(dev_num, 1);

	sdwmodel_peripheral_set_word(&model, 0, 0x3000, devid);
	sdwmodel_peripheral_set_word(&model, 0, 0x3004, revid);
	sdwmodel_peripheral_set_word(&model, 0, 0xB02C, otp);
	sdwmodel_peripheral_set_word(&model, 0, 0x114000, mcu);
	sdwmodel_peripheral_set_word(&model, 0, 0x101000, boot);

	cs42l43_bind(&codec, &bus, dev_num);
}

static void
world_free(void)
{
	sdwmodel_free(&model);
}

/*
 * Checks that the probe made the identification reads in order: the clock
 * divider write first, then the device id.
 */
static void
check_order(
	unsigned first)
{
	static const uint32_t want[] = {
		0x31706801U, 0x31706900U, 0x31706A00U, 0x31706B00U,
		0x21300000U, 0x21300100U, 0x21300200U, 0x21300300U
	};
	unsigned index;

	for (index = 0; index < 8; index++)
		CHECK_EQ_U32(sdwmodel_command_word(&model, first + index), want[index]);
}

static void
test_rom(void)
{
	struct cs42l43_identity identity;
	unsigned first;

	/* The ROM processor with the hardware lock set. */
	world(0x00042A43U, 0x00000007U, 0x00000003U, 0x00000102U, 0x00000002U);
	first = sdwmodel_command_count(&model);
	memset(&identity, 0, sizeof(identity));
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), 0);
	check_order(first);
	CHECK_EQ_U32(identity.devid, 0x00042A43U);
	CHECK_EQ_U32(identity.revid, 7);
	CHECK_EQ_U32(identity.otp, 3);
	CHECK_EQ_U32(identity.mcu_rev, 0x2001);
	CHECK_EQ_U32(identity.bios_rev, 0);
	CHECK_EQ_INT(identity.patched, 0);
	CHECK_EQ_INT(identity.shadow, 0);
	CHECK_EQ_INT(identity.hw_lock, 1);
	CHECK_EQ_INT(codec.state, CS42L43_IDENTIFIED);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x7068), 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid 0x42a43 rev 0x7 mcu rom fw 0x2001 bios 0 lock yes\n"), 1);
	world_free();

	/* Without the hardware lock the line says so. */
	world(0x00042A43U, 0x00000007U, 0x00000003U, 0x00000102U, 0x00000000U);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), 0);
	CHECK_EQ_INT(identity.hw_lock, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid 0x42a43 rev 0x7 mcu rom fw 0x2001 bios 0 lock no\n"), 1);

	/* Only the lock bit counts: the other bits of the register do not. */
	world_free();
	world(0x00042A43U, 0x00000007U, 0x00000003U, 0x00000102U, 0xFFFFFFFDU);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), 0);
	CHECK_EQ_INT(identity.hw_lock, 0);
	world_free();
	world(0x00042A43U, 0x00000007U, 0x00000003U, 0x00000102U, 0x00000002U);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), 0);
	CHECK_EQ_INT(identity.hw_lock, 1);
	world_free();
}

static void
test_patched_and_shadow(void)
{
	struct cs42l43_identity identity;

	/* A firmware that differs from the ROM is patched but not shadow. */
	world(0x00042A43U, 0x00000007U, 0x00000003U, 0x00000312U, 0x00000000U);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), 0);
	CHECK_EQ_U32(identity.mcu_rev, 0x2103);
	CHECK_EQ_INT(identity.patched, 1);
	CHECK_EQ_INT(identity.shadow, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid 0x42a43 rev 0x7 mcu patched fw 0x2103 bios 0 lock no\n"), 1);
	world_free();

	/* Firmware 2.2.0 is the shadow image. */
	world(0x00042A43U, 0x00000007U, 0x00000003U, 0x00000022U, 0x00000000U);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), 0);
	CHECK_EQ_U32(identity.mcu_rev, 0x2200);
	CHECK_EQ_INT(identity.patched, 1);
	CHECK_EQ_INT(identity.shadow, 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid 0x42a43 rev 0x7 mcu shadow fw 0x2200 bios 0 lock no\n"), 1);
	world_free();

	/* Firmware 2.1.255 just below it is patched only. */
	world(0x00042A43U, 0x00000007U, 0x00000003U, 0x0000FF12U, 0x00000000U);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), 0);
	CHECK_EQ_U32(identity.mcu_rev, 0x21FF);
	CHECK_EQ_INT(identity.patched, 1);
	CHECK_EQ_INT(identity.shadow, 0);
	world_free();

	/* BIOS 1.0.2 is the shadow image; the ROM firmware does not matter. */
	world(0x00042A43U, 0x00000007U, 0x00000003U, 0x02010102U, 0x00000000U);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), 0);
	CHECK_EQ_U32(identity.mcu_rev, 0x2001);
	CHECK_EQ_U32(identity.bios_rev, 0x1002);
	CHECK_EQ_INT(identity.patched, 1);
	CHECK_EQ_INT(identity.shadow, 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid 0x42a43 rev 0x7 mcu shadow fw 0x2001 bios 0x1002 lock no\n"), 1);
	world_free();

	/* BIOS 1.0.1 is patched only. */
	world(0x00042A43U, 0x00000007U, 0x00000003U, 0x01010102U, 0x00000000U);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), 0);
	CHECK_EQ_U32(identity.bios_rev, 0x1001);
	CHECK_EQ_INT(identity.patched, 1);
	CHECK_EQ_INT(identity.shadow, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid 0x42a43 rev 0x7 mcu patched fw 0x2001 bios 0x1001 lock no\n"), 1);
	world_free();
}

static void
test_wrong_part(void)
{
	struct cs42l43_identity identity;
	unsigned first;

	/* Variant B is recognised and refused as unsupported. */
	world(0x0042A43BU, 0x00000007U, 0x00000003U, 0x00000102U, 0x00000002U);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), ENOTSUP);
	CHECK_EQ_INT(codec.state, CS42L43_NONE);
	CHECK_EQ_INT(fake_log_count("cs42l43: variant B (devid 0x42a43b) is not supported\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid "), 0);
	world_free();

	/* Any other id is not a CS42L43. */
	world(0x12345678U, 0x00000007U, 0x00000003U, 0x00000102U, 0x00000002U);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), ENODEV);
	CHECK_EQ_INT(codec.state, CS42L43_NONE);
	CHECK_EQ_INT(fake_log_count("cs42l43: unrecognised devid 0x12345678\n"), 1);
	world_free();

	/* An id that differs in one bit is refused as well. */
	world(0x00042A42U, 0x00000007U, 0x00000003U, 0x00000102U, 0x00000002U);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), ENODEV);
	world_free();

	/* After a refusal the probe has made only the divider write and the id read. */
	world(0x12345678U, 0x00000007U, 0x00000003U, 0x00000102U, 0x00000002U);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), ENODEV);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 8);
	world_free();
}

static void
test_arguments(void)
{
	struct cs42l43_identity identity;
	struct cs42l43 unbound;

	world(0x00042A43U, 0x00000007U, 0x00000003U, 0x00000102U, 0x00000002U);
	CHECK_EQ_INT(cs42l43_probe(NULL, &identity), EINVAL);
	CHECK_EQ_INT(cs42l43_probe(&codec, NULL), EINVAL);
	memset(&unbound, 0, sizeof(unbound));
	CHECK_EQ_INT(cs42l43_probe(&unbound, &identity), EINVAL);
	world_free();
}

int
main(void)
{
	fake_kern_reset();
	test_rom();
	test_patched_and_shadow();
	test_wrong_part();
	test_arguments();
	return fake_kern_finish() != 0;
}
