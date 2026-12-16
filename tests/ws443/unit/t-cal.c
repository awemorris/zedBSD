/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the calibration module and of the speaker identifier's way to
 * the firmware file names.
 *
 * The unique identifier is worked out by hand from the byte order the
 * silicon record comes in: X, wafer, two bytes of test data, the lot number
 * (first byte most significant), Y, three unused bytes and the
 * voltage-scaling byte.  The names are the ones the naming rule gives for the
 * X9, whose firmware gives the speaker identifier 0 and whose subsystem
 * identifier is 17aa233b.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/errno.h>

#include <drivers/acpi/acpi.h>

#include "ace-acpi.h"
#include "ace-fw.h"
#include "cs35l56-cal.h"

#include "acpimodel.h"
#include "check.h"
#include "fake-kern.h"

/* The PCI address of the audio controller of the machine. */
#define PCI_ADR 0x001F0003U

/* The directory every name starts with. */
#define DIR "/lib/firmware/cirrus/"

/* The Device Properties UUID, as the buffer carries it. */
#define UUID_PROPS "Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01"

/* The path of the amplifier function that carries the speaker identifier. */
#define FUNCTION_PATH "\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6.AF01"

/*
 * Looks a node of the machine's namespace up by its path.
 */
static struct drv_acpi_node *
node_at(
	const char *path)
{
	struct drv_acpi_node *node;

	node = NULL;
	CHECK_EQ_INT(drv_acpi_lookup(NULL, path, &node), 0);
	return node;
}

/*
 * The silicon record of one amplifier is turned into its identifier.
 */
static void
test_uid(void)
{
	static const uint8_t record[12] = {
		0x11, 0x22, 0x33, 0x44, 0xA1, 0xB2, 0xC3, 0x55,
		0x66, 0x77, 0x88, 0x99
	};
	uint8_t otp[12];
	uint64_t uid;
	unsigned index;

	/* Every field lands where its place in the record says. */
	uid = 0xDEADBEEFDEADBEEFULL;
	CHECK_EQ_INT(cs35l56_uid_build(record, &uid), 0);
	CHECK_EQ_U64(uid, 0x00A1B2C399225511ULL);

	/* An empty record is identifier 0. */
	memset(otp, 0, sizeof(otp));
	CHECK_EQ_INT(cs35l56_uid_build(otp, &uid), 0);
	CHECK_EQ_U64(uid, 0);

	/* A full record fills the 56 bits the fields cover; the other bytes do not count. */
	memset(otp, 0xFF, sizeof(otp));
	CHECK_EQ_INT(cs35l56_uid_build(otp, &uid), 0);
	CHECK_EQ_U64(uid, 0x00FFFFFFFFFFFFFFULL);
	memset(otp, 0, sizeof(otp));
	otp[2] = 0xFF;
	otp[3] = 0xFF;
	otp[8] = 0xFF;
	otp[9] = 0xFF;
	otp[10] = 0xFF;
	CHECK_EQ_INT(cs35l56_uid_build(otp, &uid), 0);
	CHECK_EQ_U64(uid, 0);

	/* One byte at a time shows each field's place. */
	memset(otp, 0, sizeof(otp));
	otp[0] = 1;
	CHECK_EQ_INT(cs35l56_uid_build(otp, &uid), 0);
	CHECK_EQ_U64(uid, 0x1ULL);
	otp[0] = 0;
	otp[7] = 1;
	CHECK_EQ_INT(cs35l56_uid_build(otp, &uid), 0);
	CHECK_EQ_U64(uid, 0x100ULL);
	otp[7] = 0;
	otp[1] = 1;
	CHECK_EQ_INT(cs35l56_uid_build(otp, &uid), 0);
	CHECK_EQ_U64(uid, 0x10000ULL);
	otp[1] = 0;
	otp[11] = 1;
	CHECK_EQ_INT(cs35l56_uid_build(otp, &uid), 0);
	CHECK_EQ_U64(uid, 0x1000000ULL);
	otp[11] = 0;
	otp[6] = 1;
	CHECK_EQ_INT(cs35l56_uid_build(otp, &uid), 0);
	CHECK_EQ_U64(uid, 0x100000000ULL);
	otp[6] = 0;
	otp[5] = 1;
	CHECK_EQ_INT(cs35l56_uid_build(otp, &uid), 0);
	CHECK_EQ_U64(uid, 0x10000000000ULL);
	otp[5] = 0;
	otp[4] = 1;
	CHECK_EQ_INT(cs35l56_uid_build(otp, &uid), 0);
	CHECK_EQ_U64(uid, 0x1000000000000ULL);

	/* Two different records give two different identifiers. */
	for (index = 0; index < sizeof(record); index++) {
		uint64_t other;

		memcpy(otp, record, sizeof(otp));
		otp[index] ^= 0x01;
		CHECK_EQ_INT(cs35l56_uid_build(otp, &other), 0);
		if (index == 2 || index == 3 || index == 8 || index == 9 || index == 10)
			CHECK_EQ_U64(other, 0x00A1B2C399225511ULL);
		else
			CHECK(other != 0x00A1B2C399225511ULL);
	}

	/* Missing arguments. */
	CHECK_EQ_INT(cs35l56_uid_build(NULL, &uid), EINVAL);
	CHECK_EQ_INT(cs35l56_uid_build(record, NULL), EINVAL);
}

/*
 * No variable supplies calibration records, so no amplifier has one.
 */
static void
test_no_calibration(void)
{
	static const uint8_t variable[24] = {
		0x18, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
		0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
		0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03
	};
	struct cs35l56_cal_table table;
	struct cs35l56_cal_entry entry;

	/* Whatever the bytes are, the table holds no record and every search fails. */
	memset(&table, 0xFF, sizeof(table));
	CHECK_EQ_INT(cs35l56_cal_parse(variable, sizeof(variable), &table), 0);
	memset(&entry, 0xFF, sizeof(entry));
	CHECK_EQ_INT(cs35l56_cal_find(&table, 0x00A1B2C399225511ULL, &entry), ENOENT);
	CHECK_EQ_INT(cs35l56_cal_find(&table, 0, &entry), ENOENT);

	/* An empty variable is the same. */
	memset(&table, 0xFF, sizeof(table));
	CHECK_EQ_INT(cs35l56_cal_parse(NULL, 0, &table), 0);
	CHECK_EQ_INT(cs35l56_cal_find(&table, 1, &entry), ENOENT);

	/* Missing arguments. */
	CHECK_EQ_INT(cs35l56_cal_parse(variable, sizeof(variable), NULL), EINVAL);
	CHECK_EQ_INT(cs35l56_cal_parse(NULL, 4, &table), EINVAL);
	CHECK_EQ_INT(cs35l56_cal_find(NULL, 1, &entry), EINVAL);
	CHECK_EQ_INT(cs35l56_cal_find(&table, 1, NULL), EINVAL);
}

/*
 * Reads the machine's namespace, makes the key the way an amplifier's
 * caller does from the speaker identifier the firmware gives, and returns the
 * names of the left amplifier.
 */
static void
names_for_machine(
	struct ace_acpi_config *config,
	char names[][ACE_FW_NAME_MAX],
	unsigned *count)
{
	struct cs35l56_fw_key key;

	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, config), 0);

	/* The identifier is used when the firmware gave one, and left out when it did not. */
	memset(&key, 0, sizeof(key));
	key.ssid = 0x17aa233bU;
	key.rev = 0xb0;
	key.speaker_id = config->spk_id_valid != 0U ? (int)config->spk_id : -1;
	key.side = 0;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 6, count), 0);
}

/*
 * The speaker identifier the firmware gives is the one in the names, and no
 * other source is read.
 */
static void
test_speaker_id_names(void)
{
	struct ace_acpi_config config;
	char names[6][ACE_FW_NAME_MAX];
	unsigned count;

	/* The X9: the firmware gives 0. */
	acpimodel_load_x9();
	count = 99;
	names_for_machine(&config, names, &count);
	CHECK_EQ_U32(config.spk_id_valid, 1);
	CHECK_EQ_U32(config.spk_id, 0);
	CHECK_EQ_U32(count, 4);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.wmfw") == 0);
	CHECK(strcmp(names[1], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0.wmfw") == 0);
	CHECK(strcmp(names[2], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.bin") == 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid0.bin") == 0);

	/* Another value from the firmware gives other names. */
	acpimodel_load_x9();
	CHECK_EQ_INT(acpimodel_replace_value(node_at(FUNCTION_PATH), "EXT0",
					     acpimodel_parse_object("Package [2] { " UUID_PROPS ", Package [1] { "
								    "Package [2] { String \"01fa-spk-id-val\", Integer 0x1 } } }")), 0);
	names_for_machine(&config, names, &count);
	CHECK_EQ_U32(config.spk_id_valid, 1);
	CHECK_EQ_U32(config.spk_id, 1);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampl.wmfw") == 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-dsp1-misc-17aa233b-spkid1.bin") == 0);

	/* No identifier from the firmware leaves it out of the names. */
	acpimodel_load_x9();
	CHECK_EQ_INT(acpimodel_replace_value(node_at(FUNCTION_PATH), "EXT0",
					     acpimodel_parse_object("Package [0] { }")), 0);
	names_for_machine(&config, names, &count);
	CHECK_EQ_U32(config.spk_id_valid, 0);
	CHECK(strcmp(names[0], DIR "cs35l56-b0-dsp1-misc-17aa233b-ampl.wmfw") == 0);
	CHECK(strcmp(names[3], DIR "cs35l56-b0-dsp1-misc-17aa233b.bin") == 0);

	acpimodel_reset();
}

static const struct {
	const char *name;
	void (*run)(void);
} cases[] = {
	{ "uid", test_uid },
	{ "no_calibration", test_no_calibration },
	{ "speaker_id_names", test_speaker_id_names }
};

int
main(void)
{
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index].run();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-cal: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}
