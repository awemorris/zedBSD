/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the _DSD reader and of the ACPI property reader.
 *
 * The expected values are the ones the platform firmware lists for the
 * machine (the fixture of acpimodel-x9.h), written down here by hand: the
 * manager lists links 0xF, the IP clock of every link is 0x249F000, the
 * peripheral's address is 0x3001FA424301, and so on.  The error cases are
 * built from small texts so that each one breaks exactly one rule.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ace-acpi.h"
#include "ace-dsd.h"
#include "ace-internal.h"

#include "acpimodel.h"
#include "check.h"
#include "fake-kern.h"

/* The Device Properties UUID and the Hierarchical Data Extension UUID, as the buffers carry them. */
#define UUID_PROPS "Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01"
#define UUID_CHILDREN "Buffer [16] E6 E3 B8 DB 86 58 A6 4B 87 95 13 19 F5 2A 96 6B"

/* The PCI address of the audio controller of the machine. */
#define PCI_ADR 0x001F0003U

/* The SoundWire manager's path in the machine's namespace. */
#define MANAGER_PATH "\\_SB_.PC00.HDAS.IDA_.SNDW"

/* The object a text test parsed, released by dsd_done(). */
static struct drv_acpi_object *held;

/*
 * Parses the text into an object and the object into the two tables.
 */
static int
dsd_from_text(
	const char *text,
	struct ace_dsd *out)
{
	held = acpimodel_parse_object(text);
	CHECK(held != NULL);
	return ace_dsd_parse(held, out);
}

/*
 * Releases the object of the last text.
 */
static void
dsd_done(void)
{
	drv_acpi_object_release(held);
	held = NULL;
}

/*
 * Looks a node up by its path.
 */
static struct drv_acpi_node *
node_at(
	const char *path)
{
	struct drv_acpi_node *node;
	int error;

	node = NULL;
	error = drv_acpi_lookup(NULL, path, &node);
	CHECK_EQ_INT(error, 0);
	return node;
}

/*
 * Replaces an object of the fixture with the object of a text.
 */
static void
replace(
	const char *path,
	const char *name,
	const char *text)
{
	struct drv_acpi_object *object;

	object = acpimodel_parse_object(text);
	CHECK(object != NULL);
	CHECK_EQ_INT(acpimodel_replace_value(node_at(path), name, object), 0);
}

/*
 * Replaces an object of the fixture with the object of two texts joined; for
 * a text longer than a C90 compiler is required to take as one literal.
 */
static void
replace2(
	const char *path,
	const char *name,
	const char *first,
	const char *second)
{
	char text[1200];

	CHECK(strlen(first) + strlen(second) < sizeof(text));
	strcpy(text, first);
	strcat(text, second);
	replace(path, name, text);
}

/*
 * Reads the machine's namespace with the right controller address.
 */
static int
read_machine(
	struct ace_acpi_config *config)
{
	return ace_acpi_read(PCI_ADR, config);
}

/*
 * Adds a small SoundWire manager at the path: its address, a list of links
 * and a package for link 0 with the given IP clock.  The manager's parent
 * is created as a device when it does not exist.
 */
static struct drv_acpi_node *
add_manager(
	const char *path,
	unsigned list,
	unsigned clock)
{
	struct drv_acpi_node *node;
	char text[400];

	node = acpimodel_add_path(path, DRV_ACPI_TYPE_DEVICE);
	CHECK(node != NULL);
	CHECK_EQ_INT(acpimodel_set_value(node, "_ADR", drv_acpi_object_integer_new(0x40000000U)), 0);
	sprintf(text, "Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-manager-list\", Integer 0x%x } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNK0\" } } }", list);
	CHECK_EQ_INT(acpimodel_set_value(node, "_DSD", acpimodel_parse_object(text)), 0);
	sprintf(text, "Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"intel-sdw-ip-clock\", Integer 0x%x } } }", clock);
	CHECK_EQ_INT(acpimodel_set_value(node, "LNK0", acpimodel_parse_object(text)), 0);
	return node;
}

/* A property table with two integers, an array, and a child name, behind both UUIDs. */
#define BASIC_TEXT \
	"Package [4] { " UUID_PROPS ", Package [3] { " \
	"Package [2] { String \"alpha\", Integer 0x10 }, " \
	"Package [2] { String \"beta\", Package [3] { Integer 0x1, Integer 0x20, Integer 0x300 } }, " \
	"Package [2] { String \"gamma\", String \"text\" } }, " \
	UUID_CHILDREN ", Package [2] { " \
	"Package [2] { String \"kid\", String \"KID0\" }, " \
	"Package [2] { String \"num\", Integer 0x5 } } }"

static void
test_basic(void)
{
	struct ace_dsd dsd;
	uint64_t value;
	uint64_t values[2];
	unsigned count;
	const char *child;

	/* The two tables are read; nothing was ignored. */
	CHECK_EQ_INT(dsd_from_text(BASIC_TEXT, &dsd), 0);
	CHECK_EQ_U32(dsd.ignored, 0);

	/* An integer property gives its value. */
	value = 0xdeadU;
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "alpha", &value), 0);
	CHECK_EQ_U64(value, 0x10);

	/* An absent name is ENOENT and leaves the value alone. */
	value = 0xdeadU;
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "delta", &value), ENOENT);
	CHECK_EQ_U64(value, 0xdead);

	/* A name that is a prefix of a property's name, or longer than it, is not that property. */
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "alph", &value), ENOENT);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "alphas", &value), ENOENT);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "", &value), ENOENT);

	/* An array or a string is not an integer. */
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "beta", &value), EINVAL);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "gamma", &value), EINVAL);
	CHECK_EQ_U64(value, 0xdead);

	/* An array gives its elements and its length. */
	memset(values, 0, sizeof(values));
	count = 0;
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "beta", values, 2, &count), 0);
	CHECK_EQ_U32(count, 3);
	CHECK_EQ_U64(values[0], 0x1);
	CHECK_EQ_U64(values[1], 0x20);

	/* A destination of zero entries still gets the length. */
	count = 0;
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "beta", NULL, 0, &count), 0);
	CHECK_EQ_U32(count, 3);

	/* A scalar is not an array, a missing name is ENOENT. */
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "alpha", values, 2, &count), EINVAL);
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "gamma", values, 2, &count), EINVAL);
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "delta", values, 2, &count), ENOENT);

	/* A child's name comes from the second table only. */
	child = NULL;
	CHECK_EQ_INT(ace_dsd_child_name(&dsd, "kid", &child), 0);
	CHECK(child != NULL && strcmp(child, "KID0") == 0);
	CHECK_EQ_INT(ace_dsd_child_name(&dsd, "alpha", &child), ENOENT);
	CHECK_EQ_INT(ace_dsd_child_name(&dsd, "num", &child), EINVAL);

	/* A property is not found in the child table, and a child is not found among the properties. */
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "kid", &value), ENOENT);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "num", &value), ENOENT);

	dsd_done();
}

static void
test_arguments(void)
{
	struct ace_dsd dsd;
	uint64_t value;
	uint64_t values[1];
	unsigned count;
	const char *child;

	CHECK_EQ_INT(dsd_from_text(BASIC_TEXT, &dsd), 0);

	/* Missing arguments are EINVAL, not a crash. */
	CHECK_EQ_INT(ace_dsd_parse(held, NULL), EINVAL);
	CHECK_EQ_INT(ace_dsd_parse(NULL, &dsd), EINVAL);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, NULL, &value), EINVAL);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "alpha", NULL), EINVAL);
	CHECK_EQ_INT(ace_dsd_integer(NULL, "alpha", &value), EINVAL);
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "beta", values, 1, NULL), EINVAL);
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "beta", NULL, 1, &count), EINVAL);
	CHECK_EQ_INT(ace_dsd_child_name(&dsd, "kid", NULL), EINVAL);
	CHECK_EQ_INT(ace_dsd_child_name(&dsd, NULL, &child), EINVAL);

	dsd_done();
}

static void
test_unknown_and_repeated(void)
{
	struct ace_dsd dsd;
	uint64_t value;

	/* A table of an unknown UUID is skipped and counted, whatever it holds. */
	CHECK_EQ_INT(dsd_from_text(
	    "Package [6] { Buffer [16] 00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F, "
	    "Integer 0x1, "
	    UUID_PROPS ", Package [1] { Package [2] { String \"alpha\", Integer 0x7 } }, "
	    "Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 02, "
	    "Package [1] { Package [2] { String \"alpha\", Integer 0x9 } } }", &dsd), 0);
	CHECK_EQ_U32(dsd.ignored, 2);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "alpha", &value), 0);
	CHECK_EQ_U64(value, 0x7);
	dsd_done();

	/* The first of two properties of one name wins. */
	CHECK_EQ_INT(dsd_from_text(
	    "Package [2] { " UUID_PROPS ", Package [3] { "
	    "Package [2] { String \"alpha\", Integer 0x1 }, "
	    "Package [2] { String \"alpha\", Integer 0x2 }, "
	    "Package [2] { String \"beta\", Integer 0x3 } } }", &dsd), 0);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "alpha", &value), 0);
	CHECK_EQ_U64(value, 0x1);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "beta", &value), 0);
	CHECK_EQ_U64(value, 0x3);
	dsd_done();

	/* A second table of the same UUID is skipped and counted. */
	CHECK_EQ_INT(dsd_from_text(
	    "Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"alpha\", Integer 0x1 } }, "
	    UUID_PROPS ", Package [1] { Package [2] { String \"beta\", Integer 0x2 } } }", &dsd), 0);
	CHECK_EQ_U32(dsd.ignored, 1);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "alpha", &value), 0);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "beta", &value), ENOENT);
	dsd_done();

	/* An empty package has no tables and no properties. */
	CHECK_EQ_INT(dsd_from_text("Package [0] { }", &dsd), 0);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "alpha", &value), ENOENT);
	dsd_done();

	/* A table of known UUID with no property is an empty table. */
	CHECK_EQ_INT(dsd_from_text("Package [2] { " UUID_PROPS ", Package [0] { } }", &dsd), 0);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "alpha", &value), ENOENT);
	dsd_done();
}

/*
 * Parses a text that must be refused and checks that nothing is left in
 * the result.
 */
static void
expect_parse_error(
	const char *text)
{
	struct ace_dsd dsd;

	memset(&dsd, 0xff, sizeof(dsd));
	CHECK_EQ_INT(dsd_from_text(text, &dsd), EINVAL);
	CHECK(dsd.properties == NULL);
	CHECK(dsd.children == NULL);
	CHECK_EQ_U32(dsd.ignored, 0);
	dsd_done();
}

static void
test_parse_errors(void)
{
	struct ace_dsd dsd;
	struct drv_acpi_object *package;

	/* An object that is not a package. */
	held = acpimodel_parse_object("Integer 0x5");
	CHECK_EQ_INT(ace_dsd_parse(held, &dsd), EINVAL);
	dsd_done();

	/* An odd number of elements. */
	expect_parse_error("Package [3] { " UUID_PROPS ", Package [0] { }, Integer 0x1 }");

	/* A UUID that is not a buffer, and one that is too short or too long. */
	expect_parse_error("Package [2] { Integer 0x1, Package [0] { } }");
	expect_parse_error("Package [2] { Buffer [15] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3, Package [0] { } }");
	expect_parse_error("Package [2] { Buffer [17] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01 00, Package [0] { } }");

	/* A table of a known UUID that is not a package. */
	expect_parse_error("Package [2] { " UUID_PROPS ", Integer 0x1 }");
	expect_parse_error("Package [2] { " UUID_CHILDREN ", String \"x\" }");

	/* An entry that is not a package of two. */
	expect_parse_error("Package [2] { " UUID_PROPS ", Package [1] { Integer 0x1 } }");
	expect_parse_error("Package [2] { " UUID_PROPS ", Package [1] { Package [3] { String \"a\", Integer 0x1, Integer 0x2 } } }");
	expect_parse_error("Package [2] { " UUID_PROPS ", Package [1] { Package [1] { String \"a\" } } }");

	/* An entry whose name is not a string. */
	expect_parse_error("Package [2] { " UUID_PROPS ", Package [1] { Package [2] { Integer 0x3, Integer 0x1 } } }");

	/* A bad entry in the second table is refused as well, and so is one after a good table. */
	expect_parse_error("Package [2] { " UUID_CHILDREN ", Package [1] { Package [2] { Integer 0x3, String \"A\" } } }");
	expect_parse_error("Package [4] { " UUID_PROPS ", Package [0] { }, " UUID_CHILDREN ", Package [1] { Integer 0x3 } }");

	/* A package with an element that was never set. */
	package = drv_acpi_object_package_new(2);
	CHECK(package != NULL);
	memset(&dsd, 0xff, sizeof(dsd));
	CHECK_EQ_INT(ace_dsd_parse(package, &dsd), EINVAL);
	CHECK(dsd.properties == NULL);
	drv_acpi_object_release(package);
}

static void
test_array_errors(void)
{
	struct ace_dsd dsd;
	uint64_t values[3];
	unsigned count;

	CHECK_EQ_INT(dsd_from_text(
	    "Package [2] { " UUID_PROPS ", Package [2] { "
	    "Package [2] { String \"mixed\", Package [3] { Integer 0x1, String \"two\", Integer 0x3 } }, "
	    "Package [2] { String \"empty\", Package [0] { } } } }", &dsd), 0);

	/* An array with a non-integer element is refused before anything is stored. */
	memset(values, 0x5a, sizeof(values));
	count = 77;
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "mixed", values, 3, &count), EINVAL);
	CHECK_EQ_U32(count, 77);
	CHECK_EQ_U64(values[0], 0x5a5a5a5a5a5a5a5aULL);

	/* An empty array has length 0. */
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "empty", values, 3, &count), 0);
	CHECK_EQ_U32(count, 0);
	dsd_done();
}

/*
 * The properties of the machine's own objects, read through the reader.
 */
static void
test_machine_objects(void)
{
	struct drv_acpi_object *object;
	struct ace_dsd dsd;
	uint64_t value;
	uint64_t values[16];
	unsigned count;
	const char *child;
	struct drv_acpi_node *node;

	acpimodel_load_x9();

	/* The manager: its list, its count and the names of the four links. */
	node = node_at(MANAGER_PATH);
	CHECK_EQ_INT(drv_acpi_evaluate(node, "_DSD", NULL, 0, &object), 0);
	CHECK_EQ_INT(ace_dsd_parse(object, &dsd), 0);
	CHECK_EQ_U32(dsd.ignored, 0);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "mipi-sdw-manager-list", &value), 0);
	CHECK_EQ_U64(value, 0xF);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "mipi-sdw-master-count", &value), 0);
	CHECK_EQ_U64(value, 0x4);
	CHECK_EQ_INT(ace_dsd_child_name(&dsd, "mipi-sdw-link-0-subproperties", &child), 0);
	CHECK(strcmp(child, "LNK0") == 0);
	CHECK_EQ_INT(ace_dsd_child_name(&dsd, "mipi-sdw-link-3-subproperties", &child), 0);
	CHECK(strcmp(child, "LNK3") == 0);
	CHECK_EQ_INT(ace_dsd_child_name(&dsd, "mipi-sdw-link-4-subproperties", &child), ENOENT);
	drv_acpi_object_release(object);

	/* The peripheral's function: a third table of another UUID is skipped, and the long lists are read. */
	node = node_at(MANAGER_PATH ".SWD6.AF01");
	CHECK_EQ_INT(drv_acpi_evaluate(node, "_DSD", NULL, 0, &object), 0);
	CHECK_EQ_INT(ace_dsd_parse(object, &dsd), 0);
	CHECK_EQ_U32(dsd.ignored, 1);
	count = 0;
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "mipi-sdca-entity-id-list", values, 16, &count), 0);
	CHECK_EQ_U32(count, 13);
	CHECK_EQ_U64(values[0], 0x8);
	CHECK_EQ_U64(values[12], 0x12);
	CHECK_EQ_INT(ace_dsd_integer_array(&dsd, "mipi-sdca-cluster-id-list", values, 16, &count), 0);
	CHECK_EQ_U32(count, 8);
	CHECK_EQ_U64(values[7], 0xF1);
	CHECK_EQ_INT(ace_dsd_integer(&dsd, "mipi-sdca-control-list", &value), 0);
	CHECK_EQ_U64(value, 0x3F000000101F2ULL);
	CHECK_EQ_INT(ace_dsd_child_name(&dsd, "mipi-sdca-function-expansion-subproperties", &child), 0);
	CHECK(strcmp(child, "EXT0") == 0);
	drv_acpi_object_release(object);

	acpimodel_reset();
	CHECK_EQ_U32(acpimodel_objects_live(), 0);
}

/*
 * The machine's namespace, read through the walk and the lookups.
 */
static void
test_read_machine(void)
{
	struct ace_acpi_config config;
	unsigned live;

	acpimodel_load_x9();
	live = acpimodel_objects_live();
	memset(&config, 0xff, sizeof(config));
	CHECK_EQ_INT(read_machine(&config), 0);

	/* The manager's links: four, with the list the firmware gives. */
	CHECK_EQ_U32(config.manager_list, 0xF);
	CHECK_EQ_U32(config.master_count, 4);

	/* The quirk masks of links 1 to 3 are the firmware's 2, read for the log only. */
	CHECK_EQ_U32(config.other_quirk[0], 2);
	CHECK_EQ_U32(config.other_quirk[1], 2);
	CHECK_EQ_U32(config.other_quirk[2], 2);

	/* Link 0: the properties the firmware gives, and no others. */
	CHECK_EQ_U32(config.link0.present,
		     ACE_ACPI_LINK_HAS_IP_CLOCK | ACE_ACPI_LINK_HAS_QUIRKS |
		     ACE_ACPI_LINK_HAS_CLOCKS | ACE_ACPI_LINK_HAS_FRAME_RATE |
		     ACE_ACPI_LINK_HAS_ROWS | ACE_ACPI_LINK_HAS_DOAIS |
		     ACE_ACPI_LINK_HAS_DODS);
	CHECK_EQ_U32(config.link0.ip_clock_hz, 0x249F000);
	CHECK_EQ_U32(config.link0.quirk_mask, 0);
	CHECK_EQ_U32(config.link0.clock_count, 1);
	CHECK_EQ_U32(config.link0.clock_hz[0], 0x927C00);
	CHECK_EQ_U32(config.link0.clock_hz[1], 0);
	CHECK_EQ_U32(config.link0.frame_rate, 48000);
	CHECK_EQ_U32(config.link0.rows, 50);
	CHECK_EQ_U32(config.link0.doais, 3);
	CHECK_EQ_U32(config.link0.dods, 1);
	CHECK_EQ_U32(config.link0.clde, 0);
	CHECK_EQ_U32(config.link0.doaise, 0);

	/* The peripheral on link 0. */
	CHECK_EQ_U64(config.peripheral_adr, 0x3001FA424301ULL);
	CHECK_EQ_U32(config.paging_supported, 1);
	CHECK_EQ_U32(config.source_ports, 0x1E);
	CHECK_EQ_U32(config.sink_ports, 0x60);

	/* The two sidecar amplifiers of the smart-amplifier function. */
	CHECK_EQ_U32(config.sidecar_count, 2);
	CHECK_EQ_U32(config.sidecar_type[0], 0x3556);
	CHECK_EQ_U32(config.sidecar_type[1], 0x3556);
	CHECK_EQ_U32(config.sidecar_spi_mask[0], 0x100);
	CHECK_EQ_U32(config.sidecar_spi_mask[1], 0x80000000U);
	CHECK_EQ_U32(config.sidecar_cal_valid[0], 1);
	CHECK_EQ_U32(config.sidecar_cal_valid[1], 1);
	CHECK_EQ_U32(config.sidecar_cal_index[0], 0);
	CHECK_EQ_U32(config.sidecar_cal_index[1], 1);
	CHECK_EQ_U32(config.sidecar_type[2], 0);
	CHECK_EQ_U32(config.spk_id_valid, 1);
	CHECK_EQ_U32(config.spk_id, 0);

	/* One walk for the manager, one for the peripheral, one for the function; nothing was kept. */
	CHECK_EQ_U32(acpimodel_walks(), 3);
	CHECK_EQ_U32(acpimodel_objects_live(), live);
	CHECK_EQ_U32(fake_log_count("ace:"), 0);

	/* A missing destination is refused. */
	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, NULL), EINVAL);

	acpimodel_reset();
	CHECK_EQ_U32(acpimodel_objects_live(), 0);
}

static void
test_manager_choice(void)
{
	struct ace_acpi_config config;
	struct drv_acpi_node *controller;
	unsigned index;
	unsigned decoys;
	unsigned decoy;
	char path[64];

	/* Another controller's address finds no manager. */
	acpimodel_load_x9();
	CHECK_EQ_INT(ace_acpi_read(0x001F0004U, &config), ENODEV);

	/* A device of the manager's name with another address is not the manager. */
	replace(MANAGER_PATH, "_ADR", "Integer 0x40000001");
	CHECK_EQ_INT(read_machine(&config), ENODEV);
	replace(MANAGER_PATH, "_ADR", "Integer 0x50000000");
	CHECK_EQ_INT(read_machine(&config), ENODEV);
	replace(MANAGER_PATH, "_ADR", "Integer 0x40000000");
	CHECK_EQ_INT(read_machine(&config), 0);

	/* A controller whose address is not the PCI function's is not its ancestor. */
	replace("\\_SB_.PC00.HDAS", "_ADR", "Integer 0x001F0004");
	CHECK_EQ_INT(read_machine(&config), ENODEV);
	CHECK_EQ_INT(ace_acpi_read(0x001F0004U, &config), 0);
	CHECK_EQ_U32(config.manager_list, 0xF);
	replace("\\_SB_.PC00.HDAS", "_ADR", "Integer 0x001F0003");

	/* A parent whose address cannot be read is passed over, and the grandparent decides. */
	replace("\\_SB_.PC00.HDAS.IDA_", "_ADR", "String \"none\"");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.manager_list, 0xF);

	/* A manager that is a direct child of the controller is found. */
	acpimodel_reset();
	controller = acpimodel_add_path("\\_SB_.HDAS", DRV_ACPI_TYPE_DEVICE);
	CHECK_EQ_INT(acpimodel_set_value(controller, "_ADR", drv_acpi_object_integer_new(PCI_ADR)), 0);
	add_manager("\\_SB_.HDAS.SNDW", 0x1, 0x777);
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.manager_list, 0x1);
	CHECK_EQ_U32(config.link0.ip_clock_hz, 0x777);

	/* A manager three levels below the controller is too far away. */
	acpimodel_reset();
	controller = acpimodel_add_path("\\_SB_.HDAS", DRV_ACPI_TYPE_DEVICE);
	CHECK_EQ_INT(acpimodel_set_value(controller, "_ADR", drv_acpi_object_integer_new(PCI_ADR)), 0);
	add_manager("\\_SB_.HDAS.AAAA.BBBB.SNDW", 0x1, 0x777);
	CHECK_EQ_INT(read_machine(&config), ENODEV);

	/* No SNDW at all. */
	acpimodel_reset();
	CHECK_EQ_INT(read_machine(&config), ENODEV);

	/* Two managers under the controller: the first in the namespace is used, and the second is reported. */
	acpimodel_load_x9();
	add_manager("\\_SB_.PC00.HDAS.SNDW", 0x1, 0x777);
	fake_log_clear();
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.manager_list, 0xF);
	CHECK_EQ_U32(config.link0.ip_clock_hz, 0x249F000);
	CHECK_EQ_U32(fake_log_count("more than one SoundWire manager"), 1);

	/*
	 * The walk keeps eight candidates.  A manager that is the eighth of
	 * eight is found; one that is the ninth is not.
	 */
	for (index = 0; index < 2U; index++) {
		decoys = index == 0 ? 7U : 8U;
		acpimodel_reset();
		for (decoy = 0; decoy < decoys; decoy++) {
			strcpy(path, "\\_SB_.D000.SNDW");
			path[8] = (char)('0' + decoy);
			CHECK(acpimodel_add_path(path, DRV_ACPI_TYPE_DEVICE) != NULL);
		}
		controller = acpimodel_add_path("\\_SB_.HDAS", DRV_ACPI_TYPE_DEVICE);
		CHECK_EQ_INT(acpimodel_set_value(controller, "_ADR", drv_acpi_object_integer_new(PCI_ADR)), 0);
		add_manager("\\_SB_.HDAS.SNDW", 0x1, 0x1000);
		fake_log_clear();
		if (index == 0) {
			CHECK_EQ_INT(read_machine(&config), 0);
			CHECK_EQ_U32(config.link0.ip_clock_hz, 0x1000);
			CHECK_EQ_U32(fake_log_count("more were ignored"), 0);
		} else {
			CHECK_EQ_INT(read_machine(&config), ENODEV);
			CHECK_EQ_U32(fake_log_count("kept 8 devices, 1 more were ignored"), 1);
		}
	}
	acpimodel_reset();
	CHECK_EQ_U32(acpimodel_objects_live(), 0);
}

/* The manager that appears under another path while the first search is going on. */
static void
move_manager(
	void *argument)
{
	(void)argument;
	acpimodel_remove_node(node_at(MANAGER_PATH));
	add_manager("\\_SB_.PC00.HDAS.SNDW", 0x3, 0x2000);
}

/* The manager that goes away while the first search is going on. */
static void
drop_manager(
	void *argument)
{
	(void)argument;
	acpimodel_remove_node(node_at(MANAGER_PATH));
}

static void
test_vanished(void)
{
	struct ace_acpi_config config;

	/* A manager that moved after the walk is found by the second search, which is the last. */
	acpimodel_load_x9();
	acpimodel_after_walk(move_manager, NULL);
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.manager_list, 0x3);
	CHECK_EQ_U32(config.master_count, 2);

	/* Links without a description of their own have no known quirk mask. */
	CHECK_EQ_U32(config.other_quirk[0], ACE_ACPI_QUIRK_UNKNOWN);
	CHECK_EQ_U32(config.other_quirk[1], ACE_ACPI_QUIRK_UNKNOWN);
	CHECK_EQ_U32(config.other_quirk[2], ACE_ACPI_QUIRK_UNKNOWN);
	CHECK_EQ_U32(config.link0.ip_clock_hz, 0x2000);
	CHECK_EQ_U32(acpimodel_walks(), 2 + 1);
	CHECK_EQ_U64(config.peripheral_adr, 0);
	acpimodel_reset();

	/* A manager that is gone for good is searched for twice, and no more. */
	acpimodel_load_x9();
	acpimodel_after_walk(drop_manager, NULL);
	CHECK_EQ_INT(read_machine(&config), ENODEV);
	CHECK_EQ_U32(acpimodel_walks(), 2);
	acpimodel_reset();
	CHECK_EQ_U32(acpimodel_objects_live(), 0);
}

static void
test_manager_properties(void)
{
	struct ace_acpi_config config;
	struct drv_acpi_node *controller;

	/* Only a count: the links are the lowest ones. */
	acpimodel_load_x9();
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-master-count\", Integer 0x2 } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNK0\" } } }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.manager_list, 0x3);
	CHECK_EQ_U32(config.master_count, 2);

	/* Only a list: the count is the number of its bits. */
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-manager-list\", Integer 0x5 } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNK0\" } } }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.manager_list, 0x5);
	CHECK_EQ_U32(config.master_count, 2);

	/* Neither, a count of zero or too large, a list of too many links, and a wrong type. */
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"other\", Integer 0x5 } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNK0\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-master-count\", Integer 0x0 } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNK0\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-master-count\", Integer 0x5 } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNK0\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-manager-list\", Integer 0x1F } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNK0\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-manager-list\", String \"15\" } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNK0\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-manager-list\", Integer 0x100000001 } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNK0\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);

	/* A package with an odd number of elements. */
	replace(MANAGER_PATH, "_DSD", "Package [3] { " UUID_PROPS ", Package [0] { }, Integer 0x1 }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);

	/* A manager with no _DSD at all lists no links, and one whose _DSD is not a package is refused too. */
	acpimodel_reset();
	controller = acpimodel_add_path("\\_SB_.HDAS", DRV_ACPI_TYPE_DEVICE);
	CHECK_EQ_INT(acpimodel_set_value(controller, "_ADR", drv_acpi_object_integer_new(PCI_ADR)), 0);
	controller = acpimodel_add_path("\\_SB_.HDAS.SNDW", DRV_ACPI_TYPE_DEVICE);
	CHECK_EQ_INT(acpimodel_set_value(controller, "_ADR", drv_acpi_object_integer_new(0x40000000U)), 0);
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	CHECK_EQ_INT(acpimodel_set_value(controller, "_DSD", drv_acpi_object_integer_new(0)), 0);
	CHECK_EQ_INT(read_machine(&config), EINVAL);

	/* Without the child name of link 0, and with a name that has no object. */
	acpimodel_load_x9();
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-manager-list\", Integer 0xF } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-1-subproperties\", String \"LNK1\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-manager-list\", Integer 0xF } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", String \"LNKX\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "_DSD",
		"Package [4] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-manager-list\", Integer 0xF } }, "
		UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdw-link-0-subproperties\", Integer 0x1 } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);

	acpimodel_reset();
	CHECK_EQ_U32(acpimodel_objects_live(), 0);
}

static void
test_link_properties(void)
{
	struct ace_acpi_config config;

	/* A link with only one property has only that bit, and every other field is zero. */
	acpimodel_load_x9();
	replace(MANAGER_PATH, "LNK0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"intel-sdw-ip-clock\", Integer 0x123456 } } }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.link0.present, ACE_ACPI_LINK_HAS_IP_CLOCK);
	CHECK_EQ_U32(config.link0.ip_clock_hz, 0x123456);
	CHECK_EQ_U32(config.link0.clock_count, 0);
	CHECK_EQ_U32(config.link0.frame_rate, 0);
	CHECK_EQ_U32(config.link0.dods, 0);

	/* Every active-management property goes to its own field and bit. */
	replace2(MANAGER_PATH, "LNK0",
		 "Package [2] { " UUID_PROPS ", Package [9] { "
		 "Package [2] { String \"intel-sdw-clde\", Integer 0x1 }, "
		 "Package [2] { String \"intel-sdw-doaise2\", Integer 0x2 }, "
		 "Package [2] { String \"intel-sdw-dodse2\", Integer 0x3 }, "
		 "Package [2] { String \"intel-sdw-clds\", Integer 0x4 }, "
		 "Package [2] { String \"intel-sdw-clss\", Integer 0x5 }, ",
		 "Package [2] { String \"intel-sdw-doaise\", Integer 0x6 }, "
		 "Package [2] { String \"intel-sdw-doais\", Integer 0x7 }, "
		 "Package [2] { String \"intel-sdw-dodse\", Integer 0x8 }, "
		 "Package [2] { String \"intel-sdw-dods\", Integer 0xFFFF } } }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.link0.present,
		     ACE_ACPI_LINK_HAS_CLDE | ACE_ACPI_LINK_HAS_DOAISE2 |
		     ACE_ACPI_LINK_HAS_DODSE2 | ACE_ACPI_LINK_HAS_CLDS |
		     ACE_ACPI_LINK_HAS_CLSS | ACE_ACPI_LINK_HAS_DOAISE |
		     ACE_ACPI_LINK_HAS_DOAIS | ACE_ACPI_LINK_HAS_DODSE |
		     ACE_ACPI_LINK_HAS_DODS);
	CHECK_EQ_U32(config.link0.clde, 1);
	CHECK_EQ_U32(config.link0.doaise2, 2);
	CHECK_EQ_U32(config.link0.dodse2, 3);
	CHECK_EQ_U32(config.link0.clds, 4);
	CHECK_EQ_U32(config.link0.clss, 5);
	CHECK_EQ_U32(config.link0.doaise, 6);
	CHECK_EQ_U32(config.link0.doais, 7);
	CHECK_EQ_U32(config.link0.dodse, 8);
	CHECK_EQ_U32(config.link0.dods, 0xFFFF);

	/* A 16-bit property that does not fit 16 bits, a wrong type, and a 32-bit one that does not fit. */
	replace(MANAGER_PATH, "LNK0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"intel-sdw-doais\", Integer 0x10000 } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "LNK0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"intel-sdw-doais\", String \"3\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "LNK0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-default-frame-rate\", Integer 0x100000000 } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "LNK0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"intel-sdw-ip-clock\", Package [1] { Integer 0x1 } } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);

	/* The clock list is an array: a scalar is a type error, and a longer list is cut at four. */
	replace(MANAGER_PATH, "LNK0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-clock-frequencies-supported\", Integer 0x927C00 } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "LNK0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-clock-frequencies-supported\", "
		"Package [6] { Integer 0x1, Integer 0x2, Integer 0x3, Integer 0x4, Integer 0x5, Integer 0x6 } } } }");
	fake_log_clear();
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.link0.clock_count, 4);
	CHECK_EQ_U32(config.link0.clock_hz[0], 1);
	CHECK_EQ_U32(config.link0.clock_hz[3], 4);
	CHECK_EQ_U32(fake_log_count("link 0 lists 6 clock frequencies, 4 are kept"), 1);
	replace(MANAGER_PATH, "LNK0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-clock-frequencies-supported\", Package [1] { Integer 0x100000000 } } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH, "LNK0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-clock-frequencies-supported\", Package [0] { } } } }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.link0.present, 0);

	/* Other links' packages are not read: a bad LNK1 does not matter. */
	acpimodel_load_x9();
	replace(MANAGER_PATH, "LNK1", "Integer 0x1");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.link0.ip_clock_hz, 0x249F000);

	acpimodel_reset();
	CHECK_EQ_U32(acpimodel_objects_live(), 0);
}

static void
test_peripheral(void)
{
	struct ace_acpi_config config;
	struct drv_acpi_node *extra;

	/* A peripheral that is on another link is not the one of link 0. */
	acpimodel_load_x9();
	replace(MANAGER_PATH ".SWD6", "_ADR", "Integer 0x13001FA424301");
	fake_log_clear();
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U64(config.peripheral_adr, 0);
	CHECK_EQ_U32(config.paging_supported, 0);
	CHECK_EQ_U32(config.source_ports, 0);
	CHECK_EQ_U32(config.sink_ports, 0);
	CHECK_EQ_U32(config.sidecar_count, 0);
	CHECK_EQ_U32(fake_log_count("no SoundWire peripheral listed for link 0"), 1);

	/* It is the peripheral of link 1, which the platform disables but the list has. */
	CHECK_EQ_U32(config.links[0].peripheral_count, 0);
	CHECK_EQ_U32(config.links[1].peripheral_count, 1);
	CHECK_EQ_U64(config.links[1].peripheral[0].adr, 0x13001FA424301ULL);

	/* A second peripheral on link 0 is kept after the first, which stays the one the old fields describe. */
	acpimodel_load_x9();
	extra = acpimodel_add_path(MANAGER_PATH ".SWD7", DRV_ACPI_TYPE_DEVICE);
	CHECK(extra != NULL);
	CHECK_EQ_INT(acpimodel_set_value(extra, "_ADR", drv_acpi_object_integer_new(0x3001FA424302ULL)), 0);
	fake_log_clear();
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U64(config.peripheral_adr, 0x3001FA424301ULL);
	CHECK_EQ_U32(config.links[0].peripheral_count, 2);
	CHECK_EQ_U64(config.links[0].peripheral[0].adr, 0x3001FA424301ULL);
	CHECK_EQ_U64(config.links[0].peripheral[1].adr, 0x3001FA424302ULL);
	CHECK_EQ_U32(fake_log_count("more than one device matches"), 0);

	/* A peripheral's properties of the wrong type or size are refused. */
	acpimodel_load_x9();
	replace(MANAGER_PATH ".SWD6", "_DSD",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-source-port-list\", Integer 0x100000000 } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH ".SWD6", "_DSD",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-sink-port-list\", String \"x\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);

	/* A peripheral without the properties has zero ports and no paging, and still has its address. */
	replace(MANAGER_PATH ".SWD6", "_DSD", "Package [0] { }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U64(config.peripheral_adr, 0x3001FA424301ULL);
	CHECK_EQ_U32(config.paging_supported, 0);
	CHECK_EQ_U32(config.source_ports, 0);

	/* A paging flag of any non-zero value is 1. */
	replace(MANAGER_PATH ".SWD6", "_DSD",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"mipi-sdw-paging-supported\", Integer 0x2 } } }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.paging_supported, 1);

	acpimodel_reset();
	CHECK_EQ_U32(acpimodel_objects_live(), 0);
}

static void
test_sidecars(void)
{
	struct ace_acpi_config config;

	/* The function with address 1 is the one read, not the function with address 3 beside it. */
	acpimodel_load_x9();
	replace(MANAGER_PATH ".SWD6.AF03", "EXT0",
		"Package [2] { " UUID_PROPS ", Package [3] { "
		"Package [2] { String \"01fa-spk-id-val\", Integer 0x5 }, "
		"Package [2] { String \"01fa-sidecar-instances\", Integer 0x1 }, "
		"Package [2] { String \"01fa-sidecar-0-sidecar-type\", Integer 0x9999 } } }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.spk_id, 0);
	CHECK_EQ_U32(config.sidecar_count, 2);
	CHECK_EQ_U32(config.sidecar_type[0], 0x3556);

	/* Without a function of address 1 there are no sidecars. */
	replace(MANAGER_PATH ".SWD6.AF01", "_ADR", "Integer 0x2");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.sidecar_count, 0);
	CHECK_EQ_U32(config.spk_id_valid, 0);
	CHECK_EQ_U64(config.peripheral_adr, 0x3001FA424301ULL);

	/* A function with the address that names no extension, or an extension that does not exist. */
	acpimodel_load_x9();
	replace(MANAGER_PATH ".SWD6.AF01", "_DSD", "Package [0] { }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.sidecar_count, 0);
	replace(MANAGER_PATH ".SWD6.AF01", "_DSD",
		"Package [2] { " UUID_CHILDREN ", Package [1] { Package [2] { String \"mipi-sdca-function-expansion-subproperties\", String \"EXTX\" } } }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.sidecar_count, 0);

	/* More sidecars than the configuration holds, and a wrong type, are refused. */
	acpimodel_load_x9();
	replace(MANAGER_PATH ".SWD6.AF01", "EXT0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"01fa-sidecar-instances\", Integer 0x5 } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH ".SWD6.AF01", "EXT0",
		"Package [2] { " UUID_PROPS ", Package [1] { Package [2] { String \"01fa-sidecar-instances\", String \"2\" } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);
	replace(MANAGER_PATH ".SWD6.AF01", "EXT0",
		"Package [2] { " UUID_PROPS ", Package [2] { Package [2] { String \"01fa-sidecar-instances\", Integer 0x1 }, "
		"Package [2] { String \"01fa-sidecar-0-spi-ss-gpio-mask\", Integer 0x100000000 } } }");
	CHECK_EQ_INT(read_machine(&config), EINVAL);

	/* A sidecar without a calibration index says so, and a missing speaker identifier is not valid. */
	replace(MANAGER_PATH ".SWD6.AF01", "EXT0",
		"Package [2] { " UUID_PROPS ", Package [3] { "
		"Package [2] { String \"01fa-sidecar-instances\", Integer 0x2 }, "
		"Package [2] { String \"01fa-sidecar-0-cal-data-index\", Integer 0x7 }, "
		"Package [2] { String \"01fa-sidecar-1-sidecar-type\", Integer 0x3556 } } }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.sidecar_count, 2);
	CHECK_EQ_U32(config.sidecar_cal_valid[0], 1);
	CHECK_EQ_U32(config.sidecar_cal_index[0], 7);
	CHECK_EQ_U32(config.sidecar_cal_valid[1], 0);
	CHECK_EQ_U32(config.sidecar_cal_index[1], 0);
	CHECK_EQ_U32(config.sidecar_type[0], 0);
	CHECK_EQ_U32(config.sidecar_type[1], 0x3556);
	CHECK_EQ_U32(config.spk_id_valid, 0);

	/* No sidecar count is no sidecar. */
	replace(MANAGER_PATH ".SWD6.AF01", "EXT0", "Package [0] { }");
	CHECK_EQ_INT(read_machine(&config), 0);
	CHECK_EQ_U32(config.sidecar_count, 0);

	acpimodel_reset();
	CHECK_EQ_U32(acpimodel_objects_live(), 0);
}

static const struct {
	const char *name;
	void (*run)(void);
} cases[] = {
	{ "basic", test_basic },
	{ "arguments", test_arguments },
	{ "unknown and repeated", test_unknown_and_repeated },
	{ "parse errors", test_parse_errors },
	{ "array errors", test_array_errors },
	{ "machine objects", test_machine_objects },
	{ "read machine", test_read_machine },
	{ "manager choice", test_manager_choice },
	{ "vanished", test_vanished },
	{ "manager properties", test_manager_properties },
	{ "link properties", test_link_properties },
	{ "peripheral", test_peripheral },
	{ "sidecars", test_sidecars }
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
			fprintf(stderr, "t-dsd: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}
