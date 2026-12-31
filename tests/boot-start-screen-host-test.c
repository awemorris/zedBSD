/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the rows of the loader's first screen, of the reading of the
 * SMBIOS tables that fill them and of what the UEFI loader asks of the
 * firmware for them.
 *
 * The expected rows and facts are written out here from the form of the
 * screen and of the tables, not taken from the code under test.  A table is
 * handed to the reader in a piece of the heap of exactly its length, so a
 * read outside it is caught.
 */

#define _GNU_SOURCE

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "bootloader/common/smbios.h"
#include "bootloader/common/start-screen.h"
#include "bootloader/uefi/machine-facts.h"

/* The room of a table being made. */
#define TABLE_SIZE	2048U

/* The most fake network interfaces. */
#define INTERFACES	8U

/* A table being made, structure after structure. */
struct table {
	uint8_t bytes[TABLE_SIZE];
	uint32_t length;
};

/* One fake network interface: whether the firmware gives its protocol. */
struct fake_interface {
	int given;
	EFI_SIMPLE_NETWORK_PROTOCOL protocol;
	EFI_SIMPLE_NETWORK_MODE mode;
};

/* The fake firmware's interfaces and what was asked of it. */
static struct fake_interface interfaces[INTERFACES];
static unsigned interface_count;
static int locate_fails;
static unsigned pool_freed;
static EFI_HANDLE handle_list[INTERFACES];

/* The failures of the run and the checks made. */
static unsigned failures;
static unsigned checks;

/* The address of the fake network interface. */
static const uint8_t address[6] = { 0x00, 0x00, 0x5e, 0x00, 0x53, 0x1a };

static void check_text(const char *name, const char *got, const char *want);
static void check_number(const char *name, unsigned long long got, unsigned long long want);
static void check_screen(const char *name, const struct zbl_start_screen *screen, const char *const *want, unsigned count);
static void facts_full(struct zbl_start_facts *facts);
static void test_full_screen(void);
static void test_banner_lines(void);
static void test_narrow_screen(void);
static void test_notices(void);
static void test_boot_line(void);
static void test_evaluating(void);
static void test_cpu_shorten(void);
static uint8_t *table_add(struct table *table, unsigned type, unsigned size);
static void table_strings(struct table *table, const char *const *strings, unsigned count);
static void table_end(struct table *table);
static void table_system(struct table *table, const char *maker, const char *product, const char *version);
static void table_memory(struct table *table, unsigned size, unsigned value, uint32_t extended);
static void table_read(const struct table *table, uint32_t length, struct zbl_smbios_facts *facts);
static void set_sum(uint8_t *bytes, unsigned length, unsigned checksum);
static void entry_three(uint8_t *bytes, uint32_t size, uint64_t address);
static void entry_two(uint8_t *bytes, unsigned size, uint32_t address);
static void test_smbios_entry(void);
static void test_smbios_names(void);
static void test_smbios_broken(void);
static void test_smbios_memory(void);
static EFI_STATUS EFIAPI fake_locate(int search, const EFI_GUID *protocol, void *key, UINTN *count, EFI_HANDLE **handles);
static EFI_STATUS EFIAPI fake_handle_protocol(EFI_HANDLE handle, const EFI_GUID *protocol, void **interface);
static EFI_STATUS EFIAPI fake_free_pool(void *pool);
static void fake_interface_set(unsigned index, unsigned size, unsigned type, const uint8_t *permanent);
static void test_ethernet(void);
static void test_facts_read(void);

/* Runs the checks and reports PASS when all of them held. */
int
main(void)
{
	/* The rows of the whole screen, then each thing that changes them. */
	test_full_screen();
	test_banner_lines();
	test_narrow_screen();
	test_notices();
	test_boot_line();
	test_evaluating();
	test_cpu_shorten();

	/* The tables the machine's facts come from. */
	test_smbios_entry();
	test_smbios_names();
	test_smbios_broken();
	test_smbios_memory();

	/* What the loader asks the firmware for. */
	test_ethernet();
	test_facts_read();

	/* Reports what failed. */
	if (failures != 0U) {
		printf("%u of %u checks failed\nFAIL\n", failures, checks);
		return 1;
	}
	printf("%u checks\nPASS\n", checks);
	return 0;
}

/* Compares two texts. */
static void
check_text(
	const char *name,
	const char *got,
	const char *want)
{
	int differs;

	/* Counts the check and names a difference. */
	checks++;
	differs = strcmp(got, want);
	if (differs == 0)
		return;
	failures++;
	printf("%s: got \"%s\", want \"%s\"\n", name, got, want);
}

/* Compares two numbers. */
static void
check_number(
	const char *name,
	unsigned long long got,
	unsigned long long want)
{
	/* Counts the check and names a difference. */
	checks++;
	if (got == want)
		return;
	failures++;
	printf("%s: got %llu, want %llu\n", name, got, want);
}

/* Compares a screen's rows with the expected ones. */
static void
check_screen(
	const char *name,
	const struct zbl_start_screen *screen,
	const char *const *want,
	unsigned count)
{
	char row_name[128];
	unsigned row;

	/* The number of rows, then each of them. */
	check_number(name, screen->count, count);
	for (row = 0U; row < count && row < ZBL_START_ROWS; row++) {
		snprintf(row_name, sizeof(row_name), "%s row %u", name, row);
		check_text(row_name, screen->lines[row], want[row]);
	}
}

/* Fills the facts of a machine where everything was read. */
static void
facts_full(
	struct zbl_start_facts *facts)
{
	/* Every fact and no notice. */
	memset(facts, 0, sizeof(*facts));
	facts->maker = "Dell Inc.";
	facts->product = "Latitude 5330";
	facts->cpu = "12th Gen Intel Core i5-1245U";
	facts->version = "1.0.0";
	facts->memory_megabytes = 16384U;
	facts->ethernet = address;
	facts->device = "disk0:3";
	facts->file = "/boot/vmunix";
	facts->args = "login=graphical";
}

/* The screen of a machine where everything was read, and before the device is known. */
static void
test_full_screen(void)
{
	static const char *const want[] = {
		"",
		"",
		"        Dell Inc. Latitude 5330 (12th Gen Intel Core i5-1245U)",
		"        zedBSD Boot 1.0.0, 16384 MB memory installed.",
		"        Ethernet address 0:0:5e:0:53:1a.",
		"",
		"",
		"Boot device: disk0:3  File and args: /boot/vmunix login=graphical"
	};
	struct zbl_start_screen screen;
	struct zbl_start_facts facts;

	/* The whole screen at 80 columns. */
	facts_full(&facts);
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 80U);
	check_screen("full", &screen, want, 8U);

	/* A usual start names no file and no parameters. */
	facts.file = NULL;
	facts.args = NULL;
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 80U);
	check_number("usual count", screen.count, 8U);
	check_text("usual line", screen.lines[7], "Boot device: disk0:3  File and args:");

	/* Without a device only the banner and the empty rows are made. */
	facts.device = NULL;
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 80U);
	check_screen("no device", &screen, want, 7U);
	check_text("no device row 7", screen.lines[7], "");
}

/* Each thing that can be missing from the banner. */
static void
test_banner_lines(void)
{
	static const char *const no_machine[] = {
		"",
		"",
		"        zedBSD Boot 1.0.0, 16384 MB memory installed.",
		"        Ethernet address 0:0:5e:0:53:1a.",
		"",
		"",
		"",
		"Boot device: disk0:3  File and args: /boot/vmunix login=graphical"
	};
	static const uint8_t other[6] = { 0xaa, 0x01, 0x10, 0x0f, 0xff, 0x00 };
	struct zbl_start_screen screen;
	struct zbl_start_facts facts;

	/* The machine's line with no processor, and with the processor alone. */
	facts_full(&facts);
	facts.cpu = "";
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("maker and product", screen.lines[2], "        Dell Inc. Latitude 5330");
	facts_full(&facts);
	facts.maker = NULL;
	facts.product = "";
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("processor only", screen.lines[2], "        12th Gen Intel Core i5-1245U");

	/* Only the maker or only the product. */
	facts_full(&facts);
	facts.product = NULL;
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("maker without product", screen.lines[2], "        Dell Inc. (12th Gen Intel Core i5-1245U)");
	facts_full(&facts);
	facts.maker = NULL;
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("product without maker", screen.lines[2], "        Latitude 5330 (12th Gen Intel Core i5-1245U)");

	/* A product that begins with the maker is not said twice. */
	facts_full(&facts);
	facts.maker = "HP";
	facts.product = "HP EliteBook";
	facts.cpu = NULL;
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("maker in product", screen.lines[2], "        HP EliteBook");
	facts.product = "HPE Server";
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("maker as a longer word", screen.lines[2], "        HP HPE Server");

	/* Nothing of the machine: the line is left out and the others move up. */
	facts_full(&facts);
	facts.maker = NULL;
	facts.product = NULL;
	facts.cpu = NULL;
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 80U);
	check_screen("no machine", &screen, no_machine, 8U);

	/* The memory, the version and both not known. */
	facts_full(&facts);
	facts.memory_megabytes = 0U;
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("no memory", screen.lines[3], "        zedBSD Boot 1.0.0");
	facts_full(&facts);
	facts.version = "";
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("no version", screen.lines[3], "        zedBSD Boot, 16384 MB memory installed.");
	facts.memory_megabytes = 0U;
	facts.version = NULL;
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("neither", screen.lines[3], "        zedBSD Boot");

	/* No interface: the line is left out and the device stays at its row. */
	facts_full(&facts);
	facts.ethernet = NULL;
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("no interface", screen.lines[4], "");
	check_text("no interface device", screen.lines[7], "Boot device: disk0:3  File and args: /boot/vmunix login=graphical");

	/* Each byte without a leading zero, in lower case. */
	facts_full(&facts);
	facts.ethernet = other;
	zbl_start_screen_make(&screen, &facts, 80U);
	check_text("address form", screen.lines[4], "        Ethernet address aa:1:10:f:ff:0.");
}

/* A screen of 53 columns: the banner is cut and the boot line wraps. */
static void
test_narrow_screen(void)
{
	static const char *const want[] = {
		"",
		"",
		"        Dell Inc. Latitude 5330 (12th Gen Intel Core ",
		"        zedBSD Boot 1.0.0, 16384 MB memory installed.",
		"        Ethernet address 0:0:5e:0:53:1a.",
		"",
		"",
		"Boot device: disk0:3  File and args: /boot/vmunix log",
		"in=graphical"
	};
	struct zbl_start_screen screen;
	struct zbl_start_facts facts;

	/* The whole screen at 53 columns. */
	facts_full(&facts);
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 53U);
	check_screen("narrow", &screen, want, 9U);

	/* A boot line that fills two rows exactly gets no dots. */
	facts.args = "aaaaaaaaaa=1 bbbbbbbbbb=2 cccccccccc=3 dddddddddd=456789";
	zbl_start_screen_make(&screen, &facts, 53U);
	check_text("two rows exactly first", screen.lines[7], "Boot device: disk0:3  File and args: /boot/vmunix aaa");
	check_text("two rows exactly second", screen.lines[8], "aaaaaaa=1 bbbbbbbbbb=2 cccccccccc=3 dddddddddd=456789");
	check_number("two rows exactly count", screen.count, 9U);

	/* One character more ends the second row with dots. */
	facts.args = "aaaaaaaaaa=1 bbbbbbbbbb=2 cccccccccc=3 dddddddddd=4567890";
	zbl_start_screen_make(&screen, &facts, 53U);
	check_text("too long second", screen.lines[8], "aaaaaaa=1 bbbbbbbbbb=2 cccccccccc=3 dddddddddd=456...");
}

/* One and two notices, each wrapped at spaces into at most two rows. */
static void
test_notices(void)
{
	static const char *const one[] = {
		"",
		"",
		"        Dell Inc. Latitude 5330 (12th Gen Intel Core i5-1245U)",
		"        zedBSD Boot 1.0.0, 16384 MB memory installed.",
		"        Ethernet address 0:0:5e:0:53:1a.",
		"",
		"",
		"zedonce.cfg could not be used.",
		"",
		"Boot device: disk0:3  File and args: /boot/vmunix login=graphical"
	};
	static const char *const two[] = {
		"",
		"",
		"        Dell Inc. Latitude 5330 (12th Gen Intel Core ",
		"        zedBSD Boot 1.0.0, 16384 MB memory installed.",
		"        Ethernet address 0:0:5e:0:53:1a.",
		"",
		"",
		"The settings file could not be used, so the settings",
		"saved before it are used now.",
		"zedonce.cfg could not be used, so the saved settings",
		"are used for this start.",
		"",
		"Boot device: disk0:3  File and args: /boot/vmunix log",
		"in=graphical aaaaaaaaaa=1 bbbbbbbbbb=2 cccccccccc=..."
	};
	struct zbl_start_screen screen;
	struct zbl_start_facts facts;

	/* One notice before the device. */
	facts_full(&facts);
	facts.notices[0] = "zedonce.cfg could not be used.";
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 80U);
	check_screen("one notice", &screen, one, 10U);

	/* The second notice alone takes the same place. */
	facts.notices[0] = NULL;
	facts.notices[1] = "zedonce.cfg could not be used.";
	zbl_start_screen_make(&screen, &facts, 80U);
	check_screen("second notice alone", &screen, one, 10U);

	/* The most rows: two notices of two rows and a boot line of two rows. */
	facts_full(&facts);
	facts.notices[0] = "The settings file could not be used, so the settings saved before it are used now.";
	facts.notices[1] = "zedonce.cfg could not be used, so the saved settings are used for this start.";
	facts.args = "rootpart=PARTUUID=0123 login=graphical boot0=1234-ABCD aaaaaaaaaa=1 bbbbbbbbbb=2 cccccccccc=3 dddddddddd=4 eeeeeeeeee=5";
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 53U);
	check_screen("most rows", &screen, two, 14U);

	/* The row added under the most rows still fits, and a full screen takes no more. */
	zbl_start_screen_add(&screen, "Evaluating: boot", 53U);
	check_number("added count", screen.count, 15U);
	check_text("added row", screen.lines[14], "Evaluating: boot");
	zbl_start_screen_add(&screen, "more", 53U);
	check_number("full count", screen.count, 15U);

	/* A line added is cut at the screen's columns, at most the 80 of the grid. */
	{
		static const unsigned widths[3] = { 53U, 80U, 100U };
		static const unsigned kept[3] = { 53U, 80U, 80U };
		char wide[121];
		unsigned index;

		memset(wide, 'w', 120U);
		wide[120] = '\0';
		for (index = 0U; index < 3U; index++) {
			facts_full(&facts);
			zbl_start_screen_make(&screen, &facts, widths[index]);
			zbl_start_screen_add(&screen, wide, widths[index]);
			check_number("added at a width", (unsigned long long)strlen(screen.lines[screen.count - 1U]), kept[index]);
		}
	}

	/* A notice longer than two rows is cut after the second. */
	facts_full(&facts);
	facts.notices[0] = "aaaa bbbb cccc dddd eeee ffff";
	zbl_start_screen_make(&screen, &facts, 10U);
	check_text("cut notice first", screen.lines[7], "aaaa bbbb");
	check_text("cut notice second", screen.lines[8], "cccc dddd");
	check_text("cut notice gap", screen.lines[9], "");

	/* A word longer than the row is broken at the columns. */
	facts.notices[0] = "abcdefghijklmnop qr";
	zbl_start_screen_make(&screen, &facts, 10U);
	check_text("long word first", screen.lines[7], "abcdefghij");
	check_text("long word second", screen.lines[8], "klmnop qr");
}

/* The words of what is started. */
static void
test_boot_line(void)
{
	char line[128];

	/* The loader's own words for the volumes are not shown. */
	zbl_start_boot_line(line, sizeof(line), "disk0:3", "/boot/vmunix",
			    "boot0=1234-ABCD login=graphical rootpart=PARTUUID=0123 rootpartition=1 boot01=2");
	check_text("volumes left out", line,
		   "Boot device: disk0:3  File and args: /boot/vmunix login=graphical rootpartition=1 boot01=2");

	/* A bare word of the same name is left out too, and spaces in a row make one. */
	zbl_start_boot_line(line, sizeof(line), "disk0:3", "/boot/vmunix", "  boot0   quiet  rootpart ");
	check_text("bare words", line, "Boot device: disk0:3  File and args: /boot/vmunix quiet");

	/* No words at all. */
	zbl_start_boot_line(line, sizeof(line), "disk0:3", "/boot/vmunix", NULL);
	check_text("no words", line, "Boot device: disk0:3  File and args: /boot/vmunix");

	/* Cut to the size given. */
	zbl_start_boot_line(line, 20U, "disk0:3", "/boot/vmunix", "quiet");
	check_text("cut to size", line, "Boot device: disk0:");
}

/*
 * The line said when the time runs out: the command line's boot that would
 * start the same, where a plain boot starts the usual settings.
 */
static void
test_evaluating(void)
{
	static const struct {
		const char *file;
		const char *args;
		const char *usual_file;
		const char *usual_args;
		const char *want;
		const char *name;
	} cases[] = {
		{ "boot/vmunix", "boot0=1234-ABCD login=graphical rootpart=PARTUUID=0123",
		  "boot/vmunix", "boot0=1234-ABCD login=graphical rootpart=PARTUUID=0123",
		  "Evaluating: boot", "usual start" },
		{ "vmunix", "", "vmunix", "", "Evaluating: boot", "no words" },
		{ "boot/vmunix", "login=console", "boot/vmunix", "login=graphical",
		  "Evaluating: boot console", "console login" },
		{ "boot/vmunix", "login=console", "boot/vmunix", "login=console",
		  "Evaluating: boot", "console login already usual" },
		{ "boot/vmunix.old", "login=graphical", "boot/vmunix", "login=graphical",
		  "Evaluating: boot vmunix.old", "kernel before" },
		{ "/boot/vmunix", "", "boot/vmunix", "", "Evaluating: boot", "a slash before the path" },
		{ "kernels/vmunix-1.2", "", "boot/vmunix", "", "Evaluating: boot /kernels/vmunix-1.2", "another directory" },
		{ "vmunix.old", "", "vmunix", "", "Evaluating: boot vmunix.old", "kernel on the loader's volume" },
		{ "boot/vmunix.old", "login=console kmsg=console", "boot/vmunix", "login=graphical",
		  "Evaluating: boot vmunix.old console kmsg=console", "the order of the command" },
		{ "boot/vmunix", "swap0=a login=graphical panic.action=halt kmsg=console",
		  "boot/vmunix", "swap0=a login=graphical kmsg=quiet logo=x",
		  "Evaluating: boot panic.action=halt kmsg=console", "parameters added" },
		{ "boot/vmunix", "swap0=ab", "boot/vmunix", "swap0=a", "Evaluating: boot swap0=ab", "a longer word" },
		{ "boot/vmunix", "boot0=9999 rootpart=x init=/bin/sh", "boot/vmunix", "boot0=1",
		  "Evaluating: boot init=/bin/sh", "volumes left to the start line" }
	};
	char line[128];
	unsigned index;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		zbl_start_evaluating_line(line, sizeof(line), cases[index].file, cases[index].args,
					  cases[index].usual_file, cases[index].usual_args);
		check_text(cases[index].name, line, cases[index].want);
	}

	/* Cut to the size given. */
	zbl_start_evaluating_line(line, 20U, "boot/vmunix.old", "", "boot/vmunix", "");
	check_text("evaluating cut to size", line, "Evaluating: boot vm");
}

/* The processor's name without marks of trade, clock and spaces in a row. */
static void
test_cpu_shorten(void)
{
	static const struct {
		const char *given;
		const char *want;
	} cases[] = {
		{ "12th Gen Intel(R) Core(TM) i5-1245U", "12th Gen Intel Core i5-1245U" },
		{ "Intel(R) Core(TM) i7-8550U CPU @ 1.80GHz", "Intel Core i7-8550U" },
		{ "Intel(r) Xeon(tm) CPU E5-2680 v4 @ 2.40GHz", "Intel Xeon CPU E5-2680 v4" },
		{ "  AMD Ryzen 7 5700X 8-Core Processor             ", "AMD Ryzen 7 5700X 8-Core Processor" },
		{ "VIA (c)  Nano(C)   CPU    @ 1.6GHz", "VIA Nano" },
		{ "", "" }
	};
	char name[64];
	unsigned index;

	/* Each name shortened in place. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(name, sizeof(name), "%s", cases[index].given);
		zbl_start_cpu_shorten(name);
		check_text(cases[index].given, name, cases[index].want);
	}
}

/* Adds the formatted part of a structure with its header; the fields are zero. */
static uint8_t *
table_add(
	struct table *table,
	unsigned type,
	unsigned size)
{
	uint8_t *structure;

	/* The type, the length and a handle. */
	structure = table->bytes + table->length;
	memset(structure, 0, size);
	structure[0] = (uint8_t)type;
	structure[1] = (uint8_t)size;
	structure[2] = 0x34U;
	table->length += size;
	return structure;
}

/* Adds a structure's strings and the zero that ends the set. */
static void
table_strings(
	struct table *table,
	const char *const *strings,
	unsigned count)
{
	unsigned index;
	size_t length;

	/* Each string with its own zero; a set of none still has two zeros. */
	for (index = 0U; index < count; index++) {
		length = strlen(strings[index]) + 1U;
		memcpy(table->bytes + table->length, strings[index], length);
		table->length += (uint32_t)length;
	}
	if (count == 0U)
		table->bytes[table->length++] = 0U;
	table->bytes[table->length++] = 0U;
}

/* Adds the structure that ends a table. */
static void
table_end(
	struct table *table)
{
	/* A header alone and no strings. */
	table_add(table, 127U, 4U);
	table_strings(table, NULL, 0U);
}

/* Adds a system structure naming its maker, product and version as strings 1 to 3. */
static void
table_system(
	struct table *table,
	const char *maker,
	const char *product,
	const char *version)
{
	const char *strings[3];
	uint8_t *structure;

	/* The numbers of the strings are the fields at 4, 5 and 6. */
	structure = table_add(table, 1U, 0x1bU);
	structure[4] = 1U;
	structure[5] = 2U;
	structure[6] = 3U;
	strings[0] = maker;
	strings[1] = product;
	strings[2] = version;
	table_strings(table, strings, 3U);
}

/* Adds a memory device of a structure length, a size field and an extended size. */
static void
table_memory(
	struct table *table,
	unsigned size,
	unsigned value,
	uint32_t extended)
{
	uint8_t *structure;

	/* The size at 12 and, where the structure is long enough, the extended one at 28. */
	structure = table_add(table, 17U, size);
	structure[0x0c] = (uint8_t)(value & 0xffU);
	structure[0x0d] = (uint8_t)(value >> 8);
	if (size >= 0x20U) {
		structure[0x1c] = (uint8_t)(extended & 0xffU);
		structure[0x1d] = (uint8_t)(extended >> 8);
		structure[0x1e] = (uint8_t)(extended >> 16);
		structure[0x1f] = (uint8_t)(extended >> 24);
	}
	table_strings(table, NULL, 0U);
}

/* Reads the first length bytes of a table from a piece of the heap of that length. */
static void
table_read(
	const struct table *table,
	uint32_t length,
	struct zbl_smbios_facts *facts)
{
	uint8_t *copy;

	/* The facts start full of something that must not stay. */
	memset(facts, 'x', sizeof(*facts));
	copy = malloc(length);
	if (copy == NULL) {
		printf("out of memory\nFAIL\n");
		exit(1);
	}
	memcpy(copy, table->bytes, length);
	zbl_smbios_read(copy, length, facts);
	free(copy);
}

/* Sets the checksum byte so that the first length bytes add up to zero. */
static void
set_sum(
	uint8_t *bytes,
	unsigned length,
	unsigned checksum)
{
	unsigned index;
	unsigned sum;

	/* The byte that makes the sum zero. */
	bytes[checksum] = 0U;
	sum = 0U;
	for (index = 0U; index < length; index++)
		sum += bytes[index];
	bytes[checksum] = (uint8_t)(0x100U - (sum & 0xffU));
}

/* Makes a 3.0 entry point of a table's size and address. */
static void
entry_three(
	uint8_t *bytes,
	uint32_t size,
	uint64_t address)
{
	unsigned index;

	/* "_SM3_", its length of 24, the size and the address. */
	memset(bytes, 0, 32U);
	memcpy(bytes, "_SM3_", 5U);
	bytes[6] = 24U;
	bytes[7] = 3U;
	for (index = 0U; index < 4U; index++)
		bytes[0x0c + index] = (uint8_t)(size >> (8U * index));
	for (index = 0U; index < 8U; index++)
		bytes[0x10 + index] = (uint8_t)(address >> (8U * index));
	set_sum(bytes, 24U, 5U);
}

/* Makes a 2.x entry point of a table's size and address. */
static void
entry_two(
	uint8_t *bytes,
	unsigned size,
	uint32_t address)
{
	unsigned index;

	/* "_SM_", its length of 31, "_DMI_", the size and the address. */
	memset(bytes, 0, 32U);
	memcpy(bytes, "_SM_", 4U);
	bytes[5] = 31U;
	bytes[6] = 2U;
	bytes[7] = 8U;
	memcpy(bytes + 0x10, "_DMI_", 5U);
	bytes[0x16] = (uint8_t)(size & 0xffU);
	bytes[0x17] = (uint8_t)(size >> 8);
	for (index = 0U; index < 4U; index++)
		bytes[0x18 + index] = (uint8_t)(address >> (8U * index));
	set_sum(bytes, 31U, 4U);
}

/* The two entry points and what makes one of them invalid. */
static void
test_smbios_entry(void)
{
	uint8_t *bytes;
	uint64_t address;
	uint32_t length;

	/* An entry of exactly the 32 bytes the reader may look at. */
	bytes = malloc(32U);
	if (bytes == NULL) {
		printf("out of memory\nFAIL\n");
		exit(1);
	}

	/* A 3.0 entry: the size and a 64-bit address. */
	entry_three(bytes, 0x1234U, 0x123456789aULL);
	address = 0U;
	length = 0U;
	check_number("3.0 valid", zbl_smbios_entry(bytes, &address, &length), 1);
	check_number("3.0 address", address, 0x123456789aULL);
	check_number("3.0 length", length, 0x1234U);
	bytes[0x20 - 1] = 0xffU;
	check_number("3.0 ignores bytes past its length", zbl_smbios_entry(bytes, &address, &length), 1);

	/* A wrong checksum, length, address or size. */
	entry_three(bytes, 0x1234U, 0x1000U);
	bytes[0x10] ^= 1U;
	check_number("3.0 checksum", zbl_smbios_entry(bytes, &address, &length), 0);
	entry_three(bytes, 0x1234U, 0x1000U);
	bytes[6] = 23U;
	set_sum(bytes, 23U, 5U);
	check_number("3.0 short entry", zbl_smbios_entry(bytes, &address, &length), 0);
	entry_three(bytes, 0x1234U, 0x1000U);
	bytes[6] = 33U;
	check_number("3.0 long entry", zbl_smbios_entry(bytes, &address, &length), 0);
	entry_three(bytes, 0x1234U, 0U);
	check_number("3.0 no address", zbl_smbios_entry(bytes, &address, &length), 0);
	entry_three(bytes, 0U, 0x1000U);
	check_number("3.0 no size", zbl_smbios_entry(bytes, &address, &length), 0);
	entry_three(bytes, 1024U * 1024U + 1U, 0x1000U);
	check_number("3.0 too large", zbl_smbios_entry(bytes, &address, &length), 0);
	entry_three(bytes, 1024U * 1024U, 0x1000U);
	check_number("3.0 largest", zbl_smbios_entry(bytes, &address, &length), 1);

	/* A 2.x entry: a 16-bit size and a 32-bit address. */
	entry_two(bytes, 0x0456U, 0x000f1000U);
	check_number("2.x valid", zbl_smbios_entry(bytes, &address, &length), 1);
	check_number("2.x address", address, 0x000f1000U);
	check_number("2.x length", length, 0x0456U);

	/* A wrong checksum, length, inner mark or address. */
	entry_two(bytes, 0x0456U, 0x000f1000U);
	bytes[0x18] ^= 1U;
	check_number("2.x checksum", zbl_smbios_entry(bytes, &address, &length), 0);
	entry_two(bytes, 0x0456U, 0x000f1000U);
	bytes[5] = 29U;
	set_sum(bytes, 29U, 4U);
	check_number("2.x short entry", zbl_smbios_entry(bytes, &address, &length), 0);
	entry_two(bytes, 0x0456U, 0x000f1000U);
	bytes[0x10] = 'X';
	set_sum(bytes, 31U, 4U);
	check_number("2.x no inner mark", zbl_smbios_entry(bytes, &address, &length), 0);
	entry_two(bytes, 0x0456U, 0U);
	check_number("2.x no address", zbl_smbios_entry(bytes, &address, &length), 0);

	/* Neither mark. */
	memset(bytes, 0, 32U);
	check_number("no mark", zbl_smbios_entry(bytes, &address, &length), 0);
	free(bytes);
}

/* The maker and the product, and the texts that are not taken. */
static void
test_smbios_names(void)
{
	static struct table table;
	struct zbl_smbios_facts facts;
	const char *strings[1];
	uint8_t *structure;

	/* A system and the memory of two devices. */
	table.length = 0U;
	table_system(&table, "Dell Inc.", "Latitude 5330", "1.0");
	table_memory(&table, 0x22U, 8192U, 0U);
	table_memory(&table, 0x22U, 8192U, 0U);
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_text("maker", facts.maker, "Dell Inc.");
	check_text("product", facts.product, "Latitude 5330");
	check_number("memory", facts.memory_megabytes, 16384U);

	/* The first system structure is the one read. */
	table.length = 0U;
	table_system(&table, "First", "One", "1");
	table_system(&table, "Second", "Two", "2");
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_text("first system maker", facts.maker, "First");
	check_text("first system product", facts.product, "One");

	/* Lenovo's version takes the product's place, in any case of its name. */
	table.length = 0U;
	table_system(&table, "LENOVO", "21KCCTO1WW", "ThinkPad X9-14 Gen 1");
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_text("lenovo", facts.product, "ThinkPad X9-14 Gen 1");
	table.length = 0U;
	table_system(&table, "Lenovo", "82XX", "None");
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_text("lenovo without version", facts.product, "82XX");

	/* Texts that were never filled in, in any case, and spaces and control bytes. */
	table.length = 0U;
	table_system(&table, "To Be Filled By O.E.M.", "default STRING", "o.e.m.");
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_text("filled maker", facts.maker, "");
	check_text("filled product", facts.product, "");
	table.length = 0U;
	table_system(&table, "  Dell\001Inc.\t ", "  System Product Name  ", "x");
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_text("cleaned maker", facts.maker, "Dell Inc.");
	check_text("cleaned filled product", facts.product, "");

	/* A text longer than the field is cut. */
	table.length = 0U;
	table_system(&table, "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz", "P", "1");
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_text("cut maker", facts.maker, "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstu");

	/* A number past the strings, the number 0 and a structure too short for a field. */
	table.length = 0U;
	structure = table_add(&table, 1U, 0x1bU);
	structure[4] = 5U;
	structure[5] = 0U;
	strings[0] = "Only";
	table_strings(&table, strings, 1U);
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_text("number past the set", facts.maker, "");
	check_text("number zero", facts.product, "");
	table.length = 0U;
	structure = table_add(&table, 1U, 5U);
	structure[4] = 1U;
	strings[0] = "Short";
	table_strings(&table, strings, 1U);
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_text("short structure maker", facts.maker, "Short");
	check_text("short structure product", facts.product, "");

	/* A set of no strings. */
	table.length = 0U;
	structure = table_add(&table, 1U, 0x1bU);
	structure[4] = 1U;
	table_strings(&table, NULL, 0U);
	table_memory(&table, 0x22U, 1024U, 0U);
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_text("no strings", facts.maker, "");
	check_number("after no strings", facts.memory_megabytes, 1024U);
}

/* Tables that stop in the middle. */
static void
test_smbios_broken(void)
{
	static struct table table;
	struct zbl_smbios_facts facts;
	uint32_t whole;
	uint32_t cut;
	uint8_t *structure;

	/* A length past what is left ends the walk after what was read. */
	table.length = 0U;
	table_memory(&table, 0x22U, 1024U, 0U);
	whole = table.length;
	table_memory(&table, 0x22U, 2048U, 0U);
	table.bytes[whole + 1U] = 0xf0U;
	table_read(&table, table.length, &facts);
	check_number("length past the table", facts.memory_megabytes, 1024U);

	/* A length less than the header's ends it too. */
	table.bytes[whole + 1U] = 3U;
	table_read(&table, table.length, &facts);
	check_number("length below the header", facts.memory_megabytes, 1024U);

	/* Cut at every place inside the second structure and its strings. */
	table.length = 0U;
	table_memory(&table, 0x22U, 1024U, 0U);
	whole = table.length;
	table_system(&table, "Maker", "Product", "1");
	for (cut = whole; cut < table.length; cut++) {
		table_read(&table, cut, &facts);
		check_number("cut memory", facts.memory_megabytes, 1024U);
		check_text("cut maker", facts.maker, "");
	}
	table_read(&table, table.length, &facts);
	check_text("whole maker", facts.maker, "Maker");

	/* Strings without the two zeros are not read. */
	table.length = 0U;
	structure = table_add(&table, 1U, 0x1bU);
	structure[4] = 1U;
	memcpy(table.bytes + table.length, "Endless", 7U);
	table.length += 7U;
	table_read(&table, table.length, &facts);
	check_text("no end of strings", facts.maker, "");

	/* Nothing after the last structure is read, and an empty table says nothing. */
	table.length = 0U;
	table_end(&table);
	table_system(&table, "Maker", "Product", "1");
	table_read(&table, table.length, &facts);
	check_text("after the end", facts.maker, "");
	table_read(&table, 1U, &facts);
	check_text("one byte", facts.maker, "");
	check_number("one byte memory", facts.memory_megabytes, 0U);
}

/* The forms a memory device's size takes. */
static void
test_smbios_memory(void)
{
	static struct table table;
	struct zbl_smbios_facts facts;

	/* Empty, unknown, extended (the top bit ignored), kilobytes and megabytes. */
	table.length = 0U;
	table_memory(&table, 0x22U, 0U, 0U);
	table_memory(&table, 0x22U, 0xffffU, 0U);
	table_memory(&table, 0x22U, 0x7fffU, 0x80008000U);
	table_memory(&table, 0x22U, 0x8000U | 2048U, 0U);
	table_memory(&table, 0x22U, 4096U, 0U);
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_number("five forms", facts.memory_megabytes, 32768U + 2U + 4096U);

	/* An extended size in a structure too short to hold it, and a structure too short for a size. */
	table.length = 0U;
	table_memory(&table, 0x1cU, 0x7fffU, 0U);
	table_memory(&table, 0x0cU, 0U, 0U);
	table_memory(&table, 0x22U, 512U, 0U);
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_number("short structures", facts.memory_megabytes, 512U);

	/* Kilobytes of several devices add up before they are made megabytes. */
	table.length = 0U;
	table_memory(&table, 0x22U, 0x8000U | 512U, 0U);
	table_memory(&table, 0x22U, 0x8000U | 512U, 0U);
	table_end(&table);
	table_read(&table, table.length, &facts);
	check_number("kilobytes summed", facts.memory_megabytes, 1U);
}

/* Lists the handles of the fake interfaces, or fails as a firmware without the protocol. */
static EFI_STATUS EFIAPI
fake_locate(
	int search,
	const EFI_GUID *protocol,
	void *key,
	UINTN *count,
	EFI_HANDLE **handles)
{
	unsigned index;

	/* Only the network protocol is asked for. */
	(void)search;
	(void)key;
	check_number("asked for the network protocol", protocol->Data1, 0xa19832b9U);
	if (locate_fails)
		return EFI_NOT_FOUND;
	for (index = 0U; index < interface_count; index++)
		handle_list[index] = (EFI_HANDLE)&interfaces[index];
	*count = interface_count;
	*handles = handle_list;
	return EFI_SUCCESS;
}

/* Gives a fake interface's protocol, where it has one. */
static EFI_STATUS EFIAPI
fake_handle_protocol(
	EFI_HANDLE handle,
	const EFI_GUID *protocol,
	void **interface)
{
	struct fake_interface *found;

	/* A handle that answers with an error has no protocol to give. */
	(void)protocol;
	found = (struct fake_interface *)handle;
	if (!found->given)
		return EFI_UNSUPPORTED;
	*interface = &found->protocol;
	return EFI_SUCCESS;
}

/* Counts the list of handles given back. */
static EFI_STATUS EFIAPI
fake_free_pool(
	void *pool)
{
	/* Only the list handed out is given back. */
	check_text("freed the list", pool == (void *)handle_list ? "list" : "other", "list");
	pool_freed++;
	return EFI_SUCCESS;
}

/* Makes a fake interface of an address size, a type and a permanent address. */
static void
fake_interface_set(
	unsigned index,
	unsigned size,
	unsigned type,
	const uint8_t *permanent)
{
	struct fake_interface *found;

	/* The protocol points at its mode. */
	found = &interfaces[index];
	memset(found, 0, sizeof(*found));
	found->given = 1;
	found->protocol.Mode = &found->mode;
	found->mode.HwAddressSize = size;
	found->mode.IfType = (uint8_t)type;
	memcpy(found->mode.PermanentAddress.Addr, permanent, 6U);
}

/* The first Ethernet interface with an address, and nothing from the others. */
static void
test_ethernet(void)
{
	static const uint8_t good[6] = { 0x00, 0x00, 0x5e, 0x00, 0x53, 0x1a };
	static const uint8_t later[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x09 };
	static const uint8_t zeros[6] = { 0 };
	static const uint8_t ones[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	struct zbl_uefi_machine_facts facts;
	EFI_BOOT_SERVICES boot;
	int same;

	/* A firmware with only the services the reading uses. */
	memset(&boot, 0, sizeof(boot));
	boot.LocateHandleBuffer = fake_locate;
	boot.HandleProtocol = fake_handle_protocol;
	boot.FreePool = fake_free_pool;

	/* No interface of the protocol at all. */
	memset(&facts, 0, sizeof(facts));
	facts.ethernet_known = 1;
	locate_fails = 1;
	pool_freed = 0U;
	zbl_uefi_facts_ethernet(&boot, &facts);
	check_number("no protocol", (unsigned long long)facts.ethernet_known, 0U);
	check_number("no protocol pool", pool_freed, 0U);

	/* The refused ones are passed over and the first good one is taken. */
	locate_fails = 0;
	fake_interface_set(0U, 6U, 1U, good);
	interfaces[0].given = 0;
	fake_interface_set(1U, 8U, 1U, good);
	fake_interface_set(2U, 6U, 6U, good);
	fake_interface_set(3U, 6U, 1U, zeros);
	fake_interface_set(4U, 6U, 1U, ones);
	fake_interface_set(5U, 6U, 1U, good);
	interfaces[5].protocol.Mode = NULL;
	fake_interface_set(6U, 6U, 1U, good);
	fake_interface_set(7U, 6U, 1U, later);
	interface_count = 8U;
	pool_freed = 0U;
	zbl_uefi_facts_ethernet(&boot, &facts);
	check_number("found", (unsigned long long)facts.ethernet_known, 1U);
	same = memcmp(facts.ethernet, good, 6U);
	check_number("address", (unsigned long long)(same == 0), 1U);
	check_number("found pool", pool_freed, 1U);

	/* Only refused ones: nothing is known. */
	interface_count = 5U;
	pool_freed = 0U;
	zbl_uefi_facts_ethernet(&boot, &facts);
	check_number("none usable", (unsigned long long)facts.ethernet_known, 0U);
	check_number("none usable pool", pool_freed, 1U);
}

/* The tables found among the configuration tables, 3.0 first, and the processor's name. */
static void
test_facts_read(void)
{
	static struct table table;
	static struct table older;
	static uint8_t entry_new[32];
	static uint8_t entry_old[32];
	struct zbl_uefi_machine_facts facts;
	EFI_CONFIGURATION_TABLE entries[3];
	EFI_SYSTEM_TABLE system;
	uint8_t *low;
	size_t length;
	const char *mark;

	/* A table for the newer entry, and one for the older one below 4 GiB. */
	table.length = 0U;
	table_system(&table, "Newer", "Entry", "1");
	table_end(&table);
	older.length = 0U;
	table_system(&older, "Older", "Entry", "1");
	table_memory(&older, 0x22U, 2048U, 0U);
	table_end(&older);
	low = mmap(NULL, TABLE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
	if (low == MAP_FAILED) {
		printf("no memory below 4 GiB\nFAIL\n");
		exit(1);
	}
	memcpy(low, older.bytes, older.length);
	entry_three(entry_new, table.length, (uint64_t)(uintptr_t)table.bytes);
	entry_two(entry_old, older.length, (uint32_t)(uintptr_t)low);

	/* Both entries among other tables, the older one first in the list. */
	memset(&system, 0, sizeof(system));
	memset(entries, 0, sizeof(entries));
	entries[0].VendorGuid = EFI_ACPI_20_TABLE_GUID;
	entries[1].VendorGuid = EFI_SMBIOS_TABLE_GUID;
	entries[1].VendorTable = entry_old;
	entries[2].VendorGuid = EFI_SMBIOS3_TABLE_GUID;
	entries[2].VendorTable = entry_new;
	system.ConfigurationTable = entries;
	system.NumberOfTableEntries = 3U;
	memset(&facts, 'x', sizeof(facts));
	zbl_uefi_facts_read(&system, &facts);
	check_text("newer entry", facts.smbios.maker, "Newer");
	check_number("newer entry memory", facts.smbios.memory_megabytes, 0U);
	check_number("no interface yet", (unsigned long long)facts.ethernet_known, 0U);

	/* The processor of the host: printable, no mark of trade and ended. */
	length = strlen(facts.cpu);
	check_number("cpu ended", (unsigned long long)(length <= 48U), 1U);
	mark = strstr(facts.cpu, "(R)");
	check_number("cpu marks", (unsigned long long)(mark == NULL), 1U);

	/* A newer entry that does not hold gives way to the older one. */
	entry_new[5] ^= 1U;
	zbl_uefi_facts_read(&system, &facts);
	check_text("older entry", facts.smbios.maker, "Older");
	check_number("older entry memory", facts.smbios.memory_megabytes, 2048U);

	/* No usable entry, and a list too long to be taken. */
	system.NumberOfTableEntries = 1U;
	zbl_uefi_facts_read(&system, &facts);
	check_text("no entry", facts.smbios.maker, "");
	system.NumberOfTableEntries = 1025U;
	zbl_uefi_facts_read(&system, &facts);
	check_text("unbounded list", facts.smbios.maker, "");
	munmap(low, TABLE_SIZE);
}
