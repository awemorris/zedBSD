/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the boot menu's state (bootloader/common/boot-menu.c,
 * boot-menu-config.c, boot-menu-edits.c, boot-menu-options.c,
 * boot-menu-recovery.c and boot-menu-cli.c), linked with the configuration editor, the loader's two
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
#define SWAP_LINE_JOINED "swap0=PARTUUID=" SWAP_GUID " "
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

/* The text of the screen that saves, under its title, for each state of zedbsd.cfg. */
#define SAVE_SUB_GOOD "Written to zedbsd.cfg on the EFI partition. The file there now is kept as zedbsd.bak."
#define SAVE_SUB_ABSENT "Written to zedbsd.cfg on the EFI partition."
#define SAVE_SUB_REJECTED "Written to zedbsd.cfg on the EFI partition. The file there now cannot be used and is kept as zedbsd.bad."
#define SAVE_SUB_UNREADABLE "Written to zedbsd.cfg on the EFI partition. The file there now cannot be read."
#define SAVE_WARNING "If the system does not come up with the new settings, the next start uses the old ones."

/* The refusals of a line changed by hand. */
#define REFUSE_FORM "Write each option as name=value."
#define REFUSE_ROOM "There is no room for more options."
#define REFUSE_IMAGE "Choose an image with System and Data."
#define REFUSE_KERNEL "Choose the kernel of an image with Kernel."

/* The head of the warning about lines left out of the saved text. */
#define DROPPED_HEAD "Lines of zedbsd.cfg that cannot be used are left out: "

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
static void test_started(void);
static void test_list_states(void);
static void test_bounds(void);
static uint32_t random_number(uint32_t bound);
static void random_machine(unsigned which);
static void test_random(void);
static void expect_made(const char *what, const char *wanted);
static void open_options(const char *saved);
static const char *custom_detail(const char *name);
static const char *row_detail_of(const char *name);
static int row_checked(const char *name);
static const char *page_warning(void);
static void open_typing(void);
static void erase_typed(void);
static void type_and_enter(const char *text);
static void test_options_screen(void);
static void test_toggles(void);
static void test_turning(void);
static void test_typing(void);
static void test_typing_refusals(void);
static void test_order(void);
static void test_option_counts(void);
static void test_save(void);
static void test_edits_before(void);
static void test_broken(void);
static void test_refusal_first(void);
static void test_long_line(void);
static void expect_text_of(const char *what, const struct zbl_config *config, const char *wanted);
static void expect_special(const char *name, const char *wanted);
static void open_recovery(void);
static void open_cli(void);
static enum zbl_menu_action command(const char *line);
static enum zbl_menu_action expect_output(const char *line, const char *wanted);
static void test_recovery(void);
static void test_failed(void);
static void test_cli(void);
static void test_cli_many(void);
static void test_cli_room(void);
static void test_cli_equals_screens(void);
static void test_list_once(void);
static void test_others(void);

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
	test_started();
	test_list_states();
	test_bounds();
	test_options_screen();
	test_toggles();
	test_turning();
	test_typing();
	test_typing_refusals();
	test_order();
	test_option_counts();
	test_save();
	test_edits_before();
	test_broken();
	test_refusal_first();
	test_long_line();
	test_recovery();
	test_failed();
	test_cli();
	test_cli_many();
	test_cli_room();
	test_cli_equals_screens();
	test_list_once();
	test_others();
	test_random();
	printf("%d checks, %d failed\n", checks, failures);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

/* The other systems of the firmware: their row, their screen and what Enter asks. */
static void
test_others(void)
{
	static struct zbl_menu_other others[ZBL_MENU_OTHER_MAX];
	const struct zbl_menu_other *chosen;
	unsigned index;

	others[0].number = 3;
	strcpy(others[0].name, "Windows Boot Manager");
	others[0].kind = "";
	others[1].number = 1;
	strcpy(others[1].name, "UEFI: SanDisk Ultra, Partition 1");
	others[1].kind = "USB disk";
	others[2].number = 7;
	strcpy(others[2].name, "Onboard NIC (IPV4)");
	others[2].kind = "network";

	machine_reset(PARTITION_CFG);
	add_example();
	machine.others = others;
	machine.other_count = 3;
	start();
	expect(zbl_menu_other_chosen(&menu) == NULL, "nothing chosen yet");
	expect_text("main with others", screen(),
		    "# zedBSD\n"
		    "sub: Choose what to do. Nothing here changes the disk unless you save it.\n"
		    ">  Start zedBSD  [NVMe disk]\n"
		    "   Choose what to start  [kernel, system, options]\n"
		    "   Recovery  [repair without the installed system]\n"
		    "   Command line\n"
		    "  -\n"
		    "   Start another system  [restarts the machine]\n"
		    "   Firmware settings\n"
		    "   Restart\n"
		    "   Turn off\n"
		    "note: zedBSD starts in 60 seconds unless a key is pressed.\n");
	expect(choose("Start another system") == ZBL_MENU_DRAW, "to the others, reading no disk");
	expect_text("others", screen(),
		    "# Start another system\n"
		    "sub: The machine restarts and starts the one you choose, this time only.\n"
		    ">  Windows Boot Manager\n"
		    "   UEFI: SanDisk Ultra, Partition 1  [USB disk]\n"
		    "   Onboard NIC (IPV4)  [network]\n");
	expect(press(ZBL_MENU_KEY_DOWN) == ZBL_MENU_DRAW, "down");
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_START_OTHER, "Enter asks to start it at once");
	chosen = zbl_menu_other_chosen(&menu);
	expect(chosen == &others[1] && chosen->number == 1, "the second entry");

	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_DRAW, "back to main");
	expect(strcmp(selected_name(), "Start another system") == 0, "the same row stays selected");

	/* A refusal is shown on the screen of the entries. */
	expect(choose("Start another system") == ZBL_MENU_DRAW, "again");
	zbl_menu_refuse(&menu, "No.");
	expect_text("refused", screen(),
		    "# Start another system\n"
		    "sub: The machine restarts and starts the one you choose, this time only.\n"
		    ">  Windows Boot Manager\n"
		    "   UEFI: SanDisk Ultra, Partition 1  [USB disk]\n"
		    "   Onboard NIC (IPV4)  [network]\n"
		    "warning: No.\n");

	/* More than are kept: one line after the last, which cannot be taken. */
	for (index = 0; index < ZBL_MENU_OTHER_MAX; index++) {
		others[index].number = (uint16_t)index;
		snprintf(others[index].name, sizeof(others[index].name), "OS %u", index);
		others[index].kind = "";
	}
	machine_reset(PARTITION_CFG);
	machine.others = others;
	machine.other_count = ZBL_MENU_OTHER_MAX;
	machine.others_cut = 1;
	start();
	choose("Start another system");
	press(ZBL_MENU_KEY_END);
	expect(strcmp(selected_name(), "OS 31") == 0, "the last entry is the last row to take");
	expect(strstr(screen(), "  = Only the first 32 are shown.\n") != NULL, "the line that says some are left out");
	press(ZBL_MENU_KEY_DOWN);
	expect(strcmp(selected_name(), "OS 0") == 0, "down from the last goes to the first");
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
		if (row.kind == ZBL_MENU_ROW_TYPED) {
			APPEND("%c%c _%s_\n", index == page.selected ? '>' : ' ', row.off ? 'x' : ' ', row.name);
			continue;
		}
		if (row.kind == ZBL_MENU_ROW_TEXT) {
			APPEND("  | %s\n", row.name);
			continue;
		}
		APPEND("%c%c %s%s", index == page.selected ? '>' : ' ', row.off ? 'x' : ' ', marks[row.mark], row.name);
		if (row.detail[0] != '\0')
			APPEND("  [%s]", row.detail);
		if (row.turns)
			APPEND(" <->");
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
	if (page.space[0] != '\0')
		APPEND("space: %s\n", page.space);
	if (strcmp(page.enter, "choose") != 0)
		APPEND("enter: %s\n", page.enter);
	if (page.console)
		APPEND("console\n");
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

	/* The recovery and the command line, with nothing on the disk. */
	machine_reset(PARTITION_CFG);
	start();
	expect(choose("Recovery") == ZBL_MENU_LIST, "recovery");
	zbl_menu_listed(&menu, 1);
	expect_text("recovery", screen(),
		    "# Recovery\n"
		    "sub: Starts a system image from the EFI partition with a text console. The installed system is not used and stays as it is.\n"
		    "  = Image\n"
		    "  = No system was found.\n"
		    "warning: No system image on the EFI partition. Copy rootfs-VERSION.img, vmunix-VERSION and data.img to it.\n");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("Command line") == ZBL_MENU_DRAW, "cli");
	expect_text("cli", screen(),
		    "# Command line\n"
		    "sub: Everything the menu does, typed.\n"
		    "  | zedBSD boot loader. Type help for the commands.\n"
		    ">  _> _\n"
		    "enter: run\n"
		    "console\n");
	press(ZBL_MENU_KEY_ESCAPE);
	choose("Choose what to start");
	expect(choose("Options") == ZBL_MENU_DRAW, "options");
	expect_text("options", screen(),
		    "# Options\n"
		    "sub: Added to the ones zedbsd.cfg always has.\n"
		    "  = Built in\n"
		    ">  [ ] Show kernel messages  [kmsg=console]\n"
		    "   [ ] Text login, no desktop  [login=console]\n"
		    "   [ ] Stay on the error screen after a crash  [panic.action=halt]\n"
		    "   [ ] Detailed messages from  [kmsg.debug=none] <->\n"
		    "  = Other\n"
		    "   Type options  [name=value name=value]\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " swap0=PARTUUID=" SWAP_GUID " login=graphical\n"
		    "space: turn on or off\n");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(strcmp(selected_name(), "Options") == 0, "Options stays selected");
	expect(choose("Save and start") == ZBL_MENU_DRAW, "save screen");
	expect_text("save", screen(),
		    "# Save as the usual start?\n"
		    "sub: " SAVE_SUB_ABSENT "\n"
		    ">  Save and start\n"
		    "   Cancel\n"
		    "warning: " SAVE_WARNING "\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " swap0=PARTUUID=" SWAP_GUID " login=graphical\n");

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
		machine_reset(broken ? "#comment\n" : NULL);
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

/* Settings of one start: what an unchanged menu starts, and nothing else. */
static void
test_started(void)
{
	static const char once[] = "kernel=vmunix-UAT-34\nrootpart=PARTUUID=" ROOT_GUID "\n";
	static struct zbl_config once_config;
	struct zbl_menu_page page;
	struct zbl_menu_row row;
	unsigned call;

	expect(zbl_config_load(&once_config, once, strlen(once)) == ZBL_CONFIG_OK, "load once");
	for (call = 0; call < 2; call++) {
		/* With saved settings, and with none. */
		machine_reset(call == 0 ? PARTITION_CFG : NULL);
		add_example();
		machine.started = &once_config;
		start();
		zbl_menu_row(&menu, 0, &row);
		expect(!row.off, "Start zedBSD can be taken");
		expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_BOOT, "Start zedBSD boots");
		expect(zbl_menu_result(&menu) == &once_config, "the settings of one start");
		expect(menu.base.size == (call == 0 ? strlen(PARTITION_CFG) : 0U), "the base is the saved text");
		expect(menu.saved_good == (call == 0), "what is saved is judged by itself");

		/* The countdown goes to the same settings. */
		start();
		while (menu.seconds > 1U)
			zbl_menu_second(&menu);
		expect(zbl_menu_second(&menu) == ZBL_MENU_BOOT, "the sixtieth second boots");
		expect(zbl_menu_result(&menu) == &once_config, "the settings of one start after the wait");
	}

	/* An untouched failure restarts the machine when asked to; a key ends that for good. */
	for (call = 0; call < 2; call++) {
		start();
		zbl_menu_fail(&menu, "Why.", &once_config);
		expect(menu.seconds == 0U, "a failure counts nothing by itself");
		zbl_menu_restart_count(&menu);
		zbl_menu_page(&menu, &page);
		expect_text("restart", page.note, "This was a one-time start. The machine restarts with the usual settings in 60 seconds unless a key is pressed.");
		while (menu.seconds > 1U)
			expect(zbl_menu_second(&menu) != ZBL_MENU_RESTART, "not yet");
		if (call == 0) {
			expect(zbl_menu_second(&menu) == ZBL_MENU_RESTART, "the sixtieth second restarts");
			continue;
		}
		expect(press(ZBL_MENU_KEY_OTHER) == ZBL_MENU_DRAW, "the note goes away");
		zbl_menu_page(&menu, &page);
		expect(page.note[0] == '\0', "no note");
		expect(zbl_menu_second(&menu) == ZBL_MENU_NONE, "never again");
	}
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

/* Compares the whole text the menu made. */
static void
expect_made(const char *what, const char *wanted)
{
	static char got[ZBL_KERN_CONFIG_FILE_MAX + 1];

	memcpy(got, menu.made.text, menu.made.size);
	got[menu.made.size] = '\0';
	expect_text(what, got, wanted);
}

/* Starts over the example machine with a saved text and opens its options. */
static void
open_options(const char *saved)
{
	machine_reset(saved);
	add_example();
	start();
	choose("Choose what to start");
	choose("Options");
}

/* Gives the text at the right of a row of the shown screen. */
static const char *
row_detail_of(const char *name)
{
	static struct zbl_menu_row row;
	struct zbl_menu_page page;
	size_t index;

	zbl_menu_page(&menu, &page);
	for (index = 0; index < page.rows; index++) {
		zbl_menu_row(&menu, index, &row);
		if (strcmp(row.name, name) == 0)
			return row.detail;
	}
	expect(0, name);
	return "";
}

/* Reports whether a row of the shown screen has its box ticked. */
static int
row_checked(const char *name)
{
	struct zbl_menu_row row;
	struct zbl_menu_page page;
	size_t index;

	zbl_menu_page(&menu, &page);
	for (index = 0; index < page.rows; index++) {
		zbl_menu_row(&menu, index, &row);
		if (strcmp(row.name, name) == 0)
			return row.mark == ZBL_MENU_MARK_CHECK_ON;
	}
	expect(0, name);
	return 0;
}

/* Leaves a screen right under the choosing one and gives a row's right text there. */
static const char *
custom_detail(const char *name)
{
	static char detail[ZBL_MENU_ROW_DETAIL_SIZE];

	press(ZBL_MENU_KEY_ESCAPE);
	snprintf(detail, sizeof(detail), "%s", row_detail_of(name));
	return detail;
}

/* Gives the warning of the shown screen. */
static const char *
page_warning(void)
{
	static struct zbl_menu_page page;

	zbl_menu_page(&menu, &page);
	return page.warning;
}

/* Opens the screen that types options, from the options. */
static void
open_typing(void)
{
	struct zbl_menu_page page;

	choose("Type options");
	zbl_menu_page(&menu, &page);
	expect(strcmp(page.title, "Type options") == 0, "the screen that types");
}

/* Erases everything typed. */
static void
erase_typed(void)
{
	unsigned count;

	for (count = 0; count < 300; count++)
		press(ZBL_MENU_KEY_BACKSPACE);
}

/* Replaces what is typed by a text and presses Enter. */
static void
type_and_enter(const char *text)
{
	open_typing();
	erase_typed();
	type_text(text);
	press(ZBL_MENU_KEY_ENTER);
}

/* The options screen: the built-in rows, those of zedbsd.cfg and the row that types. */
static void
test_options_screen(void)
{
	static char long_text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	struct zbl_menu_page page;
	struct zbl_menu_row row;
	size_t used;
	unsigned index;

	/* The mock's example: two names zedbsd.cfg offers that the table knows. */
	open_options(PARTITION_CFG "menu.option=i915.start=manual\nmenu.option=cpuperf=off\n");
	expect_text("the mock's options", screen(),
		    "# Options\n"
		    "sub: Added to the ones zedbsd.cfg always has.\n"
		    "  = Built in\n"
		    ">  [ ] Show kernel messages  [kmsg=console]\n"
		    "   [ ] Text login, no desktop  [login=console]\n"
		    "   [ ] Stay on the error screen after a crash  [panic.action=halt]\n"
		    "   [ ] Detailed messages from  [kmsg.debug=none] <->\n"
		    "  = From zedbsd.cfg\n"
		    "   [ ] Do not start the Intel GPU driver  [i915.start=manual]\n"
		    "   [ ] Leave the CPU speed to the firmware  [cpuperf=off]\n"
		    "  = Other\n"
		    "   Type options  [name=value name=value]\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " " SWAP_LINE_JOINED "login=graphical\n"
		    "space: turn on or off\n");

	/* A name the table lacks, one that is built in, repeats and lines that are not name=value. */
	open_options(PARTITION_CFG "menu.option=xe.native=off\nmenu.option=kmsg=console\nmenu.option=i915.start=manual\n"
		     "menu.option=i915.start=manual\nmenu.option=login=multi\nmenu.option=novalue\nmenu.option=x=\n"
		     "menu.option==y\nmenu.wait=3\n");
	expect_text("the lines of zedbsd.cfg", screen(),
		    "# Options\n"
		    "sub: Added to the ones zedbsd.cfg always has.\n"
		    "  = Built in\n"
		    ">  [ ] Show kernel messages  [kmsg=console]\n"
		    "   [ ] Text login, no desktop  [login=console]\n"
		    "   [ ] Stay on the error screen after a crash  [panic.action=halt]\n"
		    "   [ ] Detailed messages from  [kmsg.debug=none] <->\n"
		    "  = From zedbsd.cfg\n"
		    "   [ ] xe.native=off\n"
		    "   [ ] Do not start the Intel GPU driver  [i915.start=manual]\n"
		    "   [ ] login=multi\n"
		    "  = Other\n"
		    "   Type options  [name=value name=value]\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " " SWAP_LINE_JOINED "login=graphical\n"
		    "space: turn on or off\n");

	/* Sixty lines. */
	used = (size_t)snprintf(long_text, sizeof(long_text), "%s", PARTITION_CFG);
	for (index = 0; index < 60; index++)
		used += (size_t)snprintf(long_text + used, sizeof(long_text) - used, "menu.option=a%02u=1\n", index);
	open_options(long_text);
	zbl_menu_page(&menu, &page);
	expect(page.rows == 1 + 4 + 1 + 60 + 1 + 1, "sixty rows of zedbsd.cfg");
	zbl_menu_row(&menu, 6, &row);
	expect(strcmp(row.name, "a00=1") == 0 && row.detail[0] == '\0', "the first of them");
	zbl_menu_row(&menu, 65, &row);
	expect(strcmp(row.name, "a59=1") == 0, "the last of them");
	press(ZBL_MENU_KEY_END);
	expect(strcmp(selected_name(), "Type options") == 0, "the last row types");
}

/* Turning a built-in row on and off over a base that lacks the name, holds the same value or holds another one. */
static void
test_toggles(void)
{
	/* The name is absent. */
	open_options(PARTITION_CFG);
	expect(choose("Show kernel messages") == ZBL_MENU_DRAW, "on");
	expect(row_checked("Show kernel messages"), "ticked");
	expect_made("the line added", PARTITION_CFG "kmsg=console\n");
	expect(choose("Show kernel messages") == ZBL_MENU_DRAW, "off");
	expect(!row_checked("Show kernel messages"), "not ticked");
	expect_made("back to the base", PARTITION_CFG);

	/* The base holds the same value: the row starts ticked. */
	open_options(PARTITION_CFG "kmsg=console\n");
	expect(row_checked("Show kernel messages"), "ticked by the base");
	choose("Show kernel messages");
	expect_made("the line taken out", PARTITION_CFG);
	expect(!row_checked("Show kernel messages"), "taken away");
	choose("Show kernel messages");
	expect_made("the line back", PARTITION_CFG "kmsg=console\n");
	expect(strcmp(custom_detail("Options"), "none added") == 0, "nothing is changed");

	/* The base holds another value. */
	open_options(PARTITION_CFG);
	choose("Text login, no desktop");
	expect(row_checked("Text login, no desktop"), "text login");
	expect_made("the value replaced", "kernel=rootpart:/boot/vmunix\n" ROOT_LINE SWAP_LINE "login=console\n");
	choose("Text login, no desktop");
	expect_made("the value back", PARTITION_CFG);

	/* Space does what Enter does. */
	open_options(PARTITION_CFG);
	move_to("Stay on the error screen after a crash");
	expect(type_char(' ', 0) == ZBL_MENU_DRAW, "space on");
	expect_made("space turned it on", PARTITION_CFG "panic.action=halt\n");
	expect(type_char(' ', ZBL_BOOT_OVERRIDE_KMSG) == ZBL_MENU_NONE, "ctrl space");
	expect(type_char(' ', 0) == ZBL_MENU_DRAW, "space off");
	expect_made("space turned it off", PARTITION_CFG);
	expect(type_char('a', 0) == ZBL_MENU_NONE, "a letter on the options");

	/* Rows that do not turn ignore the arrows. */
	expect(press(ZBL_MENU_KEY_LEFT) == ZBL_MENU_NONE, "left");
	expect(press(ZBL_MENU_KEY_RIGHT) == ZBL_MENU_NONE, "right");

	/* A row of zedbsd.cfg is turned the same way, and Start once boots it. */
	open_options(PARTITION_CFG "menu.option=cpuperf=off\n");
	choose("Leave the CPU speed to the firmware");
	press(ZBL_MENU_KEY_ESCAPE);
	expect_config("a row of zedbsd.cfg", PARTITION_CFG "menu.option=cpuperf=off\ncpuperf=off\n");
}

/* The row of the detailed messages turns through the classes. */
static void
test_turning(void)
{
	static const char *const names[6] = { "i915", "xe", "nvrtx", "amdrdna", "gpu", "all" };
	static const char odd[] = PARTITION_CFG "kmsg.debug=i915,boot\n";
	char wanted[512];
	char detail[64];
	unsigned index;

	open_options(PARTITION_CFG);
	move_to("Detailed messages from");
	for (index = 0; index < 6; index++) {
		expect(press(ZBL_MENU_KEY_RIGHT) == ZBL_MENU_DRAW, "right");
		snprintf(detail, sizeof(detail), "kmsg.debug=%s", names[index]);
		expect_text("right shows", row_detail_of("Detailed messages from"), detail);
		expect(row_checked("Detailed messages from"), "ticked");
		snprintf(wanted, sizeof(wanted), "%skmsg.debug=%s\n", PARTITION_CFG, names[index]);
		expect_made("right writes", wanted);
	}
	press(ZBL_MENU_KEY_RIGHT);
	expect_text("right to none", row_detail_of("Detailed messages from"), "kmsg.debug=none");
	expect(!row_checked("Detailed messages from"), "none is not ticked");
	expect_made("right round", PARTITION_CFG);
	for (index = 6; index > 0; index--) {
		press(ZBL_MENU_KEY_LEFT);
		snprintf(detail, sizeof(detail), "kmsg.debug=%s", names[index - 1]);
		expect_text("left shows", row_detail_of("Detailed messages from"), detail);
		snprintf(wanted, sizeof(wanted), "%skmsg.debug=%s\n", PARTITION_CFG, names[index - 1]);
		expect_made("left writes", wanted);
	}
	press(ZBL_MENU_KEY_LEFT);
	expect_made("left round", PARTITION_CFG);
	press(ZBL_MENU_KEY_ENTER);
	expect_made("enter turns right", PARTITION_CFG "kmsg.debug=i915\n");
	type_char(' ', 0);
	expect_made("space turns right", PARTITION_CFG "kmsg.debug=xe\n");

	/* A value that is not of the list is shown; right goes to none, left to all. */
	open_options(odd);
	expect_text("a value of its own", row_detail_of("Detailed messages from"), "kmsg.debug=i915,boot");
	move_to("Detailed messages from");
	expect(row_checked("Detailed messages from"), "it is ticked");
	press(ZBL_MENU_KEY_RIGHT);
	expect_made("to none", PARTITION_CFG);
	press(ZBL_MENU_KEY_RIGHT);
	expect_made("then i915", PARTITION_CFG "kmsg.debug=i915\n");
	open_options(odd);
	move_to("Detailed messages from");
	press(ZBL_MENU_KEY_LEFT);
	expect_made("to all", PARTITION_CFG "kmsg.debug=all\n");

	/* A base that names a class of the list is not changed by going there and back. */
	open_options(PARTITION_CFG "kmsg.debug=xe\n");
	move_to("Detailed messages from");
	press(ZBL_MENU_KEY_RIGHT);
	press(ZBL_MENU_KEY_LEFT);
	expect_made("there and back", PARTITION_CFG "kmsg.debug=xe\n");
	expect(strcmp(custom_detail("Options"), "none added") == 0, "no record stays");
}

/* Typing options: opening again, fewer, none, Escape, the rows already there and a long line. */
static void
test_typing(void)
{
	static char long_line[300];
	static char wanted[ZBL_KERN_CONFIG_FILE_MAX + 1];
	struct zbl_menu_row row;
	struct zbl_menu_page page;
	unsigned index;

	open_options(PARTITION_CFG);
	choose("Type options");
	expect_text("nothing typed", screen(),
		    "# Type options\n"
		    "sub: One or more of name=value, with a blank between them.\n"
		    ">  __\n"
		    "line: Example: xe.native=off display.mode=1920x1080\n"
		    "enter: keep\n");
	type_text("xe.native=off display.mode=1920x1080");
	expect_text("typed", screen(),
		    "# Type options\n"
		    "sub: One or more of name=value, with a blank between them.\n"
		    ">  _xe.native=off display.mode=1920x1080_\n"
		    "line: Example: xe.native=off display.mode=1920x1080\n"
		    "enter: keep\n");
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_DRAW, "enter");
	zbl_menu_page(&menu, &page);
	expect(strcmp(page.title, "Options") == 0 && strcmp(selected_name(), "Type options") == 0, "back on the options");
	expect_text("shown at the right", row_detail_of("Type options"), "xe.native=off display.mode=1920x1080");
	expect_made("two typed", PARTITION_CFG "xe.native=off\ndisplay.mode=1920x1080\n");

	/* Opened again it holds the same; then one is taken back. */
	open_typing();
	zbl_menu_row(&menu, 0, &row);
	expect_text("the same text", row.name, "xe.native=off display.mode=1920x1080");
	for (index = 0; index < strlen(" display.mode=1920x1080"); index++)
		press(ZBL_MENU_KEY_BACKSPACE);
	press(ZBL_MENU_KEY_ENTER);
	expect_made("one typed", PARTITION_CFG "xe.native=off\n");

	/* Escape throws away. */
	open_typing();
	type_text(" a=1");
	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_DRAW, "escape");
	zbl_menu_page(&menu, &page);
	expect(strcmp(page.title, "Options") == 0, "back without keeping");
	expect_made("escape keeps nothing", PARTITION_CFG "xe.native=off\n");

	/* Empty takes them all. */
	type_and_enter("");
	expect_made("none typed", PARTITION_CFG);
	expect_text("nothing at the right", row_detail_of("Type options"), "name=value name=value");

	/* A letter with Ctrl or Alt is not text. */
	open_typing();
	expect(type_char('x', ZBL_BOOT_OVERRIDE_KMSG) == ZBL_MENU_NONE, "ctrl letter");
	expect(type_char('x', ZBL_BOOT_OVERRIDE_ALT) == ZBL_MENU_NONE, "alt letter");
	expect(press(ZBL_MENU_KEY_BACKSPACE) == ZBL_MENU_NONE, "nothing to erase");
	press(ZBL_MENU_KEY_ESCAPE);

	/* The later of two of a name wins, extra blanks do not matter. */
	type_and_enter("  a=1   a=2  ");
	expect_made("the later", PARTITION_CFG "a=2\n");
	expect_text("one left", row_detail_of("Type options"), "a=2");

	/* A row of the options typed is ticked and leaves the typed text. */
	type_and_enter("login=console kmsg.debug=xe");
	expect(row_checked("Text login, no desktop"), "ticked by typing");
	expect(row_checked("Detailed messages from"), "the class");
	expect_text("its value", row_detail_of("Detailed messages from"), "kmsg.debug=xe");
	expect_text("not on the typed side", row_detail_of("Type options"), "name=value name=value");

	/* A value of its own for the classes stays on the typed side as well. */
	open_options(PARTITION_CFG);
	type_and_enter("kmsg.debug=i915,boot");
	expect_text("shown by the row", row_detail_of("Detailed messages from"), "kmsg.debug=i915,boot");
	expect_text("and kept as typed", row_detail_of("Type options"), "kmsg.debug=i915,boot");

	/* At most 255 characters; a long line shows its end. */
	open_options(PARTITION_CFG);
	open_typing();
	memset(long_line, 0, sizeof(long_line));
	memcpy(long_line, "a=", 2);
	memset(long_line + 2, 'b', 250);
	memcpy(long_line + 252, "END", 3);
	type_text(long_line);
	type_text("zzz");
	expect(menu.typed_length == 255, "255 characters");
	zbl_menu_row(&menu, 0, &row);
	expect(strlen(row.name) == ZBL_MENU_ROW_NAME_SIZE - 1, "the row is full");
	expect(strncmp(row.name, "...", 3) == 0 && strcmp(row.name + strlen(row.name) - 3, "END") == 0, "the end is shown");
	press(ZBL_MENU_KEY_ENTER);
	snprintf(wanted, sizeof(wanted), "%s%s\n", PARTITION_CFG, long_line);
	expect_made("a long line kept", wanted);
}

/* The refusals; nothing of the typed text is kept when one of its parts is refused. */
static void
test_typing_refusals(void)
{
	static const struct {
		const char *typed;
		const char *warning;
	} cases[] = {
		{ "abc", REFUSE_FORM },
		{ "=x", REFUSE_FORM },
		{ "x=", REFUSE_FORM },
		{ "a=1 bad", REFUSE_FORM },
		{ "a=\"b\"", "This option cannot be written: bad-value." },
		{ "a#=1", "This option cannot be written: bad-name." },
		{ "overlay-root=boot0:x.img", REFUSE_IMAGE },
		{ "a=1 overlay-data=x.img", REFUSE_IMAGE },
	};
	static char long_text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	struct zbl_menu_row row;
	struct zbl_menu_page page;
	size_t used;
	unsigned index;
	unsigned count;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		open_options(PARTITION_CFG);
		open_typing();
		type_text(cases[index].typed);
		expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_DRAW, "refused");
		zbl_menu_page(&menu, &page);
		expect(strcmp(page.title, "Type options") == 0, "stays");
		expect_text("the reason", page.warning, cases[index].warning);
		expect_made("nothing added", PARTITION_CFG);
		zbl_menu_row(&menu, 0, &row);
		expect_text("the text stays", row.name, cases[index].typed);
		press(ZBL_MENU_KEY_OTHER);
		expect(page_warning()[0] == '\0', "gone with the next key");
	}

	/* The old ones stay when the new ones are refused. */
	open_options(PARTITION_CFG);
	type_and_enter("a=1 b=2");
	open_typing();
	erase_typed();
	type_text("c=3 d");
	press(ZBL_MENU_KEY_ENTER);
	expect_made("the old ones stay", PARTITION_CFG "a=1\nb=2\n");
	press(ZBL_MENU_KEY_ESCAPE);
	expect_text("the old text", row_detail_of("Type options"), "a=1 b=2");

	/* kernel= and rootpart= of an image are chosen with Kernel. */
	open_options(IMAGE_CFG);
	open_typing();
	type_text("kernel=vmunix");
	press(ZBL_MENU_KEY_ENTER);
	expect_text("kernel of an image", page_warning(), REFUSE_KERNEL);
	erase_typed();
	type_text("rootpart=PARTUUID=" ROOT_GUID);
	press(ZBL_MENU_KEY_ENTER);
	expect_text("partition of an image", page_warning(), REFUSE_KERNEL);
	expect_made("the image unchanged", IMAGE_CFG);

	/* A value longer than a line, offered by zedbsd.cfg. */
	used = (size_t)snprintf(long_text, sizeof(long_text), "%smenu.option=a=", PARTITION_CFG);
	memset(long_text + used, 'x', 600);
	used += 600;
	snprintf(long_text + used, sizeof(long_text) - used, "\n");
	open_options(long_text);
	press(ZBL_MENU_KEY_END);
	press(ZBL_MENU_KEY_UP);
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_DRAW, "refused");
	expect_text("too long", page_warning(), "This option cannot be written: line-too-long.");

	/* The room of the records: each is "aNN=" and forty x, so twenty-two fit in 1024 bytes. */
	used = (size_t)snprintf(long_text, sizeof(long_text), "%s", PARTITION_CFG);
	for (index = 0; index < 30; index++) {
		used += (size_t)snprintf(long_text + used, sizeof(long_text) - used, "menu.option=a%02u=", index);
		memset(long_text + used, 'x', 40);
		used += 40;
		used += (size_t)snprintf(long_text + used, sizeof(long_text) - used, "\n");
	}
	open_options(long_text);
	move_to("Detailed messages from");
	press(ZBL_MENU_KEY_DOWN);
	for (count = 0; count < 23; count++) {
		press(ZBL_MENU_KEY_ENTER);
		if (count < 22) {
			expect(page_warning()[0] == '\0', "fits");
			press(ZBL_MENU_KEY_DOWN);
		}
	}
	expect_text("no room", page_warning(), REFUSE_ROOM);
	expect_text("twenty-two added", custom_detail("Options"), "22 added");
}

/* The order of ticking and typing, and choosing the kernel or system forgetting what was typed. */
static void
test_order(void)
{
	static const char fat[] = "kernel=vmunix\n" ROOT_LINE;

	/* Ticked then typed, typed then ticked. */
	open_options(PARTITION_CFG);
	choose("Show kernel messages");
	type_and_enter("a=1");
	expect_made("tick then type", PARTITION_CFG "kmsg=console\na=1\n");
	expect_text("only the typed", row_detail_of("Type options"), "a=1");
	choose("Show kernel messages");
	expect_made("tick taken back", PARTITION_CFG "a=1\n");
	type_and_enter("a=1 login=multi");
	choose("Text login, no desktop");
	expect_made("typed then ticked", "kernel=rootpart:/boot/vmunix\n" ROOT_LINE SWAP_LINE "login=console\na=1\n");
	expect_text("the typed one replaced", row_detail_of("Type options"), "a=1");

	/* A typed kernel is forgotten by choosing a kernel. */
	open_options(PARTITION_CFG);
	type_and_enter("kernel=rootpart:/boot/a/vmunix");
	expect_made("typed kernel", "kernel=rootpart:/boot/a/vmunix\n" ROOT_LINE SWAP_LINE "login=graphical\n");
	press(ZBL_MENU_KEY_ESCAPE);
	expect_text("its name", row_detail_of("Kernel"), "vmunix");
	open_list("Kernel");
	choose("vmunix.old");
	expect_text("none left", row_detail_of("Options"), "none added");
	expect_made("the chosen kernel", "kernel=rootpart:/boot/vmunix.old\n" ROOT_LINE SWAP_LINE "login=graphical\n");

	/* And by choosing a system. */
	choose("Options");
	type_and_enter("kernel=rootpart:/boot/a/vmunix");
	press(ZBL_MENU_KEY_ESCAPE);
	open_list("System");
	choose("rootfs-UAT-35.img");
	expect_made("an image drops the typed kernel", IMAGE_CFG);
	expect_text("none added", row_detail_of("Options"), "none added");

	/* Even the system already in place. */
	open_options(PARTITION_CFG);
	type_and_enter("kernel=rootpart:/boot/a/vmunix");
	press(ZBL_MENU_KEY_ESCAPE);
	open_list("System");
	choose("zedBSD partition");
	expect_made("the same system drops it too", PARTITION_CFG);

	/* A typed rootpart= that is no partition of the disk. */
	open_options(PARTITION_CFG);
	type_and_enter("rootpart=PARTLABEL=zz");
	press(ZBL_MENU_KEY_ESCAPE);
	expect_text("another value", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    "   Kernel  [vmunix]\n"
		    "   System  [PARTLABEL=zz]\n"
		    " x Data  [in the partition]\n"
		    ">  Options  [1 added]\n"
		    "  -\n"
		    " x Start once\n"
		    " x Save and start  [becomes the usual start]\n"
		    "warning: These settings cannot be used: rootpart= is not PARTUUID=.\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTLABEL=zz " SWAP_LINE_JOINED "login=graphical\n");

	/* A typed rootpart= that names another partition marks it on the list. */
	machine_reset(fat);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_partition(5, (uint64_t)100 << 30, OTHER_GUID);
	start();
	choose("Choose what to start");
	choose("Options");
	type_and_enter("rootpart=PARTUUID=" OTHER_GUID);
	expect_made("the other partition", "kernel=vmunix\nrootpart=PARTUUID=" OTHER_GUID "\n");
	press(ZBL_MENU_KEY_ESCAPE);
	expect_text("its name", row_detail_of("System"), "zedBSD partition 5");
	open_list("System");
	expect(strcmp(selected_name(), "zedBSD partition 5") == 0, "marked");
	choose("zedBSD partition 2");
	expect_made("chosen over the typed", fat);
}

/* The four forms of the count of changed lines. */
static void
test_option_counts(void)
{
	open_options(PARTITION_CFG "kmsg=console\n");
	expect_text("none", custom_detail("Options"), "none added");
	choose("Options");
	type_and_enter("a=1 b=2");
	expect_text("added", custom_detail("Options"), "2 added");
	choose("Options");
	choose("Show kernel messages");
	expect_text("both", custom_detail("Options"), "2 added, 1 taken away");
	choose("Options");
	type_and_enter("");
	expect_text("taken", custom_detail("Options"), "1 taken away");
}

/* The screen that saves, its lines under the title and what it asks of the loader. */
static void
test_save(void)
{
	static const struct {
		enum zbl_boot_file_state usual;
		const char *sub;
	} cases[] = {
		{ ZBL_BOOT_FILE_GOOD, SAVE_SUB_GOOD },
		{ ZBL_BOOT_FILE_ABSENT, SAVE_SUB_ABSENT },
		{ ZBL_BOOT_FILE_REJECTED, SAVE_SUB_REJECTED },
		{ ZBL_BOOT_FILE_UNREADABLE, SAVE_SUB_UNREADABLE },
	};
	const struct zbl_config *result;
	struct zbl_menu_page page;
	static char got[ZBL_KERN_CONFIG_FILE_MAX + 1];
	unsigned index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		machine_reset(PARTITION_CFG);
		add_example();
		machine.usual = cases[index].usual;
		start();
		choose("Choose what to start");
		choose("Save and start");
		zbl_menu_page(&menu, &page);
		expect_text("under the title", page.sub, cases[index].sub);
		expect_text("the warning", page.warning, SAVE_WARNING);
		expect(page.console == 0, "not a command line");
	}

	/* The whole screen, then saving. */
	open_options(PARTITION_CFG);
	machine.usual = ZBL_BOOT_FILE_GOOD;
	choose("Show kernel messages");
	press(ZBL_MENU_KEY_ESCAPE);
	choose("Save and start");
	expect_text("the save screen", screen(),
		    "# Save as the usual start?\n"
		    "sub: " SAVE_SUB_GOOD "\n"
		    ">  Save and start\n"
		    "   Cancel\n"
		    "warning: " SAVE_WARNING "\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " " SWAP_LINE_JOINED "login=graphical kmsg=console\n");
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_SAVE_AND_BOOT, "save and boot");
	result = zbl_menu_result(&menu);
	expect(result == &menu.made, "the made text");
	if (result != NULL) {
		memcpy(got, result->text, result->size);
		got[result->size] = '\0';
		expect_text("saved text", got, PARTITION_CFG "kmsg=console\n");
		expect(zbl_config_check(result->text, result->size, ZBL_CONFIG_FOR_SAVE, VOLUME_UUID, &workspace, &(struct zbl_config_report){0, 0, 0}), "it can be saved");
	}

	/* A refusal of the loader shows here until the next key. */
	zbl_menu_refuse(&menu, "The settings could not be saved.");
	expect_text("refused", page_warning(), "The settings could not be saved.");
	press(ZBL_MENU_KEY_OTHER);
	expect_text("back to the warning", page_warning(), SAVE_WARNING);

	/* A machine that cannot save. */
	machine.may_save = 0;
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "off");
	machine.may_save = 1;

	/* Cancel goes back to the row. */
	expect(choose("Cancel") == ZBL_MENU_DRAW, "cancel");
	zbl_menu_page(&menu, &page);
	expect(strcmp(page.title, "Choose what to start") == 0 && strcmp(selected_name(), "Save and start") == 0, "back on Save and start");
}

/* Taking the settings before forgets the lines changed by hand and the lines left out. */
static void
test_edits_before(void)
{
	static const char before_text[] = "kernel=rootpart:/boot/vmunix.old\n" ROOT_LINE;

	machine_reset(PARTITION_CFG "#old\n");
	add_example();
	expect(zbl_config_load(&before_config, before_text, strlen(before_text)) == ZBL_CONFIG_OK, "load");
	machine.before = &before_config;
	start();
	choose("Choose what to start");
	choose("Options");
	choose("Show kernel messages");
	press(ZBL_MENU_KEY_ESCAPE);
	press(ZBL_MENU_KEY_ESCAPE);
	choose("Choose what to start");
	expect(choose("Start with the settings before") == ZBL_MENU_DRAW, "taken");
	expect_text("no count", row_detail_of("Options"), "none added");
	expect_text("no warning of lines", page_warning(), "");
	expect_made("the text before", before_text);
	choose("Options");
	expect(!row_checked("Show kernel messages"), "forgotten");
	choose("Show kernel messages");
	expect_made("a tick over the new base", "kernel=rootpart:/boot/vmunix.old\n" ROOT_LINE "kmsg=console\n");
}

/* A saved text the loader would not boot keeps the lines that can be used. */
static void
test_broken(void)
{
	static const char one[] = "kernel=rootpart:/boot/vmunix\n" ROOT_LINE "#old\n" SWAP_LINE "login=graphical\n";
	static const char three[] = "#a\nkernel=rootpart:/boot/vmunix\n#b\n" ROOT_LINE "#c\n" SWAP_LINE "login=graphical\n";
	static const char ten[] = "#0\n#1\n#2\n#3\n#4\n#5\n#6\n#7\n#8\n#9\n" PARTITION_CFG;
	static const char blank[] = "kernel=rootpart:/boot/vmunix\n" ROOT_LINE "login=graphical \n";
	static const char twice[] = "kernel=rootpart:/boot/vmunix\nkernel=rootpart:/boot/vmunix.old\n" ROOT_LINE SWAP_LINE "login=graphical\n";
	static const char no_kernel[] = ROOT_LINE SWAP_LINE "login=graphical\n";
	static const char garbage[] = "\x01\x02\x03\n\xff\xfe\n\x80\x81\n";
	static const struct {
		const char *saved;
		const char *left;
		const char *numbers;
	} cases[] = {
		{ one, PARTITION_CFG, "3." },
		{ three, PARTITION_CFG, "1, 3, 5." },
		{ ten, PARTITION_CFG, "1, 2, 3, 4, 5, 6, 7, 8 and more." },
		{ blank, "kernel=rootpart:/boot/vmunix\n" ROOT_LINE, "3." },
		{ twice, PARTITION_CFG, "2." },
	};
	static char long_text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	static char wanted[ZBL_KERN_CONFIG_FILE_MAX + 1];
	char warning[ZBL_MENU_TEXT_SIZE];
	struct zbl_menu_page page;
	size_t used;
	unsigned index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		machine_reset(cases[index].saved);
		add_example();
		start();
		expect(move_to("Start zedBSD") && press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "Start zedBSD is off");
		expect(zbl_menu_second(&menu) == ZBL_MENU_NONE, "no countdown");
		choose("Choose what to start");
		snprintf(warning, sizeof(warning), "%s%s", DROPPED_HEAD, cases[index].numbers);
		expect_text("left out", page_warning(), warning);
		expect_made("what is left", cases[index].left);
		choose("Save and start");
		expect_text("on the save screen", page_warning(), warning);
	}

	/* The whole screen of one. */
	machine_reset(one);
	add_example();
	start();
	choose("Choose what to start");
	expect_text("one line left out", screen(),
		    "# Choose what to start\n"
		    "sub: Start once keeps the saved settings as they are.\n"
		    ">  Kernel  [vmunix]\n"
		    "   System  [zedBSD partition]\n"
		    " x Data  [in the partition]\n"
		    "   Options  [none added]\n"
		    "  -\n"
		    "   Start once\n"
		    "   Save and start  [becomes the usual start]\n"
		    "warning: " DROPPED_HEAD "3.\n"
		    "line: kernel=rootpart:/boot/vmunix rootpart=PARTUUID=" ROOT_GUID " " SWAP_LINE_JOINED "login=graphical\n");
	open_list("Kernel");
	choose("vmunix.old");
	expect_made("edits work on what is left", "kernel=rootpart:/boot/vmunix.old\n" ROOT_LINE SWAP_LINE "login=graphical\n");

	/* A missing kernel= names no line; choosing a kernel cures it. */
	machine_reset(no_kernel);
	add_example();
	start();
	choose("Choose what to start");
	expect_text("missing kernel", page_warning(), "These settings cannot be used: missing-kernel.");
	expect_made("kept whole", no_kernel);
	open_list("Kernel");
	choose("vmunix");
	expect_text("cured", page_warning(), "");
	expect_made("with a kernel", ROOT_LINE SWAP_LINE "login=graphical\nkernel=rootpart:/boot/vmunix\n");

	/* Bytes that mean nothing all go, and the first partition is chosen. */
	machine_reset(garbage);
	add_example();
	start();
	choose("Choose what to start");
	expect_text("all left out", page_warning(), DROPPED_HEAD "1, 2, 3.");
	expect_made("an empty text filled", "rootpart=PARTUUID=" ROOT_GUID "\nkernel=rootpart:/boot/vmunix\n");
	open_list("Kernel");
	choose("vmunix.old");
	expect_made("a kernel chosen", "rootpart=PARTUUID=" ROOT_GUID "\nkernel=rootpart:/boot/vmunix.old\n");

	/* A file of 4096 bytes: its last line is too long. */
	used = (size_t)snprintf(long_text, sizeof(long_text), "%s", PARTITION_CFG);
	memset(long_text + used, '#', ZBL_KERN_CONFIG_FILE_MAX - used);
	long_text[ZBL_KERN_CONFIG_FILE_MAX] = '\0';
	machine_reset(long_text);
	add_example();
	start();
	choose("Choose what to start");
	expect_text("the long line", page_warning(), DROPPED_HEAD "5.");
	expect_made("without it", PARTITION_CFG);

	/* Seventy lines beyond the four: lines 65 to 74 of the file go. */
	used = (size_t)snprintf(long_text, sizeof(long_text), "%s", PARTITION_CFG);
	for (index = 0; index < 70; index++)
		used += (size_t)snprintf(long_text + used, sizeof(long_text) - used, "a%u=1\n", index);
	machine_reset(long_text);
	add_example();
	start();
	choose("Choose what to start");
	expect_text("too many lines", page_warning(), DROPPED_HEAD "65, 66, 67, 68, 69, 70, 71, 72 and more.");
	used = (size_t)snprintf(wanted, sizeof(wanted), "%s", PARTITION_CFG);
	for (index = 0; index < 60; index++)
		used += (size_t)snprintf(wanted + used, sizeof(wanted) - used, "a%u=1\n", index);
	expect_made("sixty-four lines", wanted);

	/* Two hundred bad lines: sixty-four go and the rest stays unusable. */
	for (index = 0; index < 200; index++)
		memcpy(long_text + index * 2, "#\n", 2);
	long_text[400] = '\0';
	machine_reset(long_text);
	add_example();
	start();
	choose("Choose what to start");
	expect_text("still unusable", page_warning(), "These settings cannot be written: too-many-lines.");
	expect(menu.base.size == (200 - 64) * 2, "sixty-four were taken out");
	expect_cannot_start("still unusable");

	/* A saved text beyond the bound counts as none. */
	machine_reset(PARTITION_CFG);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	saved_config.size = ZBL_KERN_CONFIG_FILE_MAX + 1;
	expect(zbl_config_load(&before_config, PARTITION_CFG "a=1\n", strlen(PARTITION_CFG "a=1\n")) == ZBL_CONFIG_OK, "load");
	before_config.size = ZBL_KERN_CONFIG_FILE_MAX + 1;
	machine.before = &before_config;
	start();
	expect(move_to("Start zedBSD") && press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "nothing to start");
	choose("Choose what to start");
	zbl_menu_page(&menu, &page);
	expect(page.rows == 7 && page.warning[0] == '\0', "no row for the settings before and no warning");
	expect_made("the first partition", "rootpart=PARTUUID=" ROOT_GUID "\nkernel=rootpart:/boot/vmunix\n");
}

/* A refusal stands before a warning that stops a save. */
static void
test_refusal_first(void)
{
	machine_reset(PARTITION_CFG "menu.option=a b\n");
	start();
	choose("Choose what to start");
	zbl_menu_refuse(&menu, "The kernel could not be read.");
	expect_text("the refusal first", page_warning(), "The kernel could not be read.");
	press(ZBL_MENU_KEY_OTHER);
	expect_text("then the warning", page_warning(), "These settings can be used once but not saved: invalid-character.");
}

/* The line of a file of 4096 bytes keeps its last byte; only the command line is one. */
static void
test_long_line(void)
{
	static char long_text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	struct zbl_menu_page page;
	size_t used;
	unsigned index;

	used = 0;
	for (index = 0; index < 9; index++) {
		used += (size_t)snprintf(long_text + used, sizeof(long_text) - used, "a%u=", index);
		memset(long_text + used, 'x', 450);
		used += 450;
		long_text[used++] = '\n';
	}
	used += (size_t)snprintf(long_text + used, sizeof(long_text) - used, "b=");
	memset(long_text + used, 'y', ZBL_KERN_CONFIG_FILE_MAX - 1 - used);
	long_text[ZBL_KERN_CONFIG_FILE_MAX - 1] = 'Z';
	long_text[ZBL_KERN_CONFIG_FILE_MAX] = '\0';
	expect(strlen(long_text) == ZBL_KERN_CONFIG_FILE_MAX, "a text of 4096 bytes");
	machine_reset(long_text);
	start();
	choose("Choose what to start");
	zbl_menu_page(&menu, &page);
	expect(strlen(page.line) == ZBL_KERN_CONFIG_FILE_MAX, "every byte of the line");
	expect(page.line[ZBL_KERN_CONFIG_FILE_MAX - 1] == 'Z', "the last byte");
	expect(page.console == 0, "not a command line");
	press(ZBL_MENU_KEY_ESCAPE);
	choose("Command line");
	zbl_menu_page(&menu, &page);
	expect(page.console == 1, "the command line");
}

/* The line under the title of a recovery and of the command line. */
#define RECOVERY_SUB "sub: Starts a system image from the EFI partition with a text console. The installed system is not used and stays as it is.\n"
#define CLI_HEAD "# Command line\nsub: Everything the menu does, typed.\n"
#define GREETING "zedBSD boot loader. Type help for the commands."

/* What a recovery of the given version and data image boots. */
#define RECOVERY_CFG(version, data) \
	"kernel=vmunix-" version "\n" \
	"overlay-root=boot0:rootfs-" version ".img\n" \
	"overlay-data=boot0:" data "\n" \
	"login=console\n" \
	"kmsg=console\n" \
	"init=/bin/sh\n"

/* The reason a failed start gives in these tests. */
#define REASON "The kernel /boot/vmunix was not found on the zedBSD partition."

/* The partition's configuration that boots the kernel before. */
#define OLD_CFG "kernel=rootpart:/boot/vmunix.old\n" ROOT_LINE SWAP_LINE "login=graphical\n"

/* The help the command line writes. */
#define HELP_TEXT \
	"show            what would be started\n" \
	"ls [PART]       kernels and images\n" \
	"kernel NAME     choose the kernel\n" \
	"system NAME     choose the system image, or partition [N]\n" \
	"data NAME       choose the data image\n" \
	"set NAME=VALUE  add an option\n" \
	"unset NAME      take an option away\n" \
	"before          take the settings before\n" \
	"boot            start once\n" \
	"save            save as the usual start\n" \
	"menu            back to the menu\n"

/* Compares the whole text of a configuration. */
static void
expect_text_of(const char *what, const struct zbl_config *config, const char *wanted)
{
	static char got[ZBL_KERN_CONFIG_FILE_MAX + 1];
	struct zbl_config_report report;

	expect(config != NULL, what);
	if (config == NULL)
		return;
	memcpy(got, config->text, config->size);
	got[config->size] = '\0';
	expect_text(what, got, wanted);
	expect(zbl_config_check(config->text, config->size, ZBL_CONFIG_FOR_BOOT, VOLUME_UUID, &workspace, &report), what);
}

/* Takes the row of that name and checks that it boots the text of a recovery or of the kernel before. */
static void
expect_special(const char *name, const char *wanted)
{
	expect(choose(name) == ZBL_MENU_BOOT, name);
	expect(zbl_menu_result(&menu) == &menu.special, name);
	expect_text_of(name, zbl_menu_result(&menu), wanted);
}

/* Opens the recovery from the main screen, reading the disk when asked to. */
static void
open_recovery(void)
{
	if (choose("Recovery") == ZBL_MENU_LIST)
		zbl_menu_listed(&menu, 1);
}

/* Opens the command line from the main screen, reading the disk when asked to. */
static void
open_cli(void)
{
	if (choose("Command line") == ZBL_MENU_LIST)
		zbl_menu_listed(&menu, 1);
}

/* Types a command and Enter. */
static enum zbl_menu_action
command(const char *line)
{
	type_text(line);
	return press(ZBL_MENU_KEY_ENTER);
}

/* Types a command and compares what it adds to the output. */
static enum zbl_menu_action
expect_output(const char *line, const char *wanted)
{
	static char got[ZBL_MENU_LOG_SIZE + 1];
	enum zbl_menu_action action;
	size_t before;
	size_t added;

	before = menu.log_length;
	action = command(line);
	added = menu.log_length - before;
	memcpy(got, menu.log + before, added);
	got[added] = '\0';
	expect_text(line, got, wanted);
	return action;
}

/* The images a recovery offers, the data it takes and the text it boots. */
static void
test_recovery(void)
{
	struct zbl_menu_page page;

	/* The example's two images, and nothing before the disk is read. */
	machine_reset(PARTITION_CFG);
	add_example();
	start();
	expect(choose("Recovery") == ZBL_MENU_LIST, "recovery asks for the disk");
	expect_text("reading", screen(), "# Recovery\n" RECOVERY_SUB "  = Reading the disk.\n");
	zbl_menu_listed(&menu, 1);
	expect_text("two images", screen(),
		    "# Recovery\n"
		    RECOVERY_SUB
		    "  = Image\n"
		    ">  rootfs-UAT-35.img  [UAT-35]\n"
		    "   rootfs-UAT-34.img  [UAT-34]\n");
	expect_special("rootfs-UAT-34.img", RECOVERY_CFG("UAT-34", "data.img"));
	expect_special("rootfs-UAT-35.img", RECOVERY_CFG("UAT-35", "data.img"));
	press(ZBL_MENU_KEY_ESCAPE);
	expect(strcmp(selected_name(), "Recovery") == 0, "back on the main screen");

	/* What was chosen on Choose stays and has no part in a recovery. */
	machine_reset(PARTITION_CFG);
	add_example();
	start();
	choose("Choose what to start");
	open_list("System");
	choose("rootfs-UAT-35.img");
	press(ZBL_MENU_KEY_ESCAPE);
	open_recovery();
	expect_special("rootfs-UAT-34.img", RECOVERY_CFG("UAT-34", "data.img"));
	press(ZBL_MENU_KEY_ESCAPE);
	choose("Choose what to start");
	expect_config("the choice stays", IMAGE_CFG);

	/* data-recovery.img comes before data.img, data.img before the rest, and then the first of the list. */
	machine_reset(PARTITION_CFG);
	add_item("rootfs-UAT-35.img", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix-UAT-35", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data.img", 1 << 20, 2026, 12, 28, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data-recovery.img", 1 << 20, 2026, 12, 1, 10, 0, ZBL_BOOT_PLACE_FAT);
	start();
	open_recovery();
	expect_special("rootfs-UAT-35.img", RECOVERY_CFG("UAT-35", "data-recovery.img"));

	machine_reset(PARTITION_CFG);
	add_item("rootfs-UAT-35.img", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix-UAT-35", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data-x.img", 1 << 20, 2026, 12, 1, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data-test.img", 1 << 20, 2026, 12, 28, 10, 0, ZBL_BOOT_PLACE_FAT);
	start();
	open_recovery();
	expect_special("rootfs-UAT-35.img", RECOVERY_CFG("UAT-35", "data-test.img"));

	/* The saved settings, broken or naming another volume, have no part in it. */
	machine_reset("#x\nkernel=\n" PARTITION_CFG "boot0=UUID=0000-0000\nmenu.option=a b\n");
	add_example();
	start();
	open_recovery();
	expect_special("rootfs-UAT-35.img", RECOVERY_CFG("UAT-35", "data.img"));

	machine_reset(NULL);
	add_example();
	start();
	open_recovery();
	expect_special("rootfs-UAT-34.img", RECOVERY_CFG("UAT-34", "data.img"));

	/* An image without its kernel or without a data image cannot be taken. */
	machine_reset(PARTITION_CFG);
	add_item("rootfs-UAT-35.img", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("rootfs-UAT-33.img", 1 << 20, 2026, 12, 27, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix-UAT-35", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	start();
	open_recovery();
	expect_text("off rows", screen(),
		    "# Recovery\n"
		    RECOVERY_SUB
		    "  = Image\n"
		    ">x rootfs-UAT-35.img  [no data image]\n"
		    " x rootfs-UAT-33.img  [no kernel of this version]\n");
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "a row that is off does nothing");
	expect(zbl_menu_result(&menu) == NULL, "nothing booted");

	/* A kernel on a partition does not go with an image. */
	machine_reset(PARTITION_CFG);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_item("rootfs-UAT-35.img", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix-UAT-35", 1 << 20, 2026, 12, 29, 10, 0, 2);
	add_item("data.img", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	start();
	open_recovery();
	expect_text("a partition's kernel is not one", screen(),
		    "# Recovery\n"
		    RECOVERY_SUB
		    "  = Image\n"
		    ">x rootfs-UAT-35.img  [no kernel of this version]\n");

	/* rootfs.img carries no version and goes with vmunix. */
	machine_reset(PARTITION_CFG);
	add_item("rootfs.img", 1 << 20, 2026, 12, 30, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("rootfs-UAT-35.img", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix", 1 << 20, 2026, 12, 30, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix-UAT-35", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data.img", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	start();
	open_recovery();
	expect_text("three images", screen(),
		    "# Recovery\n"
		    RECOVERY_SUB
		    "  = Image\n"
		    ">  rootfs.img\n"
		    "   rootfs-UAT-35.img  [UAT-35]\n");
	expect_special("rootfs.img",
		       "kernel=vmunix\n"
		       "overlay-root=boot0:rootfs.img\n"
		       "overlay-data=boot0:data.img\n"
		       "login=console\n"
		       "kmsg=console\n"
		       "init=/bin/sh\n");

	/* A data image whose name the file cannot hold is refused and the screen stays. */
	machine_reset(PARTITION_CFG);
	add_item("rootfs-UAT-35.img", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix-UAT-35", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data-a:b.img", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	start();
	open_recovery();
	expect(choose("rootfs-UAT-35.img") == ZBL_MENU_DRAW, "refused");
	expect(zbl_menu_result(&menu) == NULL, "nothing booted");
	expect_text("why", page_warning(), "These settings cannot be written: bad-value.");

	/* No image at all. */
	machine_reset(PARTITION_CFG);
	add_item("vmunix", 1 << 20, 2026, 12, 30, 10, 0, ZBL_BOOT_PLACE_FAT);
	add_item("data.img", 1 << 20, 2026, 12, 29, 10, 0, ZBL_BOOT_PLACE_FAT);
	start();
	open_recovery();
	expect_text("no system", screen(),
		    "# Recovery\n"
		    RECOVERY_SUB
		    "  = Image\n"
		    "  = No system was found.\n"
		    "warning: No system image on the EFI partition. Copy rootfs-VERSION.img, vmunix-VERSION and data.img to it.\n");
	expect(press(ZBL_MENU_KEY_ENTER) == ZBL_MENU_NONE, "nothing to take");
	zbl_menu_page(&menu, &page);
	expect(page.selected == page.rows, "nothing selected");
	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_DRAW, "back");
}

/* The failed screen of a failed start, its rows and what each does. */
static void
test_failed(void)
{
	static const char before_text[] = "kernel=rootpart:/boot/vmunix.old\n" ROOT_LINE;
	static struct zbl_config broken;
	struct zbl_menu_page page;
	unsigned index;

	/* The kernel before is offered on the partition the saved settings boot. */
	machine_reset(PARTITION_CFG);
	add_example();
	start();
	expect(zbl_menu_fail(&menu, REASON, &saved_config) == ZBL_MENU_LIST, "the disk is asked for");
	zbl_menu_listed(&menu, 1);
	expect_text("failed", screen(),
		    "# zedBSD could not be started\n"
		    "sub: " REASON "\n"
		    ">  Start the kernel before  [vmunix.old]\n"
		    "   Choose what to start\n"
		    "   Recovery\n"
		    "   Command line\n"
		    "  -\n"
		    "   Restart\n");
	expect(zbl_menu_second(&menu) == ZBL_MENU_NONE, "nothing counts");
	expect_special("Start the kernel before", OLD_CFG);
	expect(memcmp(saved_config.text, PARTITION_CFG, strlen(PARTITION_CFG)) == 0, "the saved text stays");

	/* The other rows go on and Escape comes back. */
	expect(choose("Choose what to start") == ZBL_MENU_DRAW, "choose");
	zbl_menu_page(&menu, &page);
	expect_text("choose", page.title, "Choose what to start");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(strcmp(selected_name(), "Choose what to start") == 0, "back on the failed screen");
	expect(choose("Recovery") == ZBL_MENU_DRAW, "recovery");
	zbl_menu_page(&menu, &page);
	expect_text("recovery", page.title, "Recovery");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("Command line") == ZBL_MENU_DRAW, "command line");
	zbl_menu_page(&menu, &page);
	expect_text("command line", page.title, "Command line");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("Restart") == ZBL_MENU_RESTART, "restart");

	/* Escape goes to the main screen with nothing behind, and there it leaves. */
	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_DRAW, "to the main screen");
	expect_text("main", screen(),
		    "# zedBSD\n"
		    "sub: Choose what to do. Nothing here changes the disk unless you save it.\n"
		    MAIN_ROWS);
	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_LEAVE, "leaves");

	/* The kernel tried is the one before: no row for it.  A second failure replaces the first. */
	expect(zbl_config_load(&before_config, OLD_CFG, strlen(OLD_CFG)) == ZBL_CONFIG_OK, "load");
	expect(zbl_menu_fail(&menu, "Again.", &before_config) == ZBL_MENU_DRAW, "the disk is read");
	expect_text("the kernel before was tried", screen(),
		    "# zedBSD could not be started\n"
		    "sub: Again.\n"
		    ">  Choose what to start\n"
		    "   Recovery\n"
		    "   Command line\n"
		    "  -\n"
		    "   Restart\n");

	/* An image, a broken text, a partition of another disk and nothing tried: no kernel before. */
	for (index = 0; index < 4; index++) {
		const char *text = IMAGE_CFG;

		if (index == 1)
			text = "#x\n";
		else if (index == 2)
			text = "kernel=rootpart:/boot/vmunix\nrootpart=PARTUUID=" OTHER_GUID "\n";
		expect(zbl_config_load(&broken, text, strlen(text)) == ZBL_CONFIG_OK, "load");
		zbl_menu_fail(&menu, REASON, index == 3 ? NULL : &broken);
		expect(strcmp(selected_name(), "Choose what to start") == 0, "no kernel before");
	}

	/* A partition with no vmunix.old. */
	machine_reset(PARTITION_CFG);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_item("vmunix", 1 << 20, 2026, 12, 30, 10, 0, 2);
	start();
	zbl_menu_fail(&menu, REASON, &saved_config);
	zbl_menu_listed(&menu, 1);
	expect(strcmp(selected_name(), "Choose what to start") == 0, "no vmunix.old");

	/* A vmunix.old of another partition is not this one's. */
	machine_reset(PARTITION_CFG);
	add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
	add_partition(5, (uint64_t)100 << 30, OTHER_GUID);
	add_item("vmunix.old", 1 << 20, 2026, 12, 30, 10, 0, 5);
	start();
	zbl_menu_fail(&menu, REASON, &saved_config);
	zbl_menu_listed(&menu, 1);
	expect(strcmp(selected_name(), "Choose what to start") == 0, "another partition's");

	/* The settings before, when they differ from what was tried. */
	machine_reset(PARTITION_CFG);
	add_example();
	expect(zbl_config_load(&before_config, before_text, strlen(before_text)) == ZBL_CONFIG_OK, "load");
	machine.before = &before_config;
	start();
	zbl_menu_fail(&menu, REASON, &saved_config);
	zbl_menu_listed(&menu, 1);
	expect_text("with the settings before", screen(),
		    "# zedBSD could not be started\n"
		    "sub: " REASON "\n"
		    ">  Start the kernel before  [vmunix.old]\n"
		    "   Choose what to start\n"
		    "   Start with the settings before  [zedbsd.bak]\n"
		    "   Recovery\n"
		    "   Command line\n"
		    "  -\n"
		    "   Restart\n");
	expect(choose("Start with the settings before") == ZBL_MENU_DRAW, "taken");
	expect_text("choose with them", screen(),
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
	zbl_menu_page(&menu, &page);
	expect_text("back on the failed screen", page.title, "zedBSD could not be started");

	/* Tried and the same as the settings before: no row, even when they differ from the saved. */
	zbl_menu_fail(&menu, REASON, &before_config);
	screen();
	expect(strstr(screen_text, "settings before") == NULL, "the same as tried");

	/* The same as the saved ones but not as tried: the row, and Choose has none. */
	machine.before = &saved_config;
	start();
	expect(zbl_config_load(&broken, before_text, strlen(before_text)) == ZBL_CONFIG_OK, "load");
	zbl_menu_fail(&menu, REASON, &broken);
	zbl_menu_listed(&menu, 1);
	expect(move_to("Start with the settings before"), "offered against what was tried");
	press(ZBL_MENU_KEY_ENTER);
	screen();
	expect(strstr(screen_text, "settings before") == NULL, "not on Choose");

	/* Nothing tried: the row is there when the settings before are good. */
	machine.before = &before_config;
	start();
	zbl_menu_fail(&menu, REASON, NULL);
	zbl_menu_listed(&menu, 1);
	screen();
	expect(strstr(screen_text, "settings before") != NULL, "nothing tried");

	/* Settings before that cannot be booted are not offered. */
	expect(zbl_config_load(&broken, "#x\n", 3) == ZBL_CONFIG_OK, "load");
	machine.before = &broken;
	start();
	zbl_menu_fail(&menu, REASON, NULL);
	zbl_menu_listed(&menu, 1);
	screen();
	expect(strstr(screen_text, "settings before") == NULL, "broken settings before");

	/* The made text tried is copied: later choices do not change it. */
	machine_reset(PARTITION_CFG);
	add_example();
	start();
	choose("Choose what to start");
	choose("Options");
	choose("Show kernel messages");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(start_once() == ZBL_MENU_BOOT, "start once");
	expect(zbl_menu_fail(&menu, REASON, zbl_menu_result(&menu)) == ZBL_MENU_LIST, "the disk is asked for");
	zbl_menu_listed(&menu, 1);
	choose("Choose what to start");
	choose("Options");
	choose("Show kernel messages");
	press(ZBL_MENU_KEY_ESCAPE);
	press(ZBL_MENU_KEY_ESCAPE);
	expect_special("Start the kernel before", OLD_CFG "kmsg=console\n");

	/* A special text tried is copied too. */
	zbl_menu_fail(&menu, REASON, zbl_menu_result(&menu));
	screen();
	expect(strstr(screen_text, "Start the kernel before") == NULL, "the kernel before was tried");

	/* The choices stay for another try. */
	machine_reset(PARTITION_CFG);
	add_example();
	start();
	choose("Choose what to start");
	open_list("System");
	choose("rootfs-UAT-35.img");
	start_once();
	zbl_menu_fail(&menu, REASON, zbl_menu_result(&menu));
	choose("Choose what to start");
	expect_config("the choice stays", IMAGE_CFG);

	/* A failure after seconds counted ends the countdown for good. */
	start();
	for (index = 0; index < 30; index++)
		zbl_menu_second(&menu);
	zbl_menu_fail(&menu, REASON, &saved_config);
	for (index = 0; index < 100; index++)
		expect(zbl_menu_second(&menu) == ZBL_MENU_NONE, "never again");
	zbl_menu_page(&menu, &page);
	expect(page.note[0] == '\0', "no note");
	press(ZBL_MENU_KEY_ESCAPE);
	zbl_menu_page(&menu, &page);
	expect(page.note[0] == '\0', "no note on the main screen");
	for (index = 0; index < 100; index++)
		expect(zbl_menu_second(&menu) == ZBL_MENU_NONE, "nor after");

	/* From deep in the menu a failure leaves nothing behind. */
	start();
	choose("Choose what to start");
	choose("Save and start");
	zbl_menu_fail(&menu, REASON, &saved_config);
	press(ZBL_MENU_KEY_ESCAPE);
	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_LEAVE, "nothing behind");
}

/* The command line's commands and their output. */
static void
test_cli(void)
{
	static const char before_text[] = "kernel=rootpart:/boot/vmunix.old\n" ROOT_LINE;
	static char wanted[ZBL_MENU_LOG_SIZE];
	struct zbl_menu_page page;
	struct zbl_menu_row row;
	size_t used;
	unsigned index;

	/* The screen. */
	machine_reset(PARTITION_CFG);
	add_example();
	start();
	expect(choose("Command line") == ZBL_MENU_LIST, "the command line asks for the disk");
	zbl_menu_listed(&menu, 1);
	expect_text("cli", screen(),
		    CLI_HEAD
		    "  | " GREETING "\n"
		    ">  _> _\n"
		    "enter: run\n"
		    "console\n");

	/* The keys that move do nothing. */
	expect(press(ZBL_MENU_KEY_UP) == ZBL_MENU_NONE, "up");
	expect(press(ZBL_MENU_KEY_HOME) == ZBL_MENU_NONE, "home");
	expect(press(ZBL_MENU_KEY_PAGE_UP) == ZBL_MENU_NONE, "page up");
	expect(press(ZBL_MENU_KEY_LEFT) == ZBL_MENU_NONE, "left");
	expect(strcmp(selected_name(), "> ") == 0, "the typed row stays selected");

	/* Nothing typed does nothing; letters with Ctrl or Alt are not typed; Backspace takes one back. */
	expect_output("", "");
	expect(press(ZBL_MENU_KEY_BACKSPACE) == ZBL_MENU_NONE, "nothing to erase");
	expect(type_char('x', ZBL_BOOT_OVERRIDE_KMSG) == ZBL_MENU_NONE, "ctrl letter");
	expect(type_char('x', ZBL_BOOT_OVERRIDE_ALT) == ZBL_MENU_NONE, "alt letter");
	type_text("helpx");
	expect(press(ZBL_MENU_KEY_BACKSPACE) == ZBL_MENU_DRAW, "erase");
	expect(menu.typed_length == 4, "four letters");
	expect_output("", "> help\n" HELP_TEXT);

	/* The commands named by nothing known, and their echo. */
	expect_output("foo bar", "> foo bar\nfoo: no such command. Type help.\n");

	/* show writes the made configuration. */
	expect_output("show",
		      "> show\n"
		      "kernel=rootpart:/boot/vmunix\n"
		      "rootpart=PARTUUID=" ROOT_GUID "\n"
		      "swap0=PARTUUID=" SWAP_GUID "\n"
		      "login=graphical\n");

	/* ls writes the kernels, the images and the data, as the lists say them. */
	used = (size_t)snprintf(wanted, sizeof(wanted), "> ls\n");
	{
		static const char *const items[][2] = {
			{ "vmunix", "in use, Dec 31 03:20" },
			{ "vmunix.old", "the one before, Dec 30 22:41" },
			{ "vmunix-bd5d915f1f", "Dec 30 18:00" },
			{ "vmunix-0554e950d9", "Dec 29 18:01" },
			{ "vmunix-7b1d1ee4e0", "Dec 28 18:02" },
			{ "vmunix-a88284cd75", "Dec 27 18:03" },
			{ "vmunix-c0957bb519", "Dec 26 18:04" },
			{ "vmunix-e6b966a411", "Dec 25 18:05" },
			{ "vmunix-f93ecbdda8", "Dec 24 18:06" },
			{ "vmunix-20255d95c9", "Dec 23 18:07" },
			{ "vmunix-UAT-35", "version UAT-35" },
			{ "vmunix-UAT-34", "version UAT-34" },
			{ "rootfs-UAT-35.img", "read-only image, 312 MB" },
			{ "rootfs-UAT-34.img", "read-only image, 308 MB" },
			{ "data.img", "keeps changes, 2 GB" },
			{ "data-test.img", "keeps changes, 512 MB" },
		};

		for (index = 0; index < sizeof(items) / sizeof(items[0]); index++)
			used += (size_t)snprintf(wanted + used, sizeof(wanted) - used, "%-24s%s\n", items[index][0], items[index][1]);
	}
	expect_output("ls", wanted);
	expect_output("ls UAT-34",
		      "> ls UAT-34\n"
		      "vmunix-UAT-34           version UAT-34\n"
		      "rootfs-UAT-34.img       read-only image, 308 MB\n");
	expect_output("ls nothing", "> ls nothing\n");

	/* kernel chooses a partition's kernel first, the FAT volume's by name of any case. */
	expect_output("kernel vmunix.old", "> kernel vmunix.old\nkernel: vmunix.old\n");
	expect_made("kernel before", OLD_CFG);
	expect_output("kernel VMUNIX.OLD", "> kernel VMUNIX.OLD\nnot found: VMUNIX.OLD\n");
	expect_output("kernel boot0:vmunix.old", "> kernel boot0:vmunix.old\nnot found: boot0:vmunix.old\n");
	expect_output("kernel vmunix-uat-35", "> kernel vmunix-uat-35\nkernel: vmunix-UAT-35\n");
	expect_made("a FAT kernel", "kernel=vmunix-UAT-35\n" ROOT_LINE SWAP_LINE "login=graphical\n");
	expect_output("kernel boot0:vmunix-UAT-34", "> kernel boot0:vmunix-UAT-34\nkernel: vmunix-UAT-34\n");
	expect_output("kernel", "> kernel\nnot found: (no name)\n");
	expect_output("kernel nothing", "> kernel nothing\nnot found: nothing\n");

	/* A name with a slash is written as kernel=. */
	expect_output("kernel rootpart:/boot/vmunix.x", "> kernel rootpart:/boot/vmunix.x\nkernel: rootpart:/boot/vmunix.x\n");
	expect_made("a typed kernel", "kernel=rootpart:/boot/vmunix.x\n" ROOT_LINE SWAP_LINE "login=graphical\n");

	/* system takes an image or a partition. */
	expect_output("system rootfs-UAT-35.img", "> system rootfs-UAT-35.img\nsystem: rootfs-UAT-35.img\n");
	expect_made("an image", IMAGE_CFG);
	expect_output("kernel vmunix.old", "> kernel vmunix.old\nnot found: vmunix.old\n");
	expect_output("kernel x/y", "> kernel x/y\nChoose the kernel of an image with Kernel.\n");
	expect_made("refused", IMAGE_CFG);
	expect(page_warning()[0] == '\0', "no warning field for the refusal");

	/* data chooses the image's data. */
	expect_output("data data-test.img", "> data data-test.img\ndata: data-test.img\n");
	expect_made("a data image", IMAGE_HEAD
		    "kernel=vmunix-UAT-35\n"
		    "overlay-root=boot0:rootfs-UAT-35.img\n"
		    "overlay-data=boot0:data-test.img\n");
	expect_output("data nope", "> data nope\nnot found: nope\n");
	expect_output("data", "> data\nnot found: (no name)\n");
	expect_output("system nothing.img", "> system nothing.img\nnot found: nothing.img\n");
	expect_output("system", "> system\nnot found: (no name)\n");
	expect_output("system partition 9", "> system partition 9\nnot found: partition 9\n");
	expect_output("system partition", "> system partition\nsystem: zedBSD partition\n");
	expect_made("the partition again", PARTITION_CFG);
	expect_output("data data.img", "> data data.img\nData is in the partition.\n");

	/* set and unset record lines; a refusal keeps nothing. */
	expect_output("set", "> set\nusage: set NAME=VALUE\n");
	expect_output("unset", "> unset\nusage: unset NAME\n");
	expect_output("unset a b", "> unset a b\nusage: unset NAME\n");
	expect_output("unset a=1", "> unset a=1\nusage: unset NAME\n");
	expect_output("set a", "> set a\nWrite each option as name=value.\n");
	expect_output("set a=1 b", "> set a=1 b\nWrite each option as name=value.\n");
	expect_made("nothing kept", PARTITION_CFG);
	expect_output("set xe.native=off display.mode=1920x1080", "> set xe.native=off display.mode=1920x1080\n");
	expect_made("two set", PARTITION_CFG "xe.native=off\ndisplay.mode=1920x1080\n");
	expect_output("unset login", "> unset login\n");
	expect_made("login taken out", "kernel=rootpart:/boot/vmunix\n" ROOT_LINE SWAP_LINE "xe.native=off\ndisplay.mode=1920x1080\n");

	/* Without the settings before there is nothing to take. */
	expect_output("before", "> before\nThere are no other settings.\n");

	/* boot starts once; save goes to the screen that saves. */
	expect(expect_output("boot", "> boot\n") == ZBL_MENU_BOOT, "boot");
	expect(zbl_menu_result(&menu) == &menu.made, "the made text");
	expect(expect_output("save", "> save\n") == ZBL_MENU_DRAW, "save");
	zbl_menu_page(&menu, &page);
	expect_text("the screen that saves", page.title, "Save as the usual start?");
	expect(choose("Cancel") == ZBL_MENU_DRAW, "cancel");
	zbl_menu_page(&menu, &page);
	expect_text("back", page.title, "Command line");
	expect(strcmp(selected_name(), "> ") == 0, "the typed row");
	command("save");
	expect(choose("Save and start") == ZBL_MENU_SAVE_AND_BOOT, "saved");
	press(ZBL_MENU_KEY_ESCAPE);
	zbl_menu_page(&menu, &page);
	expect_text("back again", page.title, "Command line");

	/* menu and Escape go back; the typed text is dropped, the output stays. */
	expect(command("menu") == ZBL_MENU_DRAW, "menu");
	zbl_menu_page(&menu, &page);
	expect_text("the main screen", page.title, "zedBSD");
	choose("Command line");
	type_text("half");
	expect(press(ZBL_MENU_KEY_ESCAPE) == ZBL_MENU_DRAW, "escape");
	choose("Command line");
	expect(strcmp(selected_name(), "> ") == 0, "typed again from nothing");
	screen();
	expect(strstr(screen_text, "> menu") != NULL, "the output stays");

	/* The settings before, by Choose's rule. */
	machine_reset(PARTITION_CFG);
	add_example();
	expect(zbl_config_load(&before_config, before_text, strlen(before_text)) == ZBL_CONFIG_OK, "load");
	machine.before = &before_config;
	start();
	open_cli();
	expect_output("before", "> before\nThe settings before are chosen.\n");
	expect_made("the settings before", before_text);
	expect_output("before", "> before\nThere are no other settings.\n");

	/* From a failed screen the rule of the failed start stands: differing from what was tried. */
	machine.before = &saved_config;
	start();
	expect(zbl_config_load(&before_config, before_text, strlen(before_text)) == ZBL_CONFIG_OK, "load");
	zbl_menu_fail(&menu, REASON, &before_config);
	zbl_menu_listed(&menu, 1);
	choose("Command line");
	expect_output("before", "> before\nThe settings before are chosen.\n");
	start();
	zbl_menu_fail(&menu, REASON, &saved_config);
	zbl_menu_listed(&menu, 1);
	choose("Command line");
	expect_output("before", "> before\nThere are no other settings.\n");
	press(ZBL_MENU_KEY_ESCAPE);
	press(ZBL_MENU_KEY_ESCAPE);
	open_cli();
	expect_output("before", "> before\nThere are no other settings.\n");

	/* No system: show, boot and save say why. */
	machine_reset(NULL);
	start();
	open_cli();
	expect_output("show", "> show\nChoose a system first.\n");
	expect(expect_output("boot", "> boot\nChoose a system first.\n") == ZBL_MENU_DRAW, "no boot");
	expect(zbl_menu_result(&menu) == NULL, "nothing booted");
	expect_output("save", "> save\nChoose a system first.\n");
	machine_reset(PARTITION_CFG);
	machine.may_save = 0;
	start();
	open_cli();
	expect_output("save", "> save\nNothing can be saved here.\n");

	/* Settings that start once but cannot be saved. */
	machine_reset(PARTITION_CFG "menu.option=a b\n");
	start();
	open_cli();
	expect(expect_output("boot", "> boot\n") == ZBL_MENU_BOOT, "once");
	expect_output("save", "> save\nThese settings can be used once but not saved: invalid-character.\n");

	/* A problem follows the answer of kernel, system and data. */
	machine_reset(PARTITION_CFG);
	add_example();
	add_item("rootfs-UAT-33.img", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	start();
	open_cli();
	expect_output("system rootfs-UAT-33.img",
		      "> system rootfs-UAT-33.img\n"
		      "system: rootfs-UAT-33.img\n"
		      "The image needs a kernel on the EFI partition. Copy vmunix-UAT-33 to i\n"
		      "t.\n");

	/* An image cannot be taken where boot0= names another volume. */
	machine_reset(PARTITION_CFG "boot0=UUID=0000-0000\n");
	add_example();
	start();
	open_cli();
	expect_output("system rootfs-UAT-35.img",
		      "> system rootfs-UAT-35.img\n"
		      "boot0= names another partition, so an image cannot be chosen.\n");

	/* Two partitions are told by their numbers. */
	machine_reset(PARTITION_CFG);
	add_example();
	add_partition(5, (uint64_t)100 << 30, OTHER_GUID);
	start();
	open_cli();
	expect_output("system partition", "> system partition\nnot found: (no name)\n");
	expect_output("system partition 5", "> system partition 5\nsystem: zedBSD partition 5\n");

	/* The typed line holds 255 characters and shows its end. */
	machine_reset(PARTITION_CFG);
	start();
	open_cli();
	for (index = 0; index < 300; index++)
		type_char((char)('a' + index % 26), 0);
	expect(menu.typed_length == 255, "255 characters");
	zbl_menu_row(&menu, 1, &row);
	expect(strlen(row.name) == ZBL_MENU_ROW_NAME_SIZE - 1, "the row is full");
	expect(strncmp(row.name, "...", 3) == 0, "the start is dropped");
	expect(strlen(row.name) != 0 && row.name[strlen(row.name) - 1] == 'a' + 254 % 26, "the end is shown");
	press(ZBL_MENU_KEY_ENTER);

	/* 255 and 29 characters of the answer: four lines of seventy and one of four. */
	expect(menu.log_length > 6 && memcmp(menu.log + menu.log_length - 6, "\nelp.\n", 6) == 0, "a long command");
}

/* ls shows forty names and says how many more there are. */
static void
test_cli_many(void)
{
	static const unsigned counts[] = { 39, 40, 41, 400 };
	static const char *const more[] = { NULL, NULL, "1 more. Type ls PART to narrow them.\n", "360 more. Type ls PART to narrow them.\n" };
	static char name[64];
	static struct zbl_boot_item item;
	size_t before;
	unsigned which;
	unsigned index;
	unsigned lines;
	size_t at;

	for (which = 0; which < 4; which++) {
		machine_reset(PARTITION_CFG);
		add_partition(2, (uint64_t)459 << 30, ROOT_GUID);
		for (index = 0; index < counts[which]; index++) {
			memset(&item, 0, sizeof(item));
			snprintf(item.name, sizeof(item.name), "vmunix-%03u", index);
			item.size = 1 << 20;
			item.modified = 100000 - index;
			item.place = 2;
			zbl_boot_list_add(&list, &item);
		}
		zbl_boot_list_sort(&list);
		start();
		open_cli();
		before = menu.log_length;
		command("ls");
		lines = 0;
		for (at = before; at < menu.log_length; at++) {
			if (menu.log[at] == '\n')
				lines++;
		}
		expect(lines == 1 + (counts[which] > 40 ? 41 : counts[which]), "forty at most");
		snprintf(name, sizeof(name), "vmunix-%03u", counts[which] > 40 ? 39 : counts[which] - 1);
		menu.log[menu.log_length - 1] = '\0';
		expect(strstr(menu.log + before, name) != NULL, "the last shown");
		menu.log[menu.log_length - 1] = '\n';
		if (more[which] != NULL)
			expect(memcmp(menu.log + menu.log_length - strlen(more[which]), more[which], strlen(more[which])) == 0, "how many more");
		else
			expect(strstr(menu.log + before, "narrow them.") == NULL, "no more");
	}
}

/* Long lines split at seventy characters; the output keeps its newest lines. */
static void
test_cli_room(void)
{
	static const char *const help_lines[] = {
		"> help", "show            what would be started", "ls [PART]       kernels and images",
		"kernel NAME     choose the kernel", "system NAME     choose the system image, or partition [N]",
		"data NAME       choose the data image", "set NAME=VALUE  add an option", "unset NAME      take an option away",
		"before          take the settings before", "boot            start once", "save            save as the usual start",
		"menu            back to the menu",
	};
	static char long_cfg[1024];
	static char wanted[1024];
	struct zbl_menu_page page;
	struct zbl_menu_row row;
	size_t used;
	size_t at;
	size_t length;
	unsigned index;
	unsigned line;
	unsigned lines;
	int whole;

	/* A line of 511 bytes: seven of seventy and one of twenty-one. */
	used = (size_t)snprintf(long_cfg, sizeof(long_cfg), "a=");
	memset(long_cfg + used, 'x', 509);
	used += 509;
	long_cfg[used++] = '\n';
	long_cfg[used] = '\0';
	machine_reset(long_cfg);
	start();
	open_cli();
	used = (size_t)snprintf(wanted, sizeof(wanted), "> show\n");
	for (index = 0; index < 7; index++) {
		memcpy(wanted + used, long_cfg + index * 70, 70);
		used += 70;
		wanted[used++] = '\n';
	}
	memcpy(wanted + used, long_cfg + 490, 21);
	used += 21;
	used += (size_t)snprintf(wanted + used, sizeof(wanted) - used, "\nChoose a system first.\n");
	expect_output("show", wanted);

	/* Exactly seventy is one line, seventy-one two. */
	machine_reset("a=12345678901234567890123456789012345678901234567890123456789012345678\nb=123456789012345678901234567890123456789012345678901234567890123456789\n");
	start();
	open_cli();
	expect_output("show",
		      "> show\n"
		      "a=12345678901234567890123456789012345678901234567890123456789012345678\n"
		      "b=12345678901234567890123456789012345678901234567890123456789012345678\n"
		      "9\n"
		      "Choose a system first.\n");

	/* The output drops whole lines from its start when full. */
	machine_reset(PARTITION_CFG);
	start();
	open_cli();
	for (index = 0; index < 60; index++)
		command("help");
	expect(menu.log_length <= ZBL_MENU_LOG_SIZE, "within the room");
	expect(menu.log_length > ZBL_MENU_LOG_SIZE - 100, "nearly full");
	expect(menu.log[menu.log_length - 1] == '\n', "ends a line");
	lines = 0;
	whole = 1;
	at = 0;
	while (at < menu.log_length) {
		length = 0;
		while (at + length < menu.log_length && menu.log[at + length] != '\n')
			length++;
		for (line = 0; line < sizeof(help_lines) / sizeof(help_lines[0]); line++) {
			if (strlen(help_lines[line]) == length && memcmp(menu.log + at, help_lines[line], length) == 0)
				break;
		}
		if (line == sizeof(help_lines) / sizeof(help_lines[0]))
			whole = 0;
		at += length + 1;
		lines++;
	}
	expect(whole, "every line whole");
	zbl_menu_page(&menu, &page);
	expect(page.rows == lines + 1, "a row a line and the typed one");
	expect(page.selected == page.rows - 1, "the typed row is selected");
	zbl_menu_row(&menu, lines - 1, &row);
	expect(row.kind == ZBL_MENU_ROW_TEXT, "a line of output");
	expect_text("the newest line last", row.name, "menu            back to the menu");

	/* Many short lines stay within a thousand rows. */
	machine_reset("#x\n");
	start();
	open_cli();
	for (index = 0; index < 1500; index++)
		command("boot");
	zbl_menu_page(&menu, &page);
	expect(page.rows <= 1001, "a thousand lines at most");
}

/* The command line makes the same text as the screens do. */
static void
test_cli_equals_screens(void)
{
	static const char wanted[] =
		IMAGE_HEAD
		"kernel=vmunix-UAT-34\n"
		"overlay-root=boot0:rootfs-UAT-34.img\n"
		"overlay-data=boot0:data-test.img\n"
		"kmsg=console\n"
		"xe.native=off\n";

	machine_reset(PARTITION_CFG);
	add_example();
	start();
	choose("Choose what to start");
	open_list("System");
	choose("rootfs-UAT-34.img");
	open_list("Data");
	choose("data-test.img");
	choose("Options");
	choose("Show kernel messages");
	type_and_enter("xe.native=off");
	press(ZBL_MENU_KEY_ESCAPE);
	expect_config("on the screens", wanted);

	machine_reset(PARTITION_CFG);
	add_example();
	start();
	open_cli();
	command("system rootfs-UAT-34.img");
	command("data data-test.img");
	command("set kmsg=console");
	command("set xe.native=off");
	expect(command("boot") == ZBL_MENU_BOOT, "boot");
	expect_text_of("on the command line", zbl_menu_result(&menu), wanted);
}

/* The disk is asked for once, from whichever screen needs it first. */
static void
test_list_once(void)
{
	machine_reset(PARTITION_CFG);
	add_example();
	start();
	expect(choose("Recovery") == ZBL_MENU_LIST, "recovery first");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("Command line") == ZBL_MENU_DRAW, "not again");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(zbl_menu_fail(&menu, REASON, &saved_config) == ZBL_MENU_DRAW, "not from a failure");

	start();
	expect(choose("Command line") == ZBL_MENU_LIST, "the command line first");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("Recovery") == ZBL_MENU_DRAW, "not again");
	press(ZBL_MENU_KEY_ESCAPE);
	choose("Choose what to start");
	expect(choose("Kernel") == ZBL_MENU_DRAW, "nor for a list");

	start();
	expect(zbl_menu_fail(&menu, REASON, &saved_config) == ZBL_MENU_LIST, "the failure first");
	expect(choose("Recovery") == ZBL_MENU_DRAW, "not again");
	press(ZBL_MENU_KEY_ESCAPE);
	expect(choose("Command line") == ZBL_MENU_DRAW, "nor for the command line");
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
	case 4:
		machine_reset("kernel=vmunix\nrootpart=PARTLABEL=zedBSD-root\nmenu.option=a b\n");
		break;
	case 5:
		machine_reset(PARTITION_CFG "menu.option=cpuperf=off\nmenu.option=login=multi\nmenu.option=kernel=vmunix\n");
		break;
	default:
		machine_reset("#x\n" PARTITION_CFG "kmsg=console\n");
		break;
	}
	machine.usual = (enum zbl_boot_file_state)random_number(4);
	add_example();
	if (which != 2)
		add_partition(5, (uint64_t)100 << 30, OTHER_GUID);
	add_item("rootfs-UAT-33.img", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	add_item("vmunix-a:b", 1 << 20, 2026, 1, 1, 0, 0, ZBL_BOOT_PLACE_FAT);
	expect(zbl_config_load(&before_config, IMAGE_CFG, strlen(IMAGE_CFG)) == ZBL_CONFIG_OK, "load");
	machine.before = &before_config;
}

/* Random keys, seconds, failures and commands; what boots passes the parsers and is the saved, made or special text, and what is saved passes them for a save. */
static void
test_random(void)
{
	static const char letters[] = "vmunix-UAT345rootfsdatb= = /:hlpsow";
	static const char *const commands[] = {
		"help", "show", "ls", "ls UAT", "kernel vmunix.old", "kernel vmunix-UAT-35", "kernel a/b", "system rootfs-UAT-35.img",
		"system partition", "system partition 5", "data data-test.img", "set kmsg=console xe.native=off", "set a=b c",
		"unset login", "before", "boot", "save", "menu", "",
	};
	const struct zbl_config *given;
	struct zbl_config_report report;
	const struct zbl_config *result;
	struct zbl_menu_page page;
	struct zbl_menu_row row;
	enum zbl_menu_action action;
	uint32_t key;
	uint32_t round;
	unsigned boots = 0;
	unsigned lists = 0;
	unsigned saves = 0;
	unsigned specials = 0;
	unsigned fails = 0;
	unsigned typed = 0;
	uint32_t which;
	int good = 1;

	random_state = RANDOM_SEED;
	random_machine(0);
	start();
	for (round = 0; round < RANDOM_KEYS; round++) {
		if (random_number(3000) == 0) {
			random_machine(random_number(7));
			start();
		}
		zbl_menu_page(&menu, &page);
		if (random_number(200) == 0) {
			which = random_number(5);
			given = NULL;
			if (which == 1)
				given = machine.saved;
			else if (which == 2)
				given = machine.before;
			else if (which == 3)
				given = &menu.made;
			else if (which == 4)
				given = &menu.special;
			if (zbl_menu_fail(&menu, "It did not start.", given) == ZBL_MENU_LIST)
				zbl_menu_listed(&menu, random_number(2));
			fails++;
			continue;
		}
		key = random_number(24);
		if (page.console && random_number(3) == 0) {
			type_text(commands[random_number(sizeof(commands) / sizeof(commands[0]))]);
			action = press(ZBL_MENU_KEY_ENTER);
			typed++;
		} else if (key < 8)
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
			if (result == &menu.special)
				specials++;
			if (result == NULL || (result != machine.saved && result != &menu.made && result != &menu.special))
				good = 0;
			else if (!zbl_config_check(result->text, result->size, ZBL_CONFIG_FOR_BOOT, VOLUME_UUID, &workspace, &report))
				good = 0;
		}
		if (action == ZBL_MENU_SAVE_AND_BOOT) {
			saves++;
			result = zbl_menu_result(&menu);
			if (result != &menu.made)
				good = 0;
			else if (!zbl_config_check(result->text, result->size, ZBL_CONFIG_FOR_SAVE, VOLUME_UUID, &workspace, &report))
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
			if (row.kind != ZBL_MENU_ROW_ITEM && row.kind != ZBL_MENU_ROW_TYPED)
				good = 0;
		}
		if (page.console && page.rows > 1001) {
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
	expect(saves > 10, "random: saves happen");
	expect(specials > 10, "random: recoveries and kernels before happen");
	expect(fails > 100, "random: failures happen");
	expect(typed > 100, "random: commands happen");
}
