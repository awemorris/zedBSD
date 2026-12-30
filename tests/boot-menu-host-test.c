/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the boot menu's state (bootloader/common/boot-menu.c and
 * boot-menu-config.c), linked with the configuration editor, the loader's two
 * parsers and the list of kernels and images.
 *
 * Every screen is written out as a block of text and compared with a block
 * written by hand from the menu's mock and its rules; every configuration is
 * compared with a full text written by hand from the rules of the editor.
 * Nothing expected is copied from what the code answers.
 *
 * tests/boot-menu-host-test.sh builds and runs it.  The last line is "PASS"
 * or "FAIL".
 */

#include "../bootloader/common/boot-menu.h"
#include "../bootloader/common/boot-override.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The serial and the partition of the volume the menu is read from. */
#define VOLUME_UUID "1234-ABCD"
#define VOLUME_PARTUUID "77777777-0000-4000-8000-000000000001"

/* The partitions of the example disk and its swap. */
#define ROOT_GUID "a8836ca0-1111-4222-8333-444455556666"
#define OTHER_GUID "c2222222-1111-4222-8333-444455556666"
#define SWAP_GUID "db1b3227-1111-4222-8333-444455556666"

/* The configuration an installed system has, and the lines it keeps. */
#define ROOT_LINE "rootpart=PARTUUID=" ROOT_GUID "\n"
#define SWAP_LINE "swap0=PARTUUID=" SWAP_GUID "\n"
#define PARTITION_CFG "kernel=rootpart:/boot/vmunix\n" ROOT_LINE SWAP_LINE "login=graphical\n"

/* The same after an image of version UAT-35 was chosen. */
#define IMAGE_HEAD \
	"menu.kernel=rootpart:/boot/vmunix\n" \
	"menu.rootpart=PARTUUID=" ROOT_GUID "\n" \
	"menu.swap0=PARTUUID=" SWAP_GUID "\n" \
	"login=graphical\n"
#define IMAGE_CFG \
	IMAGE_HEAD \
	"kernel=vmunix-UAT-35\n" \
	"overlay-root=boot0:rootfs-UAT-35.img\n" \
	"overlay-data=boot0:data.img\n"

/* The screens of the example machine as the mock draws them. */
#define MAIN_ROWS \
	">  Start zedBSD  [NVMe disk]\n" \
	"   Choose what to start  [kernel, system, options]\n" \
	"   Recovery  [repair without the installed system]\n" \
	"   Command line\n" \
	"  -\n" \
	"   Firmware settings\n" \
	"   Restart\n" \
	"   Turn off\n"

/* The room a screen's text takes. */
#define SCREEN_SIZE 131072

/* The number of keys the random group types. */
#define RANDOM_KEYS 100000
#define RANDOM_SEED 0x5eed2026U

/* How many checks failed and ran. */
static int failures;
static int checks;

/* The machine the menu is given, built afresh by each group. */
static struct zbl_boot_list list;
static struct zbl_menu_partition partitions[8];
static struct zbl_menu_machine machine;
static struct zbl_config saved_config;
static struct zbl_config before_config;
static struct zbl_menu menu;

/* The room the checks use. */
static struct zbl_config_workspace workspace;
static char screen_text[SCREEN_SIZE];
static uint32_t random_state;

static void expect(int condition, const char *what);
static void expect_text(const char *what, const char *got, const char *wanted);
static void machine_reset(const char *saved);
static void add_partition(uint16_t number, uint64_t size, const char *guid);
static void add_item(const char *name, uint64_t size, unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute, uint16_t place);
static void add_example(void);
static void start(void);
static enum zbl_menu_action press(enum zbl_menu_key_kind kind);
static enum zbl_menu_action type_char(char character, unsigned modifiers);
static void type_text(const char *text);
static const char *screen(void);
static const char *selected_name(void);
static int move_to(const char *name);
static enum zbl_menu_action choose(const char *name);
static void open_list(const char *row);
static void expect_config(const char *what, const char *wanted);
static enum zbl_menu_action start_once(void);
static void expect_cannot_start(const char *what);
static void test_mock_screens(void);
static void test_keys(void);
static void test_filter(void);
static void test_conversions(void);
static void test_partitions(void);
static void test_unresolved(void);
static void test_nothing_saved(void);
static void test_warnings(void);
static void test_unmade(void);
static void test_before(void);
static void test_seconds(void);
static void test_list_states(void);
static void test_bounds(void);
static uint32_t random_number(uint32_t bound);
static void random_machine(unsigned which);
static void test_random(void);

int
main(void)
{
	test_mock_screens();
	test_keys();
	test_filter();
	test_conversions();
	test_partitions();
	test_unresolved();
	test_nothing_saved();
	test_warnings();
	test_unmade();
	test_before();
	test_seconds();
	test_list_states();
	test_bounds();
	test_random();
	printf("%d checks, %d failed\n", checks, failures);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

/* Counts one check and reports a failure. */
static void
expect(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Compares two texts and shows both when they differ. */
static void
expect_text(const char *what, const char *got, const char *wanted)
{
	int same = strcmp(got, wanted) == 0;

	expect(same, what);
	if (!same)
		printf("---- wanted ----\n%s---- got ----\n%s----\n", wanted, got);
}

/* Makes a machine with the NVMe disk of the example, nothing on it, and the saved text (NULL for none). */
static void
machine_reset(const char *saved)
{
	zbl_boot_list_init(&list);
	memset(partitions, 0, sizeof(partitions));
	memset(&machine, 0, sizeof(machine));
	machine.disk = "NVMe disk";
	machine.uuid = VOLUME_UUID;
	machine.partuuid = VOLUME_PARTUUID;
	machine.list = &list;
	machine.partitions = partitions;
	machine.year = 2026;
	machine.may_save = 1;
	machine.may_open_firmware = 1;
	if (saved != NULL) {
		expect(zbl_config_load(&saved_config, saved, strlen(saved)) == ZBL_CONFIG_OK, "load saved");
		machine.saved = &saved_config;
	}
}

/* Adds one partition. */
static void
add_partition(uint16_t number, uint64_t size, const char *guid)
{
	struct zbl_menu_partition *partition = &partitions[machine.partition_count];

	partition->number = number;
	partition->size = size;
	snprintf(partition->partuuid, sizeof(partition->partuuid), "%s", guid);
	machine.partition_count++;
}

/* Adds one file of the list and keeps the list sorted. */
static void
add_item(const char *name, uint64_t size, unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute, uint16_t place)
{
	struct zbl_boot_item item;

	memset(&item, 0, sizeof(item));
	snprintf(item.name, sizeof(item.name), "%s", name);
	item.size = size;
	item.modified = zbl_boot_seconds(year, month, day, hour, minute, 0);
	item.place = place;
	expect(zbl_boot_list_add(&list, &item), name);
	zbl_boot_list_sort(&list);
}

/* The machine of the mock: one partition, ten kernels on it, two on the FAT volume, two system and two data images. */
static void
add_example(void)
{
	static const char *const hashes[8] = {
		"bd5d915f1f", "0554e950d9", "7b1d1ee4e0", "a88284cd75",
		"c0957bb519", "e6b966a411", "f93ecbdda8", "20255d95c9",
	};
	char name[64];
	unsigned index;

	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_item("vmunix", 20 << 20, 2026, 12, 31, 3, 20, 2);
	add_item("vmunix.old", 20 << 20, 2026, 12, 30, 22, 41, 2);
	for (index = 0; index < 8; index++) {
		snprintf(name, sizeof(name), "vmunix-%s", hashes[index]);
		add_item(name, 20 << 20, 2026, 12, 30 - index, 18, index, 2);
	}
	add_item("vmunix-UAT-35", 20 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix-UAT-34", 20 << 20, 2026, 12, 28, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("rootfs-UAT-35.img", (uint64_t)312 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("rootfs-UAT-34.img", (uint64_t)308 << 20, 2026, 12, 28, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data.img", (uint64_t)2 << 30, 2026, 12, 27, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data-test.img", (uint64_t)512 << 20, 2026, 12, 26, 10, 0, ZBL_BOOT_PLACE_FAT);
}

/* Starts the menu over the machine. */
static void
start(void)
{
	zbl_menu_init(&menu, &machine);
}

/* Types one key with a name. */
static enum zbl_menu_action
press(enum zbl_menu_key_kind kind)
{
	struct zbl_menu_key key;

	memset(&key, 0, sizeof(key));
	key.kind = kind;
	return zbl_menu_key(&menu, &key);
}

/* Types one character with modifier keys held. */
static enum zbl_menu_action
type_char(char character, unsigned modifiers)
{
	struct zbl_menu_key key;

	memset(&key, 0, sizeof(key));
	key.kind = ZBL_MENU_KEY_CHARACTER;
	key.character = character;
	key.modifiers = modifiers;
	return zbl_menu_key(&menu, &key);
}

/* Types a text. */
static void
type_text(const char *text)
{
	while (*text != '\0') {
		type_char(*text, 0);
		text++;
	}
}

/* Writes the shown screen as a block of text. */
static const char *
screen(void)
{
	static const char *const marks[] = { "", "[ ] ", "[x] ", "( ) ", "(*) " };
	struct zbl_menu_page page;
	struct zbl_menu_row row;
	size_t index;
	size_t used = 0;

#define APPEND(...) used += (size_t)snprintf(screen_text + used, SCREEN_SIZE - used, __VA_ARGS__)
	zbl_menu_page(&menu, &page);
	APPEND("# %s\n", page.title);
	if (page.sub[0] != '\0')
		APPEND("sub: %s\n", page.sub);
	for (index = 0; index < page.rows && used + 512 < SCREEN_SIZE; index++) {
		zbl_menu_row(&menu, index, &row);
		if (row.kind == ZBL_MENU_ROW_GAP) {
			APPEND("  -\n");
			continue;
		}
		if (row.kind == ZBL_MENU_ROW_GROUP) {
			APPEND("  = %s\n", row.name);
			continue;
		}
		APPEND("%c%c %s%s", index == page.selected ? '>' : ' ', row.off ? 'x' : ' ', marks[row.mark], row.name);
		if (row.detail[0] != '\0')
			APPEND("  [%s]", row.detail);
		APPEND("\n");
	}
	if (page.warning[0] != '\0')
		APPEND("warning: %s\n", page.warning);
	if (page.line[0] != '\0')
		APPEND("line: %s\n", page.line);
	if (page.note[0] != '\0')
		APPEND("note: %s\n", page.note);
	if (page.narrows)
		APPEND("narrows\n");
#undef APPEND
	return screen_text;
}

/* Gives the selected row's name, or an empty text when none is. */
static const char *
selected_name(void)
{
	static struct zbl_menu_row row;
	struct zbl_menu_page page;

	zbl_menu_page(&menu, &page);
	if (page.selected >= page.rows)
		return "";
	zbl_menu_row(&menu, page.selected, &row);
	return row.name;
}

/* Moves down until a row of that name is selected. */
static int
move_to(const char *name)
{
	struct zbl_menu_page page;
	size_t index;

	press(ZBL_MENU_KEY_HOME);
	zbl_menu_page(&menu, &page);
	for (index = 0; index <= page.rows; index++) {
		if (strcmp(selected_name(), name) == 0)
			return 1;
		press(ZBL_MENU_KEY_DOWN);
	}
	expect(0, name);
	return 0;
}

/* Selects the row of that name and presses Enter. */
static enum zbl_menu_action
choose(const char *name)
{
	if (!move_to(name))
		return ZBL_MENU_NONE;
	return press(ZBL_MENU_KEY_ENTER);
}

/* Opens a list from the custom screen, reading the disk when asked to. */
static void
open_list(const char *row)
{
	if (choose(row) == ZBL_MENU_LIST)
		zbl_menu_listed(&menu, 1);
}

/* Starts once and compares the whole configuration booted. */
static enum zbl_menu_action
start_once(void)
{
	enum zbl_menu_action action;

	action = choose("Start once");
	return action;
}

/* Compares the whole configuration Start once boots. */
static void
expect_config(const char *what, const char *wanted)
{
	const struct zbl_config *result;
	static char got[ZBL_KERN_CONFIG_FILE_MAX + 1];

	expect(start_once() == ZBL_MENU_BOOT, what);
	result = zbl_menu_result(&menu);
	expect(result != NULL, what);
	if (result == NULL)
		return;
	memcpy(got, result->text, result->size);
	got[result->size] = '\0';
	expect_text(what, got, wanted);
	expect(zbl_config_check(result->text, result->size, ZBL_CONFIG_FOR_BOOT, VOLUME_UUID, &workspace, &(struct zbl_config_report){0, 0, 0}), "a booted text passes the parsers");
}

/* Checks that neither Start once nor Save and start does anything. */
static void
expect_cannot_start(const char *what)
{
	struct zbl_menu_row row;
	struct zbl_menu_page page;
	size_t index;
	int seen = 0;

	zbl_menu_page(&menu, &page);
	for (index = 0; index < page.rows; index++) {
		zbl_menu_row(&menu, index, &row);
		if (strcmp(row.name, "Start once") == 0 || strcmp(row.name, "Save and start") == 0) {
			expect(row.off, what);
			seen++;
		}
	}
	expect(seen == 2, what);
	expect(choose("Start once") == ZBL_MENU_NONE, what);
	expect(choose("Save and start") == ZBL_MENU_NONE, what);
	expect(zbl_menu_result(&menu) == NULL, what);
	zbl_menu_page(&menu, &page);
	expect(strcmp(page.title, "Choose what to start") == 0, what);
}

/* The mock's five screens with its machine, line for line. */
static void
test_mock_screens(void)
{
	struct zbl_menu_page page;

	machine_reset(PARTITION_CFG);
	add_example();
	start();
	expect_text("main", screen(),
		    "# zedBSD\n"
		    "sub: Choose what to do. Nothing here changes the disk unless you save it.\n"
		    MAIN_ROWS
		    "note: zedBSD starts in 60 seconds unless a key is pressed.\n");
	zbl_menu_page(&menu, &page);
	expect(strcmp(page.enter, "choose") == 0 && page.space[0] == '\0', "enter and space");

	expect(choose("Choose what to start") == ZBL_MENU_DRAW, "to custom");
	expect_text("custom", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    ">  Kernel  [vmunix]\n"
		    "   System  [zedBSD partition]\n"
		    " x Data  [in the partition]\n"
		    "   Options  [none added]\n"
		    "  -\n"
		    "   Start once\n"
		    "   Save and start  [becomes the usual start]\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " swap0=PARTUUID=" SWAP_GUID " login=graphical\n");

	open_list("Kernel");
	expect_text("kernel", screen(),
		    "# Kernel\n"
		    "sub: Newest first. Type part of a name to narrow the list.\n"
		    "  = NVMe disk, zedBSD partition\n"
		    ">  (*) vmunix  [in use, Dec 31 03:20]\n"
		    "   ( ) vmunix.old  [the one before, Dec 30 22:41]\n"
		    "   ( ) vmunix-bd5d915f1f  [Dec 30 18:00]\n"
		    "   ( ) vmunix-0554e950d9  [Dec 29 18:01]\n"
		    "   ( ) vmunix-7b1d1ee4e0  [Dec 28 18:02]\n"
		    "   ( ) vmunix-a88284cd75  [Dec 27 18:03]\n"
		    "   ( ) vmunix-c0957bb519  [Dec 26 18:04]\n"
		    "   ( ) vmunix-e6b966a411  [Dec 25 18:05]\n"
		    "   ( ) vmunix-f93ecbdda8  [Dec 24 18:06]\n"
		    "   ( ) vmunix-20255d95c9  [Dec 23 18:07]\n"
		    "  = NVMe disk, EFI partition\n"
		    "   ( ) vmunix-UAT-35  [version UAT-35]\n"
		    "   ( ) vmunix-UAT-34  [version UAT-34]\n"
		    "narrows\n");
	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_DRAW, "back to custom");
	expect(strcmp(selected_name(), "Kernel") == 0, "Kernel stays selected");

	open_list("System");
	expect_text("system", screen(),
		    "# System\n"
		    "sub: An image is the whole system in one read-only file.\n"
		    "  = Installed\n"
		    ">  (*) zedBSD partition  [NVMe disk, 459 GB]\n"
		    "  = NVMe disk, EFI partition\n"
		    "   ( ) rootfs-UAT-35.img  [read-only image, 312 MB]\n"
		    "   ( ) rootfs-UAT-34.img  [read-only image, 308 MB]\n");
	expect(choose("rootfs-UAT-35.img") == ZBL_MENU_DRAW, "choose the image");
	expect_text("custom with an image", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    "   Kernel  [vmunix-UAT-35]\n"
		    ">  System  [rootfs-UAT-35.img]\n"
		    "   Data  [data.img]\n"
		    "   Options  [none added]\n"
		    "  -\n"
		    "   Start once\n"
		    "   Save and start  [becomes the usual start]\n"
		    "line: login=graphical kernel=vmunix-UAT-35 overlay-root=boot0:rootfs-UAT-35.img overlay-data=boot0:data.img\n");

	open_list("Data");
	expect_text("data", screen(),
		    "# Data\n"
		    "sub: Where an image keeps what you change.\n"
		    "  = NVMe disk, EFI partition\n"
		    ">  (*) data.img  [keeps changes, 2 GB]\n"
		    "   ( ) data-test.img  [keeps changes, 512 MB]\n");

	/* The other screens have their title and no row yet. */
	machine_reset(PARTITION_CFG);
	start();
	expect(choose("Recovery") == ZBL_MENU_DRAW, "recovery");
	expect_text("recovery", screen(), "# Recovery\n");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("Command line") == ZBL_MENU_DRAW, "cli");
	expect_text("cli", screen(), "# Command line\n");
	press(ZBL_MENU_KEY_ESCAPE);
	choose("Choose what to start");
	expect(choose("Options") == ZBL_MENU_DRAW, "options");
	expect_text("options", screen(), "# Options\n");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(strcmp(selected_name(), "Options") == 0, "Options stays selected");
	expect(choose("Save and start") == ZBL_MENU_DRAW, "save screen");
	expect_text("save", screen(), "# Save as the usual start?\n");

	/* A notice stands in the warning's place on the main screen. */
	machine_reset(PARTITION_CFG);
	machine.notice = "The settings saved before did not start zedBSD. The usual ones are used.";
	start();
	expect_text("notice", screen(),
		    "# zedBSD\n"
		    "sub: Choose what to do. Nothing here changes the disk unless you save it.\n"
		    MAIN_ROWS
		    "warning: The settings saved before did not start zedBSD. The usual ones are used.\n"
		    "note: zedBSD starts in 60 seconds unless a key is pressed.\n");
}

/* The keys that move, their ends, the rows that are off and the actions of the main screen. */
static void
test_keys(void)
{
	machine_reset(PARTITION_CFG);
	add_example();
	machine.may_open_firmware = 0;
	start();
	press(ZBL_MENU_KEY_UP);
	expect(strcmp(selected_name(), "Turn off") == 0, "up wraps to the end");
	press(ZBL_MENU_KEY_DOWN);
	expect(strcmp(selected_name(), "Start zedBSD") == 0, "down wraps to the start");
	press(ZBL_MENU_KEY_END);
	expect(strcmp(selected_name(), "Turn off") == 0, "end");
	press(ZBL_MENU_KEY_HOME);
	expect(strcmp(selected_name(), "Start zedBSD") == 0, "home");

	/* The gap is passed over, the row that is off is not. */
	move_to("Command line");
	press(ZBL_MENU_KEY_DOWN);
	expect(strcmp(selected_name(), "Firmware settings") == 0, "down passes the gap");
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "a row that is off does nothing");
	press(ZBL_MENU_KEY_DOWN);
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_RESTART, "restart");
	expect(choose("Turn off") == ZBL_MENU_POWER_OFF, "turn off");

	/* Left, right, delete and other keys do nothing. */
	press(ZBL_MENU_KEY_HOME);
	expect(press(ZBL_MENU_KEY_LEFT) == ZBL_MENU_NONE, "left");
	expect(press(ZBL_MENU_KEY_RIGHT) == ZBL_MENU_NONE, "right");
	expect(press(ZBL_MENU_KEY_DELETE) == ZBL_MENU_NONE, "delete");
	expect(press(ZBL_MENU_KEY_OTHER) == ZBL_MENU_NONE, "other");
	expect(press(ZBL_MENU_KEY_BACKSPACE) == ZBL_MENU_NONE, "backspace on the main screen");
	expect(type_char('a', 0) == ZBL_MENU_NONE, "a letter on the main screen");
	expect(press(ZBL_MENU_KEY_NONE) == ZBL_MENU_NONE, "no key");
	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_LEAVE, "escape on the main screen leaves");

	/* Firmware settings where the machine can open them. */
	machine.may_open_firmware = 1;
	start();
	expect(choose("Firmware settings") == ZBL_MENU_FIRMWARE, "firmware");

	/* Pages of ten rows stop at the ends. */
	machine_reset(PARTITION_CFG);
	add_example();
	start();
	choose("Choose what to start");
	open_list("Kernel");
	press(ZBL_MENU_KEY_PAGE_DOWN);
	expect(strcmp(selected_name(), "vmunix-UAT-35") == 0, "page down by ten");
	press(ZBL_MENU_KEY_PAGE_DOWN);
	expect(strcmp(selected_name(), "vmunix-UAT-34") == 0, "page down stops at the end");
	press(ZBL_MENU_KEY_PAGE_UP);
	expect(strcmp(selected_name(), "vmunix.old") == 0, "page up by ten");
	press(ZBL_MENU_KEY_PAGE_UP);
	expect(strcmp(selected_name(), "vmunix") == 0, "page up stops at the start");
	press(ZBL_MENU_KEY_UP);
	expect(strcmp(selected_name(), "vmunix-UAT-34") == 0, "up wraps past the group");

	/* A row that is off is stopped on in the custom screen. */
	press(ZBL_MENU_KEY_ESCAPE);
	move_to("System");
	press(ZBL_MENU_KEY_DOWN);
	expect(strcmp(selected_name(), "Data") == 0, "the row that is off is selected");
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "Data of a partition does nothing");
}

/* Narrowing a list, the three steps of escape and the six and seven of a list. */
static void
test_filter(void)
{
	struct zbl_menu_page page;
	char name[64];
	unsigned index;
	size_t length;

	machine_reset(PARTITION_CFG);
	add_example();
	start();
	choose("Choose what to start");
	open_list("Kernel");
	type_text("uat");
	expect_text("narrowed", screen(),
		    "# Kernel\n"
		    "sub: Names with \xe2\x80\x9cuat\xe2\x80\x9d\n"
		    "  = NVMe disk, EFI partition\n"
		    ">  ( ) vmunix-UAT-35  [version UAT-35]\n"
		    "   ( ) vmunix-UAT-34  [version UAT-34]\n"
		    "narrows\n");
	press(ZBL_MENU_KEY_DOWN);
	expect(press(ZBL_MENU_KEY_BACKSPACE) == ZBL_MENU_DRAW, "backspace");
	zbl_menu_page(&menu, &page);
	expect(strcmp(page.sub, "Names with \xe2\x80\x9cua\xe2\x80\x9d") == 0, "one letter gone");
	expect(strcmp(selected_name(), "vmunix-UAT-35") == 0, "the first of the narrowed list is selected");

	/* A letter with Ctrl or Alt does nothing, one with Shift is taken. */
	expect(type_char('t', ZBL_BOOT_OVERRIDE_KMSG) == ZBL_MENU_NONE, "ctrl letter");
	expect(type_char('t', ZBL_BOOT_OVERRIDE_ALT) == ZBL_MENU_NONE, "alt letter");
	expect(type_char('T', ZBL_BOOT_OVERRIDE_LOGIN) == ZBL_MENU_DRAW, "shift letter");

	/* Nothing matches. */
	type_text("zz");
	expect_text("no match", screen(),
		    "# Kernel\n"
		    "sub: Names with \xe2\x80\x9cuaTzz\xe2\x80\x9d\n"
		    "  = No name has \xe2\x80\x9cuaTzz\xe2\x80\x9d.\n"
		    "narrows\n");
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "no row to take");
	expect(press(ZBL_MENU_KEY_DOWN) == ZBL_MENU_NONE, "no row to move to");

	/* Escape clears, then goes back, then back again, then leaves. */
	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_DRAW, "escape clears");
	zbl_menu_page(&menu, &page);
	expect(strcmp(page.title, "Kernel") == 0 && strcmp(selected_name(), "vmunix") == 0, "the whole list, the first row");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(strcmp(selected_name(), "Kernel") == 0, "custom, Kernel");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(strcmp(selected_name(), "Choose what to start") == 0, "main, Choose");
	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_LEAVE, "leave");

	/* At most 31 characters are taken. */
	choose("Choose what to start");
	choose("Kernel");
	for (index = 0; index < 40; index++)
		type_char('v', 0);
	zbl_menu_page(&menu, &page);
	length = strlen(page.sub);
	expect(length == strlen("Names with ") + 3 + 31 + 3, "31 characters");

	/* A list of six names is not narrowed, one of seven is. */
	for (length = 6; length <= 7; length++) {
		machine_reset(IMAGE_CFG);
		add_item("rootfs-UAT-35.img", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
		for (index = 0; index < length; index++) {
			snprintf(name, sizeof(name), "data-%u.img", index);
			add_item(name, 1 << 20, 2026, 1, 1 + index, 0, 0, ZBL_BOOT_PLACE_FAT);
		}
		start();
		choose("Choose what to start");
		open_list("Data");
		zbl_menu_page(&menu, &page);
		expect(page.narrows == (length == 7), "narrows above six");
		if (length == 6) {
			expect(type_char('1', 0) == ZBL_MENU_NONE, "six are not narrowed");
		} else {
			expect(type_char('1', 0) == ZBL_MENU_DRAW, "seven are narrowed");
			expect(strcmp(selected_name(), "data-1.img") == 0, "the narrowed list");
		}
	}
}

/* Every row of the table that turns a choice into a configuration, as a whole text. */
static void
test_conversions(void)
{
	/* Nothing changed: the saved text byte for byte. */
	machine_reset(PARTITION_CFG);
	add_example();
	start();
	choose("Choose what to start");
	expect_config("unchanged", PARTITION_CFG);
	expect(zbl_menu_result(&menu) != &saved_config, "Start once boots the made text");

	/* A kernel of the partition, then the first one again. */
	start();
	choose("Choose what to start");
	open_list("Kernel");
	choose("vmunix.old");
	expect_config("kernel on the partition", "kernel=rootpart:/boot/vmunix.old\n" ROOT_LINE SWAP_LINE "login=graphical\n");
	open_list("Kernel");
	choose("vmunix-UAT-34");
	expect_config("kernel on the FAT volume", "kernel=vmunix-UAT-34\n" ROOT_LINE SWAP_LINE "login=graphical\n");
	open_list("Kernel");
	choose("vmunix");
	expect_config("kernel back", PARTITION_CFG);

	/* An image with its kernel and data.img, then the partition again. */
	open_list("System");
	choose("rootfs-UAT-35.img");
	expect_config("image", IMAGE_CFG);
	open_list("System");
	choose("rootfs-UAT-34.img");
	expect_config("another image", IMAGE_HEAD
		      "kernel=vmunix-UAT-34\n"
		      "overlay-root=boot0:rootfs-UAT-34.img\n"
		      "overlay-data=boot0:data.img\n");
	open_list("Data");
	choose("data-test.img");
	expect_config("data", IMAGE_HEAD
		      "kernel=vmunix-UAT-34\n"
		      "overlay-root=boot0:rootfs-UAT-34.img\n"
		      "overlay-data=boot0:data-test.img\n");

	/* The same image chosen again changes nothing. */
	open_list("System");
	choose("rootfs-UAT-34.img");
	open_list("System");
	choose("zedBSD partition");
	expect_config("back to the partition", PARTITION_CFG);

	/* A saved image: its partition is taken back with what was set aside. */
	machine_reset(IMAGE_CFG);
	add_example();
	start();
	choose("Choose what to start");
	expect_config("unchanged image", IMAGE_CFG);
	open_list("System");
	choose("zedBSD partition");
	expect_config("image to partition", "kernel=rootpart:/boot/vmunix\n" ROOT_LINE SWAP_LINE "login=graphical\n");
	open_list("System");
	choose("rootfs-UAT-35.img");
	expect_config("image back", IMAGE_CFG);
	open_list("System");
	choose("rootfs-UAT-34.img");
	expect_config("image A to image B", IMAGE_HEAD
		      "kernel=vmunix-UAT-34\n"
		      "overlay-root=boot0:rootfs-UAT-34.img\n"
		      "overlay-data=boot0:data.img\n");
	open_list("System");
	choose("rootfs-UAT-35.img");
	expect_config("image A again", IMAGE_CFG);
	open_list("Data");
	choose("data-test.img");
	expect_config("data only", IMAGE_HEAD
		      "kernel=vmunix-UAT-35\n"
		      "overlay-root=boot0:rootfs-UAT-35.img\n"
		      "overlay-data=boot0:data-test.img\n");
	open_list("Data");
	choose("data.img");
	expect_config("data back", IMAGE_CFG);
	open_list("Kernel");
	choose("vmunix-UAT-34");
	expect_config("kernel of an image", IMAGE_HEAD
		      "kernel=vmunix-UAT-34\n"
		      "overlay-root=boot0:rootfs-UAT-35.img\n"
		      "overlay-data=boot0:data.img\n");

	/* A CRLF file stays one. */
	machine_reset("kernel=rootpart:/boot/vmunix\r\nrootpart=PARTUUID=" ROOT_GUID "\r\nlogin=graphical\r\n");
	add_example();
	start();
	choose("Choose what to start");
	open_list("System");
	choose("rootfs-UAT-35.img");
	expect_config("CRLF",
		      "menu.kernel=rootpart:/boot/vmunix\r\n"
		      "menu.rootpart=PARTUUID=" ROOT_GUID "\r\n"
		      "login=graphical\r\n"
		      "kernel=vmunix-UAT-35\r\n"
		      "overlay-root=boot0:rootfs-UAT-35.img\r\n"
		      "overlay-data=boot0:data.img\r\n");

	/* A vmunix and rootfs.img pair, and data.img missing: the first data image is taken. */
	machine_reset(PARTITION_CFG);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_item("vmunix", 20 << 20, 2026, 12, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	add_item("rootfs.img", (uint64_t)300 << 20, 2026, 12, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data-a.img", 1 << 20, 2026, 12, 2, 0, 0, ZBL_BOOT_PLACE_FAT);
	start();
	choose("Choose what to start");
	open_list("System");
	choose("rootfs.img");
	expect_config("vmunix with rootfs.img",
		      "menu.kernel=rootpart:/boot/vmunix\n"
		      "menu.rootpart=PARTUUID=" ROOT_GUID "\n"
		      "menu.swap0=PARTUUID=" SWAP_GUID "\n"
		      "login=graphical\n"
		      "kernel=vmunix\n"
		      "overlay-root=boot0:rootfs.img\n"
		      "overlay-data=boot0:data-a.img\n");

	/* A saved image without its kernel on the volume: the data is changed, the kernel line stays. */
	machine_reset("kernel=vmunix\noverlay-root=rootfs.img\noverlay-data=boot0:data.img\n");
	add_item("data.img", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data-b.img", 1 << 20, 2026, 1, 2, 0, 0, ZBL_BOOT_PLACE_FAT);
	start();
	choose("Choose what to start");
	open_list("Data");
	choose("data-b.img");
	expect_config("data of an unqualified image", "kernel=vmunix\noverlay-root=boot0:rootfs.img\noverlay-data=boot0:data-b.img\n");
}

/* Two partitions, their names, their kernels and the changes between them. */
static void
test_partitions(void)
{
	static const char old_kernel[] = "kernel=rootpart:/boot/vmunix.old\n" ROOT_LINE SWAP_LINE "login=graphical\n";

	machine_reset(old_kernel);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_partition(5, (uint64_t)100 << 30, OTHER_GUID);
	add_item("vmunix", 1 << 20, 2026, 3, 1, 1, 2, 2);
	add_item("vmunix.old", 1 << 20, 2025, 2, 1, 1, 2, 2);
	add_item("vmunix", 1 << 20, 2026, 4, 1, 1, 2, 5);
	add_item("vmunix.old", 1 << 20, 2026, 4, 1, 1, 2, 5);
	start();
	choose("Choose what to start");
	open_list("Kernel");
	expect_text("kernels of the current partition", screen(),
		    "# Kernel\n"
		    "sub: Newest first. Type part of a name to narrow the list.\n"
		    "  = NVMe disk, zedBSD partition 2\n"
		    "   ( ) vmunix  [Mar 1 01:02]\n"
		    ">  (*) vmunix.old  [in use, Feb 1 2025]\n");
	press(ZBL_MENU_KEY_ESCAPE);
	open_list("System");
	expect_text("two partitions", screen(),
		    "# System\n"
		    "sub: An image is the whole system in one read-only file.\n"
		    "  = Installed\n"
		    ">  (*) zedBSD partition 2  [NVMe disk, 459 GB]\n"
		    "   ( ) zedBSD partition 5  [NVMe disk, 100 GB]\n");
	choose("zedBSD partition 5");
	expect_config("another partition",
		      "kernel=rootpart:/boot/vmunix\n"
		      "rootpart=PARTUUID=" OTHER_GUID "\n"
		      SWAP_LINE "login=graphical\n");
	open_list("Kernel");
	expect_text("kernels of the other partition", screen(),
		    "# Kernel\n"
		    "sub: Newest first. Type part of a name to narrow the list.\n"
		    "  = NVMe disk, zedBSD partition 5\n"
		    ">  (*) vmunix  [Apr 1 01:02]\n"
		    "   ( ) vmunix.old  [the one before, Apr 1 01:02]\n");
	choose("vmunix.old");
	expect_config("a kernel of the other partition",
		      "kernel=rootpart:/boot/vmunix.old\n"
		      "rootpart=PARTUUID=" OTHER_GUID "\n"
		      SWAP_LINE "login=graphical\n");
	open_list("System");
	choose("zedBSD partition 2");
	expect_config("back to the saved partition", old_kernel);

	/* A kernel of the FAT volume stays with another partition. */
	machine_reset("kernel=vmunix\n" ROOT_LINE);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_partition(5, (uint64_t)100 << 30, OTHER_GUID);
	start();
	choose("Choose what to start");
	open_list("System");
	choose("zedBSD partition 5");
	expect_config("FAT kernel kept", "kernel=vmunix\nrootpart=PARTUUID=" OTHER_GUID "\n");

	/* The PARTUUID's case does not matter. */
	machine_reset("kernel=rootpart:/boot/vmunix\nrootpart=PARTUUID=A8836CA0-1111-4222-8333-444455556666\n");
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	start();
	choose("Choose what to start");
	open_list("System");
	expect(strcmp(selected_name(), "zedBSD partition") == 0, "the partition in capitals is found");
}

/* A rootpart= the disk does not have. */
static void
test_unresolved(void)
{
	static const char labelled[] = "kernel=vmunix\nrootpart=PARTLABEL=zedBSD-root\n";

	machine_reset(labelled);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_item("vmunix", 1 << 20, 2026, 1, 1, 0, 0, 2);
	add_item("vmunix", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	start();
	choose("Choose what to start");
	expect_text("a partition by label", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    ">  Kernel  [vmunix]\n"
		    "   System  [PARTLABEL=zedBSD-root]\n"
		    " x Data  [in the partition]\n"
		    "   Options  [none added]\n"
		    "  -\n"
		    "   Start once\n"
		    "   Save and start  [becomes the usual start]\n"
		    "line: kernel=vmunix rootpart=PARTLABEL=zedBSD-root\n");
	open_list("Kernel");
	expect_text("only the FAT volume's kernels", screen(),
		    "# Kernel\n"
		    "sub: Newest first. Type part of a name to narrow the list.\n"
		    "  = NVMe disk, EFI partition\n"
		    ">  (*) vmunix  [in use, Jan 1 00:00]\n");
	press(ZBL_MENU_KEY_ESCAPE);
	open_list("System");
	expect_text("no partition is marked", screen(),
		    "# System\n"
		    "sub: An image is the whole system in one read-only file.\n"
		    "  = Installed\n"
		    ">  ( ) zedBSD partition  [NVMe disk, 459 GB]\n");
	choose("zedBSD partition");
	expect_config("a partition chosen over a label", "kernel=vmunix\nrootpart=PARTUUID=" ROOT_GUID "\n");

	/* A rootpart: kernel whose partition is unknown cannot be booted; the saved text is not good. */
	machine_reset("kernel=rootpart:/boot/vmunix\nrootpart=PARTLABEL=x\n");
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	start();
	expect(move_to("Start zedBSD"), "start");
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "nothing saved can boot");
}

/* A volume with nothing saved, or with a broken file, starts from an empty text. */
static void
test_nothing_saved(void)
{
	static const char wanted[] = "rootpart=PARTUUID=" ROOT_GUID "\nkernel=rootpart:/boot/vmunix\n";
	struct zbl_menu_page page;
	unsigned broken;

	for (broken = 0; broken < 2; broken++) {
		machine_reset(broken ? "kernel=vmunix\n#comment\n" : NULL);
		add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
		add_partition(5, (uint64_t)100 << 30, OTHER_GUID);
		start();
		expect_text("nothing saved", screen(),
			    "# zedBSD\n"
			    "sub: Choose what to do. Nothing here changes the disk unless you save it.\n"
			    ">x Start zedBSD  [NVMe disk]\n"
			    "   Choose what to start  [kernel, system, options]\n"
			    "   Recovery  [repair without the installed system]\n"
			    "   Command line\n"
			    "  -\n"
			    "   Firmware settings\n"
			    "   Restart\n"
			    "   Turn off\n");
		expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "Start zedBSD is off");
		expect(zbl_menu_second(&menu) == ZBL_MENU_NONE, "no countdown");
		choose("Choose what to start");
		zbl_menu_page(&menu, &page);
		expect(strcmp(page.line, "rootpart=PARTUUID=" ROOT_GUID " kernel=rootpart:/boot/vmunix") == 0, "the first partition is chosen");
		expect_config("the empty text filled", wanted);
	}

	/* The other partition chosen over the first. */
	open_list("System");
	choose("zedBSD partition 5");
	expect_config("the second partition", "rootpart=PARTUUID=" OTHER_GUID "\nkernel=rootpart:/boot/vmunix\n");
	open_list("System");
	choose("zedBSD partition 2");
	expect_config("the first again", wanted);

	/* No partition: the system is to be chosen. */
	machine_reset(NULL);
	start();
	choose("Choose what to start");
	expect_text("no system", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    ">  Kernel\n"
		    "   System\n"
		    " x Data\n"
		    "   Options  [none added]\n"
		    "  -\n"
		    " x Start once\n"
		    " x Save and start  [becomes the usual start]\n"
		    "warning: Choose a system first.\n");
	expect_cannot_start("no system");
}

/* The eight warnings, the refusal and the rows they turn off. */
static void
test_warnings(void)
{
	static char long_text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	struct zbl_menu_page page;
	size_t used;
	unsigned index;

	/* 2: an image without a data image to write to. */
	machine_reset(PARTITION_CFG);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_item("vmunix-35", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	add_item("rootfs-35.img", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	start();
	choose("Choose what to start");
	open_list("System");
	choose("rootfs-35.img");
	expect_text("no data image", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    "   Kernel  [vmunix-35]\n"
		    ">  System  [rootfs-35.img]\n"
		    "   Data\n"
		    "   Options  [none added]\n"
		    "  -\n"
		    " x Start once\n"
		    " x Save and start  [becomes the usual start]\n"
		    "warning: The image needs a data image on the EFI partition. Copy data.img to it.\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " swap0=PARTUUID=" SWAP_GUID " login=graphical\n");
	expect_cannot_start("no data image");

	/* 4: a change that does not fit. */
	used = (size_t)snprintf(long_text, sizeof(long_text), "kernel=rootpart:/boot/vmunix\n" ROOT_LINE);
	for (index = 0; index < 62; index++)
		used += (size_t)snprintf(long_text + used, sizeof(long_text) - used, "a%u=1\n", index);
	machine_reset(long_text);
	add_example();
	start();
	choose("Choose what to start");
	open_list("System");
	choose("rootfs-UAT-35.img");
	zbl_menu_page(&menu, &page);
	expect_text("too many lines", page.warning, "These settings cannot be written: too-many-lines.");
	expect_cannot_start("too many lines");

	/* 5: the made text does not pass the parsers. */
	machine_reset(PARTITION_CFG);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_item("vmunix:x", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	start();
	choose("Choose what to start");
	open_list("Kernel");
	choose("vmunix:x");
	zbl_menu_page(&menu, &page);
	expect_text("unusable", page.warning, "These settings cannot be used: invalid-kernel-path (line 1).");
	expect_cannot_start("unusable");

	/* 6: usable once, not savable; only Save and start is off. */
	machine_reset(PARTITION_CFG "menu.option=a b\n");
	start();
	choose("Choose what to start");
	expect_text("not savable", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    ">  Kernel  [vmunix]\n"
		    "   System  [PARTUUID=" ROOT_GUID "]\n"
		    " x Data  [in the partition]\n"
		    "   Options  [none added]\n"
		    "  -\n"
		    "   Start once\n"
		    " x Save and start  [becomes the usual start]\n"
		    "warning: These settings can be used once but not saved: invalid-character.\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " swap0=PARTUUID=" SWAP_GUID " login=graphical\n");
	expect(choose("Save and start") == ZBL_MENU_NONE, "no save");
	expect(start_once() == ZBL_MENU_BOOT, "once is allowed");

	/* A machine that cannot save. */
	machine_reset(PARTITION_CFG);
	machine.may_save = 0;
	start();
	choose("Choose what to start");
	expect(choose("Save and start") == ZBL_MENU_NONE, "the machine cannot save");
	expect(start_once() == ZBL_MENU_BOOT, "but it can start once");

	/* 7: the loader's refusal stands until the next key. */
	machine_reset(PARTITION_CFG);
	add_example();
	start();
	choose("Choose what to start");
	zbl_menu_refuse(&menu, "The kernel could not be read.");
	zbl_menu_page(&menu, &page);
	expect_text("refusal", page.warning, "The kernel could not be read.");
	expect(press(ZBL_MENU_KEY_LEFT) == ZBL_MENU_DRAW, "any key takes it away");
	zbl_menu_page(&menu, &page);
	expect(page.warning[0] == '\0', "gone");
	press(ZBL_MENU_KEY_ESCAPE);
	zbl_menu_refuse(&menu, "Refused on the main screen.");
	zbl_menu_page(&menu, &page);
	expect_text("refusal on main", page.warning, "Refused on the main screen.");

	/* 8: the versions differ. */
	choose("Choose what to start");
	open_list("System");
	choose("rootfs-UAT-35.img");
	open_list("Kernel");
	choose("vmunix-UAT-34");
	zbl_menu_page(&menu, &page);
	expect_text("versions differ", page.warning, "The kernel and the system image are not of the same version. The system may not start.");
	expect(start_once() == ZBL_MENU_BOOT, "a mismatch may still start");

	/* A boot0= that names another volume turns the image rows off. */
	machine_reset("kernel=rootpart:/boot/vmunix\n" ROOT_LINE "boot0=UUID=9999-9999\n");
	add_example();
	start();
	choose("Choose what to start");
	open_list("System");
	expect_text("boot0 elsewhere", screen(),
		    "# System\n"
		    "sub: An image is the whole system in one read-only file.\n"
		    "  = Installed\n"
		    ">  (*) zedBSD partition  [NVMe disk, 459 GB]\n"
		    "  = NVMe disk, EFI partition\n"
		    " x ( ) rootfs-UAT-35.img  [read-only image, 312 MB]\n"
		    " x ( ) rootfs-UAT-34.img  [read-only image, 308 MB]\n"
		    "warning: boot0= names another partition, so an image cannot be chosen.\n");
	expect(choose("rootfs-UAT-35.img") == ZBL_MENU_NONE, "an image that is off is not taken");
	zbl_menu_page(&menu, &page);
	expect(strcmp(page.title, "System") == 0, "still on the list");

	/* A boot0= naming this volume in either case leaves them on. */
	machine_reset("kernel=rootpart:/boot/vmunix\n" ROOT_LINE "boot0=UUID=1234-abcd\n");
	add_example();
	start();
	choose("Choose what to start");
	open_list("System");
	choose("rootfs-UAT-35.img");
	expect(strcmp(selected_name(), "System") == 0, "taken");
}

/* While the choices cannot be written, nothing starts, not even what was made before. */
static void
test_unmade(void)
{
	struct zbl_menu_page page;

	/* A partition configuration and an image without its kernel. */
	machine_reset(PARTITION_CFG);
	add_example();
	add_item("rootfs-UAT-33.img", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	start();
	choose("Choose what to start");
	expect(start_once() == ZBL_MENU_BOOT, "made once");
	open_list("System");
	choose("rootfs-UAT-33.img");
	expect_text("an image without its kernel", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    "   Kernel  [vmunix]\n"
		    ">  System  [rootfs-UAT-33.img]\n"
		    "   Data  [data.img]\n"
		    "   Options  [none added]\n"
		    "  -\n"
		    " x Start once\n"
		    " x Save and start  [becomes the usual start]\n"
		    "warning: The image needs a kernel on the EFI partition. Copy vmunix-UAT-33 to it.\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " swap0=PARTUUID=" SWAP_GUID " login=graphical\n");
	expect_cannot_start("no kernel for the image");

	/* A kernel chosen by hand takes the flag away; the versions differ. */
	open_list("Kernel");
	choose("vmunix-UAT-34");
	zbl_menu_page(&menu, &page);
	expect_text("chosen by hand", page.warning, "The kernel and the system image are not of the same version. The system may not start.");
	expect_config("a kernel chosen for the image", IMAGE_HEAD
		      "kernel=vmunix-UAT-34\n"
		      "overlay-root=boot0:rootfs-UAT-33.img\n"
		      "overlay-data=boot0:data.img\n");

	/* A saved image A with its kernel, then image B without one. */
	machine_reset(IMAGE_CFG);
	add_example();
	add_item("rootfs-UAT-33.img", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	start();
	choose("Choose what to start");
	expect(start_once() == ZBL_MENU_BOOT, "made once");
	open_list("System");
	choose("rootfs-UAT-33.img");
	zbl_menu_page(&menu, &page);
	expect_text("B without a kernel", page.warning, "The image needs a kernel on the EFI partition. Copy vmunix-UAT-33 to it.");
	expect(strcmp(page.line, "login=graphical kernel=vmunix-UAT-35 overlay-root=boot0:rootfs-UAT-33.img overlay-data=boot0:data.img") == 0, "the line keeps the kernel");
	expect_cannot_start("B without a kernel");

	/* Choosing that kernel again is a choice: it starts with the warning. */
	open_list("Kernel");
	choose("vmunix-UAT-35");
	expect_config("the kernel of A for B", IMAGE_HEAD
		      "kernel=vmunix-UAT-35\n"
		      "overlay-root=boot0:rootfs-UAT-33.img\n"
		      "overlay-data=boot0:data.img\n");

	/* Start zedBSD still boots the saved text. */
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("Start zedBSD") == ZBL_MENU_BOOT, "Start zedBSD");
	expect(zbl_menu_result(&menu) == &saved_config, "the saved text");

	/* A rootfs.img without its vmunix names vmunix. */
	machine_reset(PARTITION_CFG);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_item("rootfs.img", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data.img", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	start();
	choose("Choose what to start");
	open_list("System");
	choose("rootfs.img");
	zbl_menu_page(&menu, &page);
	expect_text("rootfs.img", page.warning, "The image needs a kernel on the EFI partition. Copy vmunix to it.");
}

/* The settings before, when they are offered and what taking them does. */
static void
test_before(void)
{
	static const char before_text[] = "kernel=rootpart:/boot/vmunix.old\n" ROOT_LINE;
	struct zbl_menu_page page;
	unsigned which;

	/* Absent, the same as the saved one, or broken: no row. */
	for (which = 0; which < 3; which++) {
		machine_reset(PARTITION_CFG);
		add_example();
		if (which == 1) {
			expect(zbl_config_load(&before_config, PARTITION_CFG, strlen(PARTITION_CFG)) == ZBL_CONFIG_OK, "load");
			machine.before = &before_config;
		} else if (which == 2) {
			expect(zbl_config_load(&before_config, "#x\n", 3) == ZBL_CONFIG_OK, "load");
			machine.before = &before_config;
		}
		start();
		choose("Choose what to start");
		zbl_menu_page(&menu, &page);
		expect(page.rows == 7, "no row for the settings before");
	}

	/* Different and good: the row, and taking it. */
	machine_reset(PARTITION_CFG);
	add_example();
	expect(zbl_config_load(&before_config, before_text, strlen(before_text)) == ZBL_CONFIG_OK, "load");
	machine.before = &before_config;
	start();
	choose("Choose what to start");
	expect_text("the row of the settings before", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    ">  Kernel  [vmunix]\n"
		    "   System  [zedBSD partition]\n"
		    " x Data  [in the partition]\n"
		    "   Options  [none added]\n"
		    "   Start with the settings before  [zedbsd.bak]\n"
		    "  -\n"
		    "   Start once\n"
		    "   Save and start  [becomes the usual start]\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " swap0=PARTUUID=" SWAP_GUID " login=graphical\n");

	/* Choices made before it are forgotten. */
	open_list("System");
	choose("rootfs-UAT-34.img");
	expect(choose("Start with the settings before") == ZBL_MENU_DRAW, "taken");
	expect_text("after taking them", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    ">  Kernel  [vmunix.old]\n"
		    "   System  [zedBSD partition]\n"
		    " x Data  [in the partition]\n"
		    "   Options  [none added]\n"
		    "  -\n"
		    "   Start once\n"
		    "   Save and start  [becomes the usual start]\n"
		    "line: kernel=rootpart:/boot/vmunix.old rootpart=PARTUUID=" ROOT_GUID "\n");
	expect_config("the text before", before_text);
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("Start zedBSD") == ZBL_MENU_BOOT, "Start zedBSD");
	expect(zbl_menu_result(&menu) == &saved_config, "still the saved text");

	/* With nothing saved the settings before are offered. */
	machine_reset(NULL);
	machine.before = &before_config;
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	start();
	choose("Choose what to start");
	expect(choose("Start with the settings before") == ZBL_MENU_DRAW, "offered without a saved file");
	expect_config("taken without a saved file", before_text);
}

/* The sixty seconds of an untouched menu. */
static void
test_seconds(void)
{
	enum zbl_menu_action action;
	struct zbl_menu_page page;
	unsigned call;
	unsigned left;
	unsigned draws;

	machine_reset(PARTITION_CFG);
	start();
	draws = 0;
	for (call = 1; call < 60; call++) {
		left = 60 - call;
		action = zbl_menu_second(&menu);
		if (left % 10 == 0 || left <= 5) {
			expect(action == ZBL_MENU_DRAW, "a second drawn");
			draws++;
		} else {
			expect(action == ZBL_MENU_NONE, "a second not drawn");
		}
		zbl_menu_page(&menu, &page);
		if (left == 30)
			expect_text("thirty", page.note, "zedBSD starts in 30 seconds unless a key is pressed.");
		if (left == 1)
			expect_text("one", page.note, "zedBSD starts in 1 second unless a key is pressed.");
	}
	expect(draws == 10, "ten draws");
	expect(zbl_menu_second(&menu) == ZBL_MENU_BOOT, "the sixtieth second boots");
	expect(zbl_menu_result(&menu) == &saved_config, "the saved text");
	expect(zbl_menu_second(&menu) == ZBL_MENU_NONE, "once");

	/* A key takes the countdown away for good, even one that does nothing. */
	for (call = 0; call < 3; call++) {
		start();
		for (left = 0; left < 59; left++)
			zbl_menu_second(&menu);
		if (call == 0)
			action = press(ZBL_MENU_KEY_OTHER);
		else if (call == 1)
			action = type_char('a', ZBL_BOOT_OVERRIDE_KMSG);
		else
			action = press(ZBL_MENU_KEY_DOWN);
		expect(action == ZBL_MENU_DRAW, "the note goes away");
		zbl_menu_page(&menu, &page);
		expect(page.note[0] == '\0', "no note");
		for (left = 0; left < 200; left++)
			expect(zbl_menu_second(&menu) == ZBL_MENU_NONE, "never again");
	}

	/* No key is no key. */
	start();
	press(ZBL_MENU_KEY_NONE);
	zbl_menu_page(&menu, &page);
	expect(page.note[0] != '\0', "the note stays without a key");

	/* Nothing saved, nothing to count to. */
	machine_reset(NULL);
	start();
	for (call = 0; call < 100; call++)
		expect(zbl_menu_second(&menu) == ZBL_MENU_NONE, "nothing saved");
}

/* The disk read once, and the lines a list without items shows. */
static void
test_list_states(void)
{
	static struct zbl_boot_item item;
	struct zbl_menu_page page;
	char name[64];
	unsigned index;

	machine_reset(PARTITION_CFG);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	start();
	choose("Choose what to start");
	expect(choose("Kernel") == ZBL_MENU_LIST, "asked once");
	expect_text("reading", screen(),
		    "# Kernel\n"
		    "sub: Newest first. Type part of a name to narrow the list.\n"
		    "  = Reading the disk.\n");
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "nothing to take");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("Kernel") == ZBL_MENU_DRAW, "not asked again");
	zbl_menu_listed(&menu, 1);
	expect_text("no kernel", screen(),
		    "# Kernel\n"
		    "sub: Newest first. Type part of a name to narrow the list.\n"
		    "  = No kernel was found.\n");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("System") == ZBL_MENU_DRAW, "not asked for the systems either");
	expect_text("no image", screen(),
		    "# System\n"
		    "sub: An image is the whole system in one read-only file.\n"
		    "  = Installed\n"
		    ">  (*) zedBSD partition  [NVMe disk, 459 GB]\n");

	/* No partition and no image. */
	machine_reset(NULL);
	start();
	choose("Choose what to start");
	open_list("System");
	expect_text("no system", screen(),
		    "# System\n"
		    "sub: An image is the whole system in one read-only file.\n"
		    "  = No system was found.\n");

	/* No data image, and a disk not read whole. */
	machine_reset(IMAGE_CFG);
	start();
	choose("Choose what to start");
	expect(choose("Data") == ZBL_MENU_LIST, "data asks first");
	zbl_menu_listed(&menu, 0);
	expect_text("unread", screen(),
		    "# Data\n"
		    "sub: Where an image keeps what you change.\n"
		    "  = No data image was found.\n"
		    "  = Some files could not be read.\n");

	/* A full list says that only the newest are shown. */
	machine_reset(PARTITION_CFG);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	for (index = 0; index < ZBL_BOOT_LIST_MAX + 5; index++) {
		memset(&item, 0, sizeof(item));
		snprintf(item.name, sizeof(item.name), "vmunix-%05u", index);
		item.size = 1 << 20;
		item.modified = index;
		item.place = 2;
		zbl_boot_list_add(&list, &item);
	}
	zbl_boot_list_sort(&list);
	start();
	choose("Choose what to start");
	open_list("Kernel");
	zbl_menu_page(&menu, &page);
	expect(page.rows == 1 + ZBL_BOOT_LIST_MAX + 1, "a group, the items and the line");
	screen();
	expect(strstr(screen_text, "  = Only the newest 1024 are shown.\n") != NULL, "truncated");
	press(ZBL_MENU_KEY_END);
	expect(strcmp(selected_name(), "vmunix-00005") == 0, "the oldest kept is last");
	snprintf(name, sizeof(name), "%s", "vmunix-01028");
	press(ZBL_MENU_KEY_HOME);
	expect(strcmp(selected_name(), name) == 0, "the newest first");
	type_text("010");
	zbl_menu_page(&menu, &page);
	expect(page.rows > 2, "narrowed");
}

/* Long names, paths and texts are cut and stay inside their rooms. */
static void
test_bounds(void)
{
	static char long_text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	static char disk[400];
	struct zbl_menu_page page;
	struct zbl_menu_row row;
	char name[64];
	char path[257];
	size_t used;
	size_t index;

	/* A kernel path of 255 bytes and a long rootpart= value, in a file of 4096 bytes. */
	memset(path, 'k', 255);
	path[255] = '\0';
	used = (size_t)snprintf(long_text, sizeof(long_text), "kernel=%s\nrootpart=", path);
	while (used < 700)
		long_text[used++] = 'r';
	long_text[used++] = '\n';
	while (used + 1600 < ZBL_KERN_CONFIG_FILE_MAX) {
		used += (size_t)snprintf(long_text + used, 16, "a%zu=", used);
		for (index = 0; index < 400; index++)
			long_text[used++] = 'x';
		long_text[used++] = '\n';
	}
	long_text[used] = '\0';
	machine_reset(long_text);
	memset(name, 'n', 63);
	name[63] = '\0';
	memset(disk, 'D', sizeof(disk) - 1);
	machine.disk = disk;
	add_partition(2, UINT64_MAX, ROOT_GUID);
	memcpy(name, "vmunix-", 7);
	add_item(name, 1, 1970, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	start();
	screen();
	expect(move_to("Start zedBSD") && press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_BOOT, "the long file is good");
	start();
	choose("Choose what to start");
	screen();
	zbl_menu_page(&menu, &page);
	for (index = 0; index < page.rows; index++) {
		zbl_menu_row(&menu, index, &row);
		expect(strlen(row.name) < ZBL_MENU_ROW_NAME_SIZE, "name fits");
		expect(strlen(row.detail) < ZBL_MENU_ROW_DETAIL_SIZE, "detail fits");
	}
	expect(strlen(page.line) <= ZBL_KERN_CONFIG_FILE_MAX, "line fits");
	zbl_menu_row(&menu, 1, &row);
	expect(strlen(row.detail) == ZBL_MENU_ROW_DETAIL_SIZE - 1 && strcmp(row.detail + 124, "...") == 0, "cut at the end");
	open_list("Kernel");
	screen();
	press(ZBL_MENU_KEY_ESCAPE);
	open_list("System");
	screen();

	/* A refusal longer than its room. */
	memset(long_text, 'z', 1000);
	long_text[1000] = '\0';
	zbl_menu_refuse(&menu, long_text);
	zbl_menu_page(&menu, &page);
	expect(strlen(page.warning) == ZBL_MENU_TEXT_SIZE - 1, "refusal cut");

	/* A row beyond the screen is empty. */
	zbl_menu_row(&menu, 100000, &row);
	expect(row.name[0] == '\0' && row.detail[0] == '\0', "beyond the screen");
}

/* A small generator, so that every run types the same keys. */
static uint32_t
random_number(uint32_t bound)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state % bound;
}

/* One of the machines the random group types on. */
static void
random_machine(unsigned which)
{
	static const char broken_boot0[] = "kernel=rootpart:/boot/vmunix\n" ROOT_LINE "boot0=UUID=0000-0000\n";

	switch (which) {
	case 0:
		machine_reset(PARTITION_CFG);
		break;
	case 1:
		machine_reset(IMAGE_CFG);
		break;
	case 2:
		machine_reset(NULL);
		break;
	case 3:
		machine_reset(broken_boot0);
		break;
	default:
		machine_reset("kernel=vmunix\nrootpart=PARTLABEL=zedBSD-root\nmenu.option=a b\n");
		break;
	}
	add_example();
	if (which != 2)
		add_partition(5, (uint64_t)100 << 30, OTHER_GUID);
	add_item("rootfs-UAT-33.img", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix-a:b", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	expect(zbl_config_load(&before_config, IMAGE_CFG, strlen(IMAGE_CFG)) == ZBL_CONFIG_OK, "load");
	machine.before = &before_config;
}

/* Random keys and seconds; whatever boots passes the parsers and is the saved or the made text. */
static void
test_random(void)
{
	static const char letters[] = "vmunix-UAT345rootfsdatb";
	struct zbl_config_report report;
	const struct zbl_config *result;
	struct zbl_menu_page page;
	struct zbl_menu_row row;
	enum zbl_menu_action action;
	uint32_t key;
	uint32_t round;
	unsigned boots = 0;
	unsigned lists = 0;
	int good = 1;

	random_state = RANDOM_SEED;
	random_machine(0);
	start();
	for (round = 0; round < RANDOM_KEYS; round++) {
		if (random_number(3000) == 0) {
			random_machine(random_number(5));
			start();
		}
		key = random_number(24);
		if (key < 8)
			action = press(ZBL_MENU_KEY_ENTER);
		else if (key < 11)
			action = press(ZBL_MENU_KEY_DOWN);
		else if (key < 13)
			action = press(ZBL_MENU_KEY_UP);
		else if (key == 13)
			action = press(ZBL_MENU_KEY_ESCAPE);
		else if (key == 14)
			action = press((enum zbl_menu_key_kind)(ZBL_MENU_KEY_LEFT + random_number(12)));
		else if (key < 18)
			action = type_char(letters[random_number(sizeof(letters) - 1)], random_number(8) == 0 ? ZBL_BOOT_OVERRIDE_KMSG : 0);
		else if (key == 18)
			action = zbl_menu_second(&menu);
		else
			action = press(ZBL_MENU_KEY_DOWN);

		if (action == ZBL_MENU_LIST) {
			zbl_menu_listed(&menu, random_number(2));
			lists++;
		}
		if (action == ZBL_MENU_BOOT) {
			boots++;
			result = zbl_menu_result(&menu);
			if (result == NULL || (result != machine.saved && result != &menu.made))
				good = 0;
			else if (!zbl_config_check(result->text, result->size, ZBL_CONFIG_FOR_BOOT, VOLUME_UUID, &workspace, &report))
				good = 0;
		}
		if (action == ZBL_MENU_LEAVE)
			start();

		/* The selection is a row or none. */
		zbl_menu_page(&menu, &page);
		if (page.selected > page.rows)
			good = 0;
		if (page.selected < page.rows) {
			zbl_menu_row(&menu, page.selected, &row);
			if (row.kind != ZBL_MENU_ROW_ITEM)
				good = 0;
		}
		if (page.rows != 0) {
			zbl_menu_row(&menu, random_number((uint32_t)page.rows), &row);
			if (strlen(row.name) >= ZBL_MENU_ROW_NAME_SIZE)
				good = 0;
		}
		if (!good)
			break;
	}
	expect(good, "random: every boot is sound");
	expect(boots > 200, "random: boots happen");
	expect(lists > 10, "random: lists happen");
}
