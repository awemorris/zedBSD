/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the rows of the loader's first screen.
 *
 * The expected rows are written out here from the form of the screen, not
 * taken from the code under test.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bootloader/common/start-screen.h"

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
static void test_cpu_shorten(void);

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
	test_cpu_shorten();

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
		"Boot device: disk0:3  File and args: /boot/vmunix login=graphical",
		"",
		"Return: command line    Any other key: menu",
		""
	};
	struct zbl_start_screen screen;
	struct zbl_start_facts facts;

	/* The whole screen at 80 columns. */
	facts_full(&facts);
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 80U);
	check_screen("full", &screen, want, 11U);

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
		"Boot device: disk0:3  File and args: /boot/vmunix login=graphical",
		"",
		"Return: command line    Any other key: menu",
		""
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
	check_screen("no machine", &screen, no_machine, 11U);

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
		"in=graphical",
		"",
		"Return: command line    Any other key: menu",
		""
	};
	struct zbl_start_screen screen;
	struct zbl_start_facts facts;

	/* The whole screen at 53 columns. */
	facts_full(&facts);
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 53U);
	check_screen("narrow", &screen, want, 12U);

	/* A boot line that fills two rows exactly gets no dots. */
	facts.args = "aaaaaaaaaa=1 bbbbbbbbbb=2 cccccccccc=3 dddddddddd=45678901";
	zbl_start_screen_make(&screen, &facts, 53U);
	check_text("two rows exactly first", screen.lines[7], "Boot device: disk0:3  File and args: /boot/vmunix aaa");
	check_text("two rows exactly second", screen.lines[8], "aaaaaaa=1 bbbbbbbbbb=2 cccccccccc=3 dddddddddd=456789");
	check_number("two rows exactly count", screen.count, 12U);

	/* One character more ends the second row with dots. */
	facts.args = "aaaaaaaaaa=1 bbbbbbbbbb=2 cccccccccc=3 dddddddddd=456789012";
	zbl_start_screen_make(&screen, &facts, 53U);
	check_text("too long second", screen.lines[8], "aaaaaaa=1 bbbbbbbbbb=2 cccccccccc=3 dddddddddd=456...");
	check_text("too long hint", screen.lines[10], "Return: command line    Any other key: menu");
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
		"Boot device: disk0:3  File and args: /boot/vmunix login=graphical",
		"",
		"Return: command line    Any other key: menu",
		""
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
		"in=graphical aaaaaaaaaa=1 bbbbbbbbbb=2 cccccccccc=...",
		"",
		"Return: command line    Any other key: menu",
		""
	};
	struct zbl_start_screen screen;
	struct zbl_start_facts facts;

	/* One notice before the device. */
	facts_full(&facts);
	facts.notices[0] = "zedonce.cfg could not be used.";
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 80U);
	check_screen("one notice", &screen, one, 13U);

	/* The second notice alone takes the same place. */
	facts.notices[0] = NULL;
	facts.notices[1] = "zedonce.cfg could not be used.";
	zbl_start_screen_make(&screen, &facts, 80U);
	check_screen("second notice alone", &screen, one, 13U);

	/* The most rows: two notices of two rows and a boot line of two rows. */
	facts_full(&facts);
	facts.notices[0] = "The settings file could not be used, so the settings saved before it are used now.";
	facts.notices[1] = "zedonce.cfg could not be used, so the saved settings are used for this start.";
	facts.args = "rootpart=PARTUUID=0123 login=graphical boot0=1234-ABCD aaaaaaaaaa=1 bbbbbbbbbb=2 cccccccccc=3 dddddddddd=4 eeeeeeeeee=5";
	memset(&screen, 'x', sizeof(screen));
	zbl_start_screen_make(&screen, &facts, 53U);
	check_screen("most rows", &screen, two, 17U);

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
