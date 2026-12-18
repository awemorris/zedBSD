/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the ACPI reader on machines with more than one link and more
 * than one peripheral.
 *
 * The fixtures are those of acpimodel_load_fixture.  The expected values are
 * worked out by hand from them:
 *   - the X9 machine lists four links; link 0 has the codec 01fa:4243 with
 *     29 vendor properties in its functions (14 and 15), and links 1 to 3 have
 *     no peripheral and the platform's quirk mask 2, which disables a link,
 *     so nothing is reported for them;
 *   - the amplifier of a manufacturer on each of links 2 and 3 has the
 *     address 0x00023201FA355601 and 0x00033301FA355601, and the platform's
 *     quirk mask of those links is 0, so the links are listed and enabled;
 *   - a second peripheral on link 0 is kept after the codec because its
 *     address is greater (0x3002... against 0x3001...), and its records follow
 *     the codec's in the pool;
 *   - a pool keeps 96 records: the codec's 14 and then 82 of the 100 more,
 *     which leaves 18 dropped, reported once with the total of all links.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ace-acpi.h"
#include "ace-internal.h"

#include "acpimodel.h"
#include "check.h"
#include "fake-kern.h"

/* The PCI address of the audio controller of the machine. */
#define PCI_ADR 0x001F0003U

static struct ace_acpi_config config;

/* The machine of the first fixture: the codec on link 0 and the platform's other links disabled. */
static void
test_x9(void)
{
	const struct ace_acpi_link_info *info;
	unsigned live;

	acpimodel_load_fixture(ACPIMODEL_FIXTURE_X9);
	live = acpimodel_objects_live();
	fake_log_clear();
	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, &config), 0);

	/* The four links are listed; only link 0 has a peripheral. */
	CHECK_EQ_U32(config.links[0].listed, 1);
	CHECK_EQ_U32(config.links[1].listed, 1);
	CHECK_EQ_U32(config.links[2].listed, 1);
	CHECK_EQ_U32(config.links[3].listed, 1);
	CHECK_EQ_U32(config.links[0].peripheral_count, 1);
	CHECK_EQ_U32(config.links[1].peripheral_count, 0);
	CHECK_EQ_U32(config.links[2].peripheral_count, 0);
	CHECK_EQ_U32(config.links[3].peripheral_count, 0);

	/* The codec's address, its device properties and its 29 vendor properties. */
	info = &config.links[0];
	CHECK_EQ_U64(info->peripheral[0].adr, 0x3001FA424301ULL);
	CHECK_EQ_U32(info->peripheral[0].paging_supported, 1);
	CHECK_EQ_U32(info->peripheral[0].source_ports, 0x1E);
	CHECK_EQ_U32(info->peripheral[0].sink_ports, 0x60);
	CHECK_EQ_U32(info->peripheral[0].prop_first, 0);
	CHECK_EQ_U32(info->peripheral[0].prop_count, 29);
	CHECK_EQ_U32(info->prop_count, 29);
	CHECK_EQ_U32(info->prop_dropped, 0);

	/* The links' own properties: link 0's quirk mask is 0 and the others' is 2. */
	CHECK_EQ_U32(config.links[0].props.quirk_mask, 0);
	CHECK_EQ_U32(config.links[1].props.quirk_mask, 2);
	CHECK_EQ_U32(config.links[2].props.quirk_mask, 2);
	CHECK_EQ_U32(config.links[3].props.quirk_mask, 2);
	CHECK_EQ_U32(config.links[3].props.rows, 50);

	/* The fields the rest of the driver reads repeat link 0's. */
	CHECK_EQ_U64(config.peripheral_adr, 0x3001FA424301ULL);
	CHECK_EQ_U32(config.link0.rows, 50);
	CHECK_EQ_U32(config.other_quirk[2], 2);

	/* Nothing is reported, and nothing is kept. */
	CHECK_EQ_U32(fake_log_count("ace:"), 0);
	CHECK_EQ_U32(acpimodel_objects_live(), live);
}

/* An amplifier on each of links 2 and 3, as the codec-on-link-0 laptops list them. */
static void
test_l0_amps_l23(void)
{
	acpimodel_load_fixture(ACPIMODEL_FIXTURE_L0_AMPS_L23);
	fake_log_clear();
	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, &config), 0);

	/* Link 0 is as before; links 2 and 3 have one peripheral each. */
	CHECK_EQ_U32(config.links[0].peripheral_count, 1);
	CHECK_EQ_U32(config.links[1].peripheral_count, 0);
	CHECK_EQ_U32(config.links[2].peripheral_count, 1);
	CHECK_EQ_U32(config.links[3].peripheral_count, 1);
	CHECK_EQ_U64(config.links[2].peripheral[0].adr, 0x00023201FA355601ULL);
	CHECK_EQ_U64(config.links[3].peripheral[0].adr, 0x00033301FA355601ULL);
	CHECK_EQ_U32(config.links[2].props.quirk_mask, 0);
	CHECK_EQ_U32(config.links[3].props.quirk_mask, 0);

	/* The amplifier of link 2 has two vendor properties in its own link's pool. */
	CHECK_EQ_U32(config.links[2].peripheral[0].prop_first, 0);
	CHECK_EQ_U32(config.links[2].peripheral[0].prop_count, 2);
	CHECK_EQ_U32(config.links[2].prop_count, 2);
	CHECK_EQ_INT(strcmp(config.links[2].prop[0].key, "01fa-first"), 0);
	CHECK_EQ_U32(config.links[2].prop[0].function_adr, 1);
	CHECK_EQ_U64(config.links[2].prop[1].value, 2);
	CHECK_EQ_U32(config.links[3].peripheral[0].prop_count, 0);

	/* Link 0's pool is unchanged. */
	CHECK_EQ_U32(config.links[0].prop_count, 29);

	/* Links 2 and 3 are enabled, so no link of the manager is without a peripheral. */
	CHECK_EQ_U32(fake_log_count("no SoundWire peripheral listed"), 0);
	CHECK_EQ_U32(fake_log_count("ace:"), 0);
	CHECK_EQ_U32(config.other_quirk[0], 2);
	CHECK_EQ_U32(config.other_quirk[1], 0);
	CHECK_EQ_U32(config.other_quirk[2], 0);
}

/* Link 0 has only a peripheral of another manufacturer. */
static void
test_unknown_only(void)
{
	acpimodel_load_fixture(ACPIMODEL_FIXTURE_UNKNOWN_ONLY);
	fake_log_clear();
	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, &config), 0);

	/* The reader does not judge the peripheral: it is listed with its functions' properties. */
	CHECK_EQ_U32(config.links[0].peripheral_count, 1);
	CHECK_EQ_U64(config.links[0].peripheral[0].adr, 0x30025D071301ULL);
	CHECK_EQ_U32(config.links[0].peripheral[0].prop_count, 29);
	CHECK_EQ_U64(config.peripheral_adr, 0x30025D071301ULL);
	CHECK_EQ_U32(fake_log_count("ace:"), 0);
}

/* A second peripheral on link 0 comes after the codec, with its records after the codec's. */
static void
test_second_unknown(void)
{
	const struct ace_acpi_link_info *info;

	acpimodel_load_fixture(ACPIMODEL_FIXTURE_SECOND_UNKNOWN);
	fake_log_clear();
	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, &config), 0);

	info = &config.links[0];
	CHECK_EQ_U32(info->peripheral_count, 2);
	CHECK_EQ_U64(info->peripheral[0].adr, 0x3001FA424301ULL);
	CHECK_EQ_U64(info->peripheral[1].adr, 0x30025D071301ULL);

	/* The codec keeps its 29 records and the second peripheral's three follow. */
	CHECK_EQ_U32(info->peripheral[0].prop_first, 0);
	CHECK_EQ_U32(info->peripheral[0].prop_count, 29);
	CHECK_EQ_U32(info->peripheral[1].prop_first, 29);
	CHECK_EQ_U32(info->peripheral[1].prop_count, 3);
	CHECK_EQ_U32(info->prop_count, 32);
	CHECK_EQ_INT(strcmp(info->prop[29].key, "rtk-a"), 0);
	CHECK_EQ_U64(info->prop[31].value, 3);

	/* The first peripheral stays the one the old fields describe. */
	CHECK_EQ_U64(config.peripheral_adr, 0x3001FA424301ULL);
	CHECK_EQ_U32(fake_log_count("ace:"), 0);
}

/* A pool that is full drops the rest and says so once. */
static void
test_pool_full(void)
{
	acpimodel_load_fixture(ACPIMODEL_FIXTURE_POOL_FULL);
	fake_log_clear();
	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, &config), 0);

	CHECK_EQ_U32(config.links[0].prop_count, 96);
	CHECK_EQ_U32(config.links[0].prop_dropped, 18);
	CHECK_EQ_U32(config.links[0].peripheral[0].prop_count, 96);
	CHECK_EQ_U32(fake_log_count("ace: ACPI vendor properties overflow, 18 dropped\n"), 1);
	CHECK_EQ_U32(fake_log_count("ace:"), 1);
}

/* The vendor properties of a function that cannot be read are logged with the link and skipped. */
static void
test_unreadable(void)
{
	acpimodel_load_fixture(ACPIMODEL_FIXTURE_L23_UNREADABLE);
	fake_log_clear();
	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, &config), 0);

	CHECK_EQ_U32(fake_log_count("ace: link 2 peripheral 01fa:3556 function 1 properties unreadable: 22\n"), 1);
	CHECK_EQ_U32(fake_log_count("ace:"), 1);
	CHECK_EQ_U32(config.links[2].peripheral_count, 1);
	CHECK_EQ_U32(config.links[2].prop_count, 0);
	CHECK_EQ_U32(config.links[0].prop_count, 29);
}

/* A listed link with no peripheral is reported unless its quirk mask disables it. */
static void
test_empty_links(void)
{
	acpimodel_load_fixture(ACPIMODEL_FIXTURE_L0_AMPS_L23);
	acpimodel_remove_node(acpimodel_add_path("\\_SB_.PC00.HDAS.IDA_.SNDW.SWD3", DRV_ACPI_TYPE_DEVICE));
	fake_log_clear();
	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, &config), 0);

	/* Link 3 is enabled and empty: it is reported.  Link 1 is disabled and empty: it is not. */
	CHECK_EQ_U32(config.links[3].peripheral_count, 0);
	CHECK_EQ_U32(fake_log_count("ace: no SoundWire peripheral listed for link 3\n"), 1);
	CHECK_EQ_U32(fake_log_count("ace: no SoundWire peripheral listed for link 1\n"), 0);
	CHECK_EQ_U32(fake_log_count("ace:"), 1);
}

/* More peripherals than a link keeps are dropped, in the order of their addresses, and reported. */
static void
test_peripherals_full(void)
{
	struct drv_acpi_node *node;
	char path[64];
	unsigned index;

	/* A manager of one link with ten peripherals, the codec's address plus 0 to 9. */
	acpimodel_reset();
	node = acpimodel_add_path("\\_SB_.HDAS", DRV_ACPI_TYPE_DEVICE);
	CHECK(node != NULL);
	CHECK_EQ_INT(acpimodel_set_value(node, "_ADR", drv_acpi_object_integer_new(PCI_ADR)), 0);
	node = acpimodel_add_path("\\_SB_.HDAS.SNDW", DRV_ACPI_TYPE_DEVICE);
	CHECK(node != NULL);
	CHECK_EQ_INT(acpimodel_set_value(node, "_ADR", drv_acpi_object_integer_new(0x40000000U)), 0);
	CHECK_EQ_INT(acpimodel_set_value(node, "_DSD", acpimodel_parse_object(
		"Package [4] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [1] { "
		"Package [2] { String \"mipi-sdw-manager-list\", Integer 0x1 } }, "
		"Buffer [16] E6 E3 B8 DB 86 58 A6 4B 87 95 13 19 F5 2A 96 6B, Package [1] { "
		"Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNK0\" } } }")), 0);
	CHECK_EQ_INT(acpimodel_set_value(node, "LNK0", acpimodel_parse_object(
		"Package [2] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, Package [1] { "
		"Package [2] { String \"intel-sdw-ip-clock\", Integer 0x777 } } }")), 0);
	for (index = 0; index < 10U; index++) {
		sprintf(path, "\\_SB_.HDAS.SNDW.SW%02u", index);
		node = acpimodel_add_path(path, DRV_ACPI_TYPE_DEVICE);
		CHECK(node != NULL);
		CHECK_EQ_INT(acpimodel_set_value(node, "_ADR",
						 drv_acpi_object_integer_new(0x3001FA424300ULL + index)), 0);
	}
	fake_log_clear();
	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, &config), 0);

	/* Eight are kept, the lowest addresses; the two highest are reported. */
	CHECK_EQ_U32(config.links[0].peripheral_count, 8);
	CHECK_EQ_U64(config.links[0].peripheral[0].adr, 0x3001FA424300ULL);
	CHECK_EQ_U64(config.links[0].peripheral[7].adr, 0x3001FA424307ULL);
	CHECK_EQ_U32(fake_log_count("ace: 2 SoundWire peripherals beyond 8 per link were ignored\n"), 1);
	CHECK_EQ_U32(fake_log_count("ace:"), 1);
}

static const struct {
	const char *name;
	void (*run)(void);
} cases[] = {
	{ "x9", test_x9 },
	{ "l0 amps l23", test_l0_amps_l23 },
	{ "unknown only", test_unknown_only },
	{ "second unknown", test_second_unknown },
	{ "pool full", test_pool_full },
	{ "unreadable", test_unreadable },
	{ "empty links", test_empty_links },
	{ "peripherals full", test_peripherals_full }
};

int
main(void)
{
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		acpimodel_reset();
		cases[index].run();
		acpimodel_reset();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-acpi-multi: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}
