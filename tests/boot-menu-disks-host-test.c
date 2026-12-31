/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the boot loader command line's commands on disks
 * (bootloader/common/boot-menu-disks.c and the parts of boot-menu-cli.c,
 * boot-menu-env.c and boot-menu-config.c that name other disks), linked
 * with the menu, the lists and the device names as they are built.
 *
 * The machine is an NVMe disk the loader starts from, a USB stick with an
 * installed system and an empty card.  The reads the menu asks for are
 * answered by the test, which may change the order of the disks before it
 * does.  Texts and configurations are written by hand from the commands'
 * rules; the rows of a list are those of the list the command asks for.
 *
 * tests/boot-menu-disks-host-test.sh builds and runs it.  The last line is
 * "PASS" or "FAIL".
 */

#include "bootloader/common/boot-menu.h"
#include "bootloader/common/boot-menu-ok.h"
#include "bootloader/common/boot-override.h"
#include "bootloader/common/start-screen.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* One gibibyte and one mebibyte. */
#define MIB (UINT64_C(1) << 20)
#define GIB (UINT64_C(1) << 30)

/* The partitions of the example disks. */
#define EFI_UUID "fdd8ab0a-1b55-4ab7-b016-f16ad1f38733"
#define SWAP_UUID "42f740c1-71b8-443c-9b34-c13d21c30367"
#define ROOT_UUID "9a5d327a-15ff-4947-b156-c3f9c9a7965a"
#define STICK_EFI_UUID "0c1f6f5e-90d2-4f0c-a3b7-6a3d2ce1b9f4"
#define STICK_ROOT_UUID "71d4e2a8-3b0c-4c6e-8f55-d0a97e41c3b2"
#define SPARE_UUID "5e0a1b2c-1111-4222-8333-444455556666"

/* The paths of the disks. */
#define NVME_PATH "/pci@0/pci@1d/nvme@0/disk"
#define STICK_PATH "/pci@0/usb@14/storage@d/disk"
#define CARD_PATH "/pci@0/sdhci@1a/disk"

/* The configurations: of the installed system, of an image, and of the image medium. */
#define SWAP_LINE "swap0=PARTUUID=" SWAP_UUID "\n"
#define PARTITION_CFG "kernel=rootpart:/boot/vmunix\nrootpart=PARTUUID=" ROOT_UUID "\n" SWAP_LINE "login=graphical\n"
#define IMAGE_CFG \
	"menu.kernel=rootpart:/boot/vmunix\n" \
	"menu.rootpart=PARTUUID=" ROOT_UUID "\n" \
	"menu.swap0=PARTUUID=" SWAP_UUID "\n" \
	"login=graphical\n" \
	"kernel=vmunix-UAT-35\n" \
	"overlay-root=boot0:rootfs-UAT-35.img\n" \
	"overlay-data=boot0:data.img\n"
#define STICK_CFG \
	"kernel=vmunix-UAT-35\n" \
	"overlay-root=boot0:rootfs-UAT-35.img\n" \
	"overlay-data=boot0:data.img\n"

/* The parameters a boot line shows. */
#define BOOT_ARGS "swap0=PARTUUID=" SWAP_UUID " login=graphical"

/* What a failed boot writes after its reason. */
#define NO_DEVICE_TAIL "\n\nCan't open boot device\n\n"

/* How many names of a directory a test gives at most. */
#define ITEM_MAX 80U

/* How many checks failed and ran. */
static int failures;
static int checks;

/* The machine the menu is given, built afresh by each group. */
static struct zbl_boot_list list;
static struct zbl_menu_partition partitions[8];
static struct zbl_menu_machine machine;
static struct zbl_config saved_config;
static struct zbl_ok_devices devices;
static struct zbl_menu menu;
static struct zbl_ok ok_storage;
static struct zbl_start_screen start_rows;
static struct zbl_start_screen banner_rows;

/* The reads the menu asked for: how many, whether the last probed, and what stood at the bottom. */
static unsigned reads;
static int probed;
static int looking;

/* Whether the next read finds the disks in another order. */
static int renumber;

/* The names the next directory gives, what ends it, and how many were taken. */
static struct zbl_menu_directory_item items[ITEM_MAX];
static unsigned item_count;
static unsigned item_next;
static enum zbl_menu_directory_end item_end;

/* The directory the menu asked for. */
static unsigned asked_partition;
static char asked_path[256];

/* The room of the rows of a list joined. */
static char list_text[8192];

static void expect(int condition, const char *what);
static void expect_text(const char *what, const char *got, const char *wanted);
static void disk_add(const char *path, unsigned controller_length, uint32_t target, uint32_t unit, uint64_t size, const char *model);
static void partition_add(uint32_t number, uint64_t size, enum zbl_ok_partition_type type, const char *uuid, const char *label);
static void nvme_add(void);
static void stick_add(void);
static void card_add(void);
static void example_disks(void);
static void machine_reset(const char *saved);
static void add_item(const char *name, uint64_t size, unsigned day, uint16_t place);
static void open_cli(void);
static enum zbl_menu_action press(enum zbl_menu_key_kind kind);
static enum zbl_menu_action type_char(char character, unsigned modifiers);
static enum zbl_menu_action follow(enum zbl_menu_action action);
static enum zbl_menu_action command(const char *line);
static const char *folded(const char *text);
static const char *output_after(const char *line);
static enum zbl_menu_action expect_output(const char *line, const char *wanted);
static const char *bottom_row(void);
static const char *rows_of(enum zbl_ok_list which, unsigned disk, unsigned partition, unsigned marked);
static void expect_list(const char *line, enum zbl_ok_list which, unsigned disk, unsigned partition, unsigned marked);
static void expect_made(const char *what, const char *wanted);
static void directory_set(enum zbl_menu_directory_end end);
static void directory_name(const char *name, uint64_t size, unsigned month, unsigned day, unsigned hour, unsigned minute, int is_directory);
static void test_lists(void);
static void test_show_disks(void);
static void test_names(void);
static void test_boot_other(void);
static void test_setenv_other(void);
static void test_renumber(void);
static void test_stick_boot(void);
static void test_directory(void);
static void test_help(void);

/*
 * Runs every group and says whether all checks passed.
 */
int
main(void)
{
	test_lists();
	test_show_disks();
	test_names();
	test_boot_other();
	test_setenv_other();
	test_renumber();
	test_stick_boot();
	test_directory();
	test_help();

	printf("%d checks, %d failed\n", checks, failures);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

/* Counts one check and reports a failure. */
static void
expect(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Compares two texts and shows both when they differ. */
static void
expect_text(
	const char *what,
	const char *got,
	const char *wanted)
{
	int same;

	same = strcmp(got, wanted) == 0;
	expect(same, what);
	if (!same)
		printf("---- wanted ----\n%s---- got ----\n%s----\n", wanted, got);
}

/* Adds a disk whose partitions are the ones added next. */
static void
disk_add(
	const char *path,
	unsigned controller_length,
	uint32_t target,
	uint32_t unit,
	uint64_t size,
	const char *model)
{
	struct zbl_ok_disk *disk;

	disk = &devices.disks[devices.disk_count];
	devices.disk_count++;
	snprintf(disk->path.text, sizeof(disk->path.text), "%s", path);
	disk->path.controller_length = controller_length;
	disk->path.target = target;
	disk->path.unit = unit;
	disk->size = size;
	disk->block_size = 512U;
	snprintf(disk->model, sizeof(disk->model), "%s", model);
	disk->partition_first = devices.partition_count;
}

/* Adds a partition to the last disk added. */
static void
partition_add(
	uint32_t number,
	uint64_t size,
	enum zbl_ok_partition_type type,
	const char *uuid,
	const char *label)
{
	struct zbl_ok_partition *partition;

	partition = &devices.partitions[devices.partition_count];
	devices.partition_count++;
	devices.disks[devices.disk_count - 1U].partition_count++;
	partition->number = number;
	partition->start = MIB * number;
	partition->size = size;
	partition->type = type;
	snprintf(partition->uuid, sizeof(partition->uuid), "%s", uuid);
	snprintf(partition->label, sizeof(partition->label), "%s", label);
}

/* The NVMe disk: its EFI partition, its swap and its zedBSD system. */
static void
nvme_add(void)
{
	disk_add(NVME_PATH, 20U, 0, 1U, 238U * GIB, "SAMSUNG MZVL2256HCHQ-00B00 GXA7401Q");
	partition_add(1U, 512U * MIB, ZBL_OK_PARTITION_EFI, EFI_UUID, "EFI system");
	partition_add(2U, 16U * GIB, ZBL_OK_PARTITION_ZEDBSD_SWAP, SWAP_UUID, "swap");
	partition_add(3U, 222U * GIB, ZBL_OK_PARTITION_ZEDBSD_UFS, ROOT_UUID, "zedBSD");
}

/* The USB stick: an EFI partition and a zedBSD system. */
static void
stick_add(void)
{
	disk_add(STICK_PATH, 13U, 0xdU, 0, 57U * GIB, "SanDisk Ultra 1.00");
	devices.disks[devices.disk_count - 1U].removable = 1;
	partition_add(1U, 1024U * MIB, ZBL_OK_PARTITION_EFI, STICK_EFI_UUID, "");
	partition_add(2U, 56U * GIB, ZBL_OK_PARTITION_ZEDBSD_UFS, STICK_ROOT_UUID, "test");
}

/* The card without partitions. */
static void
card_add(void)
{
	disk_add(CARD_PATH, 15U, 0, 0, 58U * GIB, "");
}

/* The three disks as they are found first: the loader's own, then the others by their paths. */
static void
example_disks(void)
{
	memset(&devices, 0, sizeof(devices));
	nvme_add();
	stick_add();
	card_add();
}

/* Makes the machine of the NVMe disk with its kernels and images and the saved text. */
static void
machine_reset(
	const char *saved)
{
	static const char *const first[] = { "", "  Example Machine", "Press Return for the menu." };
	unsigned index;

	example_disks();
	zbl_boot_list_init(&list);
	memset(partitions, 0, sizeof(partitions));
	memset(&machine, 0, sizeof(machine));
	memset(&ok_storage, 0, sizeof(ok_storage));
	machine.disk = "NVMe disk";
	machine.uuid = "1234-ABCD";
	machine.partuuid = EFI_UUID;
	machine.list = &list;
	machine.partitions = partitions;
	machine.year = 2026;
	machine.may_save = 1;
	machine.may_open_firmware = 1;
	machine.boot_partition = 1;
	machine.ok = &ok_storage;
	machine.devices = &devices;

	/* The rows of the first screen. */
	memset(&start_rows, 0, sizeof(start_rows));
	for (index = 0; index < 3U; index++)
		snprintf(start_rows.lines[index], sizeof(start_rows.lines[index]), "%s", first[index]);
	start_rows.count = index;
	banner_rows = start_rows;
	machine.start = &start_rows;
	machine.banner = &banner_rows;

	/* The installed system on the third partition and its files. */
	partitions[0].number = 3;
	partitions[0].size = 222U * GIB;
	snprintf(partitions[0].partuuid, sizeof(partitions[0].partuuid), "%s", ROOT_UUID);
	machine.partition_count = 1;
	add_item("vmunix", 5U * MIB, 31, 3);
	add_item("vmunix.old", 5U * MIB, 30, 3);
	add_item("vmunix-UAT-35", 5U * MIB, 29, ZBL_BOOT_PLACE_FAT);
	add_item("rootfs-UAT-35.img", 312U * MIB, 29, ZBL_BOOT_PLACE_FAT);
	add_item("data.img", 2U * GIB, 27, ZBL_BOOT_PLACE_FAT);

	expect(zbl_config_load(&saved_config, saved, strlen(saved)) == ZBL_CONFIG_OK, "load saved");
	machine.saved = &saved_config;
	reads = 0;
	probed = 0;
	looking = 0;
	renumber = 0;
	item_count = 0;
	item_next = 0;
}

/* Adds one file of the list. */
static void
add_item(
	const char *name,
	uint64_t size,
	unsigned day,
	uint16_t place)
{
	struct zbl_boot_item item;

	memset(&item, 0, sizeof(item));
	snprintf(item.name, sizeof(item.name), "%s", name);
	item.size = size;
	item.modified = zbl_boot_seconds(2026, 12, day, 10, 0, 0);
	item.place = place;
	expect(zbl_boot_list_add(&list, &item), name);
	zbl_boot_list_sort(&list);
}

/* Starts the menu and opens the command line, reading the list when asked. */
static void
open_cli(void)
{
	zbl_menu_init(&menu, &machine);
	if (zbl_menu_open_cli(&menu) == ZBL_MENU_LIST)
		zbl_menu_listed(&menu, 1);
	zbl_menu_console_size(&menu, 80, 34);
}

/* Types one key with a name. */
static enum zbl_menu_action
press(
	enum zbl_menu_key_kind kind)
{
	struct zbl_menu_key key;

	memset(&key, 0, sizeof(key));
	key.kind = kind;
	return zbl_menu_key(&menu, &key);
}

/* Types one character with modifier keys held. */
static enum zbl_menu_action
type_char(
	char character,
	unsigned modifiers)
{
	struct zbl_menu_key key;

	memset(&key, 0, sizeof(key));
	key.kind = ZBL_MENU_KEY_CHARACTER;
	key.character = character;
	key.modifiers = modifiers;
	return zbl_menu_key(&menu, &key);
}

/* Does what the loader does until a key is waited for or something is to be started. */
static enum zbl_menu_action
follow(
	enum zbl_menu_action action)
{
	struct zbl_menu_directory_item item;
	struct zbl_ok_text path;
	unsigned turns;
	unsigned partition;
	int listing;

	for (turns = 0; turns < 1000U; turns++) {
		if (action == ZBL_MENU_RUN) {
			action = zbl_menu_run(&menu);
			continue;
		}

		if (action == ZBL_MENU_DISKS) {
			reads++;
			probed = zbl_menu_disks_probe(&menu);
			looking = strcmp(bottom_row(), "Looking for disks...") == 0;

			/* A key typed while the disks are read does nothing. */
			expect(type_char('x', 0) == ZBL_MENU_NONE, "a key while reading");
			if (renumber) {
				memset(&devices, 0, sizeof(devices));
				nvme_add();
				card_add();
				stick_add();
			}

			action = zbl_menu_disks_read(&menu);
			continue;
		}

		if (action == ZBL_MENU_DIRECTORY) {
			listing = zbl_menu_directory(&menu, &partition, &path);
			expect(listing, "a directory is listed");
			if (!listing)
				break;

			asked_partition = partition;
			memcpy(asked_path, path.bytes, path.length);
			asked_path[path.length] = '\0';

			memset(&item, 0, sizeof(item));
			item.ended = item_end;
			if (item_next < item_count)
				item = items[item_next++];
			action = zbl_menu_directory_take(&menu, &item);
			continue;
		}

		break;
	}

	expect(turns < 1000U, "the command comes to an end");
	return action;
}

/* Types a command and Enter and does what it asks. */
static enum zbl_menu_action
command(
	const char *line)
{
	const char *byte;

	for (byte = line; *byte != '\0'; byte++)
		type_char(*byte, 0);
	return follow(press(ZBL_MENU_KEY_ENTER));
}

/* Folds lines at 80 columns into rows, each ending in a new line. */
static const char *
folded(
	const char *text)
{
	static char rows[16384];
	size_t used = 0;
	size_t length;
	size_t at;
	size_t part;

	while (*text != '\0') {
		length = strcspn(text, "\n");
		at = 0;
		do {
			part = length - at;
			if (part > 80U)
				part = 80U;
			memcpy(rows + used, text + at, part);
			used += part;
			rows[used++] = '\n';
			at += part;
		} while (at < length);
		text += length;
		if (*text == '\n')
			text++;
	}
	rows[used] = '\0';
	return rows;
}

/* The rows under the last echo of a typed line. */
static const char *
output_after(
	const char *line)
{
	static char got[16384];
	static char echo[600];
	const struct zbl_ok_row *row;
	const char *first;
	size_t used = 0;
	size_t rows;
	size_t head;
	unsigned index;
	unsigned found = 0;
	int seen = 0;

	snprintf(echo, sizeof(echo), "ok %s", line);
	rows = (strlen(echo) + 79U) / 80U;
	first = folded(echo);
	head = strcspn(first, "\n");
	for (index = 0; index < ok_storage.screen.count; index++) {
		row = &ok_storage.screen.kept[(ok_storage.screen.first + index) % ZBL_OK_KEPT_MAX];
		if (row->length == head && strncmp(row->text, first, head) == 0) {
			found = index;
			seen = 1;
		}
	}
	expect(seen, "the line is echoed");

	got[0] = '\0';
	for (index = found + (unsigned)rows; seen && index < ok_storage.screen.count; index++) {
		row = &ok_storage.screen.kept[(ok_storage.screen.first + index) % ZBL_OK_KEPT_MAX];
		used += (size_t)snprintf(got + used, sizeof(got) - used, "%s\n", row->text);
	}

	return got;
}

/* Types a command and compares what it writes under its echo. */
static enum zbl_menu_action
expect_output(
	const char *line,
	const char *wanted)
{
	enum zbl_menu_action action;

	action = command(line);
	expect_text(line, output_after(line), folded(wanted));
	return action;
}

/* The last seen row that is not empty. */
static const char *
bottom_row(void)
{
	static char text[ZBL_OK_COLUMNS_MAX + 1];
	struct zbl_ok_view view;
	unsigned index;

	text[0] = '\0';
	for (index = 0; index < ok_storage.screen.rows; index++) {
		zbl_menu_console_row(&menu, index, &view);
		if (view.length != 0 || view.cursor >= 0)
			snprintf(text, sizeof(text), "%s", view.text);
	}
	return text;
}

/* The rows of a list of the disks, joined. */
static const char *
rows_of(
	enum zbl_ok_list which,
	unsigned disk,
	unsigned partition,
	unsigned marked)
{
	struct zbl_ok_list_request request;
	char row[ZBL_OK_LIST_ROW_SIZE];
	size_t used = 0;
	unsigned index;

	request.list = which;
	request.disk = disk;
	request.partition = partition;
	request.marked = marked;
	list_text[0] = '\0';
	for (index = 0; zbl_ok_list_row(&devices, &request, index, row); index++)
		used += (size_t)snprintf(list_text + used, sizeof(list_text) - used, "%s\n", row);
	return list_text;
}

/* Types a command and compares what it writes with the rows of a list. */
static void
expect_list(
	const char *line,
	enum zbl_ok_list which,
	unsigned disk,
	unsigned partition,
	unsigned marked)
{
	command(line);
	expect_text(line, output_after(line), folded(rows_of(which, disk, partition, marked)));
}

/* Compares the configuration a boot asked for. */
static void
expect_made(
	const char *what,
	const char *wanted)
{
	const struct zbl_config *result;
	static char got[ZBL_KERN_CONFIG_FILE_MAX + 1];

	result = zbl_menu_result(&menu);
	expect(result != NULL, what);
	if (result == NULL)
		return;
	memcpy(got, result->text, result->size);
	got[result->size] = '\0';
	expect_text(what, got, wanted);
}

/* Starts the names of the next directory, ended so after the last. */
static void
directory_set(
	enum zbl_menu_directory_end end)
{
	item_count = 0;
	item_next = 0;
	item_end = end;
}

/* Adds one name of the next directory, of 2026. */
static void
directory_name(
	const char *name,
	uint64_t size,
	unsigned month,
	unsigned day,
	unsigned hour,
	unsigned minute,
	int is_directory)
{
	struct zbl_menu_directory_item *item;

	item = &items[item_count++];
	memset(item, 0, sizeof(*item));
	item->ended = ZBL_MENU_DIRECTORY_MORE;
	item->name = name;
	item->size = size;
	item->modified = zbl_boot_seconds(2026, month, day, hour, minute, 0);
	item->is_directory = is_directory;
}

/* The lists, when they read the disks, and the partition they mark. */
static void
test_lists(void)
{
	machine_reset(PARTITION_CFG);
	open_cli();

	/* The probes read every disk anew with drivers put back. */
	expect_list("probe-scsi", ZBL_OK_LIST_PROBE, ZBL_OK_DISK_MAX, 0, ZBL_OK_PARTITION_MAX);
	expect(reads == 1 && probed == 1 && looking, "probe-scsi reads");
	expect_list("probe-scsi-all", ZBL_OK_LIST_PROBE, ZBL_OK_DISK_MAX, 0, ZBL_OK_PARTITION_MAX);
	expect(reads == 2 && probed == 1, "probe-scsi-all reads");

	/* The others read without probing. */
	expect_list("show-devs", ZBL_OK_LIST_DEVICES, ZBL_OK_DISK_MAX, 0, ZBL_OK_PARTITION_MAX);
	expect(reads == 3 && probed == 0, "show-devs reads");
	expect_list("devalias", ZBL_OK_LIST_ALIASES, ZBL_OK_DISK_MAX, 0, ZBL_OK_PARTITION_MAX);
	expect(reads == 4 && probed == 0, "devalias reads");

	/* Every partition, the one of the next start marked. */
	expect_list("partitions", ZBL_OK_LIST_PARTITIONS, ZBL_OK_DISK_MAX, 0, 2);
	expect(reads == 5, "partitions reads");
	expect(strstr(output_after("partitions"),
		      "\n* disk0:3    222 GB  zedBSD UFS  " ROOT_UUID " zedBSD\n") != NULL,
	       "the row of the root");

	/* One disk and one partition use the table there is. */
	expect_list("partitions disk0", ZBL_OK_LIST_PARTITIONS, 0, 0, 2);
	expect_list("partitions disk1:2", ZBL_OK_LIST_PARTITION, ZBL_OK_DISK_MAX, 4, 2);
	expect_list("partitions /pci@0/usb@14/storage@d/disk:1", ZBL_OK_LIST_PARTITION, ZBL_OK_DISK_MAX, 3, 2);
	expect(reads == 5, "no read for one disk");

	/* A list without an argument reads again. */
	expect_list("partitions", ZBL_OK_LIST_PARTITIONS, ZBL_OK_DISK_MAX, 0, 2);
	expect(reads == 6, "partitions reads again");

	/* What names no disk or partition. */
	expect_output("partitions disk7", "disk7: no such device.\n");
	expect_output("partitions disk0:7", "disk0 has no partition 7.\n");
	expect_output("partitions fred", "fred: no such device.\n");
	expect_output("partitions disk0,x", "Usage: partitions [DISK[:N]]\n");
	expect_output("partitions disk0 disk1", "Usage: partitions [DISK[:N]]\n");
	expect(reads == 6, "no read for errors");

	/* Another disk's partition is not marked until it is the root, and an image marks nothing. */
	expect_output("setenv boot-device disk0:1,rootfs-UAT-35.img", "boot-device = disk0:1,rootfs-UAT-35.img\n");
	expect_list("partitions", ZBL_OK_LIST_PARTITIONS, ZBL_OK_DISK_MAX, 0, ZBL_OK_PARTITION_MAX);
	expect_output("setenv boot-file disk0:1,vmunix-UAT-35", "boot-file = disk0:1,vmunix-UAT-35\n");
	expect_output("setenv boot-device disk1:2", "boot-device = disk1:2\n");
	expect_list("partitions", ZBL_OK_LIST_PARTITIONS, ZBL_OK_DISK_MAX, 0, 4);
}

/* The list the disks are chosen from. */
static void
test_show_disks(void)
{
	static char wanted[8192];

	machine_reset(PARTITION_CFG);
	open_cli();
	command("show-disks");
	expect(reads == 1 && probed == 0, "show-disks reads");
	expect_text("the list", output_after("show-disks"), folded(rows_of(ZBL_OK_LIST_SHOW_DISKS, ZBL_OK_DISK_MAX, 0, 2)));
	expect_text("asks", bottom_row(), "Enter Selection, q to quit: ");

	/* A letter not on the list does nothing. */
	expect(type_char('d', 0) == ZBL_MENU_NONE, "no fourth disk");
	expect(type_char('z', 0) == ZBL_MENU_NONE, "nor z");
	expect(press(ZBL_MENU_KEY_UP) == ZBL_MENU_NONE, "nor up");

	/* A letter takes that disk's path, which Control-Y puts on the line. */
	follow(type_char('b', 0));
	snprintf(wanted, sizeof(wanted), "%s", rows_of(ZBL_OK_LIST_SHOW_DISKS, ZBL_OK_DISK_MAX, 0, 2));
	strcat(wanted, "Enter Selection, q to quit: b\n" STICK_PATH " is chosen. Control-Y puts it on the line.\n");
	expect_text("chosen", output_after("show-disks"), folded(wanted));
	expect_text("the prompt", bottom_row(), "ok ");
	type_char('y', ZBL_BOOT_OVERRIDE_KMSG);
	expect_text("put", bottom_row(), "ok " STICK_PATH);
	type_char('u', ZBL_BOOT_OVERRIDE_KMSG);

	/* A capital letter is the same. */
	command("show-disks");
	follow(type_char('C', 0));
	type_char('y', ZBL_BOOT_OVERRIDE_KMSG);
	expect_text("the card", bottom_row(), "ok " CARD_PATH);
	type_char('u', ZBL_BOOT_OVERRIDE_KMSG);

	/* q, Escape and Enter choose nothing. */
	command("show-disks");
	follow(type_char('q', 0));
	expect(strstr(output_after("show-disks"), "Enter Selection, q to quit: q\n") != NULL, "q");
	expect(strstr(output_after("show-disks"), "chosen") == NULL, "nothing chosen");
	expect_text("back", bottom_row(), "ok ");
	command("show-disks");
	expect(follow(press(ZBL_MENU_KEY_ESCAPE)) == ZBL_MENU_DRAW, "escape");
	expect(zbl_menu_console(&menu), "still the command line");
	expect_text("back", bottom_row(), "ok ");
	command("show-disks");
	follow(press(ZBL_MENU_KEY_ENTER));
	expect(strstr(output_after("show-disks"), "chosen") == NULL, "Enter chooses nothing");

	/* What follows show-disks on a line runs after the choice. */
	command(": x show-disks boot ;");
	command("x");
	expect_text("asks in a word", bottom_row(), "Enter Selection, q to quit: ");
	expect(follow(type_char('a', 0)) == ZBL_MENU_BOOT, "boots after");

	/* Without a disk nothing is asked. */
	machine_reset(PARTITION_CFG);
	open_cli();
	memset(&devices, 0, sizeof(devices));
	command("show-disks");
	expect_text("no disks", output_after("show-disks"), folded(rows_of(ZBL_OK_LIST_SHOW_DISKS, ZBL_OK_DISK_MAX, 0, ZBL_OK_PARTITION_MAX)));
	expect_text("the prompt", bottom_row(), "ok ");
}

/* Every way a name is refused, and the ways another disk is named. */
static void
test_names(void)
{
	machine_reset(PARTITION_CFG);
	open_cli();

	expect_output("setenv boot-device disk3", "disk3: no such device.\n");
	expect_output("setenv boot-device disk3:2,x", "disk3: no such device.\n");
	expect_output("setenv boot-device net", "net: no such device.\n");
	expect_output("setenv boot-device /pci@9/disk:1", "/pci@9/disk: no such device.\n");
	expect_output("setenv boot-device disk0:7", "disk0 has no partition 7.\n");
	expect_output("setenv boot-device disk1:7", "disk1 has no partition 7.\n");
	expect_output("setenv boot-device disk0:2", "disk0:2 (zedBSD swap) holds no zedBSD.\n");
	expect_output("setenv boot-device disk1:1", "disk1:1 (EFI System) holds no zedBSD.\n");
	expect_output("setenv boot-device disk2", "disk2 has no zedBSD partition.\n");
	expect_output("setenv boot-device disk1:2,/boot/vmunix", "Only a kernel of disk0 can be started.\n");
	expect_output("setenv boot-file disk1:2,/boot/vmunix", "Only a kernel of disk0 can be started.\n");
	expect_output("boot disk1:2,/boot/vmunix",
		      "Boot device: disk1:2,/boot/vmunix  File and args:\n"
		      "Only a kernel of disk0 can be started." NO_DEVICE_TAIL);
	expect_output("printenv boot-device", "boot-device = disk0:3\n");

	/* The disk of the loader by its path, and a path to another disk. */
	expect_output("setenv boot-device " NVME_PATH ":3", "boot-device = disk0:3\n");
	expect_output("printenv boot-device", "boot-device = disk0:3\n");
	expect_output("setenv boot-file disk0:1,vmunix-UAT-35", "boot-file = disk0:1,vmunix-UAT-35\n");
	expect_output("setenv boot-device " STICK_PATH ":2", "boot-device = disk1:2\n");
	expect_output("printenv boot-device", "boot-device = disk1:2\n");
	expect_output("setenv boot-device disk0:3", "boot-device = disk0:3\n");
	expect_output("printenv boot-device", "boot-device = disk0:3\n");

	/* A zedBSD partition of the loader's disk the loader cannot use. */
	machine_reset(PARTITION_CFG);
	open_cli();
	memset(&devices, 0, sizeof(devices));
	nvme_add();
	partition_add(4U, GIB, ZBL_OK_PARTITION_ZEDBSD_UFS, SPARE_UUID, "");
	expect_output("setenv boot-device disk0:4", "disk0:4 cannot be read as a zedBSD partition.\n");

	/* Two zedBSD partitions on another disk need their number. */
	machine_reset(PARTITION_CFG);
	open_cli();
	memset(&devices, 0, sizeof(devices));
	nvme_add();
	stick_add();
	partition_add(3U, GIB, ZBL_OK_PARTITION_ZEDBSD_UFS, SPARE_UUID, "");
	expect_output("setenv boot-device disk1", "disk1 has 2 zedBSD partitions. Say which: disk1:2 or disk1:3.\n");

	/* A partition that has a twin cannot be told apart from it. */
	machine_reset(PARTITION_CFG);
	open_cli();
	snprintf(devices.partitions[4].uuid, sizeof(devices.partitions[4].uuid), "%s", "9A5D327A-15FF-4947-B156-C3F9C9A7965A");
	expect_output("setenv boot-device disk1:2", "disk1:2 has the same PARTUUID as disk0:3, so they cannot be told apart.\n");

	/* A table whose first disk is not the loader's one is not taken for disk0. */
	machine_reset(PARTITION_CFG);
	machine.partuuid = "11111111-2222-4333-8444-555566667777";
	open_cli();
	expect_output("setenv boot-device disk0:2", "disk0 has no zedBSD partition 2.\n");
	expect_output("setenv boot-file disk0:1,vmunix-UAT-35", "boot-file = disk0:1,vmunix-UAT-35\n");
	expect_output("setenv boot-device disk1:2", "boot-device = disk1:2\n");
	expect_output("printenv boot-device", "boot-device = disk1:2\n");
}

/* boot of a system on another disk, which takes a kernel of the loader's disk. */
static void
test_boot_other(void)
{
	static const char *const line = "Boot device: disk1:2  File and args: disk0:1,/vmunix-UAT-35 " BOOT_ARGS "\n";

	/* The kernel written with it. */
	machine_reset(PARTITION_CFG);
	open_cli();
	expect(expect_output("boot disk1:2 disk0:1,vmunix-UAT-35", line) == ZBL_MENU_BOOT, "with a kernel");
	expect(reads == 1, "one read");
	expect_made("the made text",
		    "kernel=vmunix-UAT-35\nrootpart=PARTUUID=" STICK_ROOT_UUID "\n" SWAP_LINE "login=graphical\n");

	/* A name of the loader's disk without its partition's. */
	machine_reset(PARTITION_CFG);
	open_cli();
	expect(expect_output("boot disk1 vmunix-UAT-35", line) == ZBL_MENU_BOOT, "the only zedBSD partition");
	expect_made("the made text",
		    "kernel=vmunix-UAT-35\nrootpart=PARTUUID=" STICK_ROOT_UUID "\n" SWAP_LINE "login=graphical\n");

	/* Without a kernel of the loader's disk it says how. */
	machine_reset(PARTITION_CFG);
	open_cli();
	expect(expect_output("boot disk1:2",
			     "Boot device: disk1:2  File and args:\n"
			     "Name a kernel of disk0:1 too: boot disk1:2 disk0:1,NAME" NO_DEVICE_TAIL) == ZBL_MENU_DRAW, "no kernel");
	expect_output("printenv boot-device", "boot-device = disk0:3\n");
	expect_output("boot disk1:2 /boot/vmunix.old",
		      "Boot device: disk1:2  File and args: /boot/vmunix.old\n"
		      "Only a kernel of disk0 can be started.\n"
		      "\n"
		      "Can't open boot file\n"
		      "\n");
	expect_output("printenv boot-file", "boot-file = /boot/vmunix\n");

	/* Over an image the current kernel is the loader's, so nothing more is needed. */
	machine_reset(IMAGE_CFG);
	open_cli();
	expect(expect_output("boot disk1:2", line) == ZBL_MENU_BOOT, "from an image");
	expect_made("the made text",
		    "kernel=vmunix-UAT-35\nrootpart=PARTUUID=" STICK_ROOT_UUID "\n" SWAP_LINE "login=graphical\n");

	/* A refusal of the loader takes the choice back. */
	zbl_menu_refuse(&menu, "No.");
	expect_output("printenv boot-device", "boot-device = disk0:1,rootfs-UAT-35.img\n");

	/* A boot of a word of one's own takes the settings only once. */
	machine_reset(PARTITION_CFG);
	open_cli();
	command(": other boot disk1:2 disk0:1,vmunix-UAT-35 kmsg=console ;");
	expect(command("other") == ZBL_MENU_BOOT, "the word boots");
	expect_made("with its words",
		    "kernel=vmunix-UAT-35\nrootpart=PARTUUID=" STICK_ROOT_UUID "\n" SWAP_LINE "login=graphical\nkmsg=console\n");
	zbl_menu_refuse(&menu, "No.");
	expect_output("printenv boot-device", "boot-device = disk0:3\n");
}

/* setenv, printenv and set-default with a root on another disk. */
static void
test_setenv_other(void)
{
	machine_reset(PARTITION_CFG);
	open_cli();
	expect_output("setenv boot-device disk1:2", "Choose a kernel of disk0:1 first: setenv boot-file disk0:1,NAME\n");
	expect_output("printenv boot-device", "boot-device = disk0:3\n");
	expect_output("setenv boot-file disk0:1,vmunix-UAT-35", "boot-file = disk0:1,vmunix-UAT-35\n");
	expect_output("setenv boot-device disk1:2", "boot-device = disk1:2\n");
	expect_output("printenv boot-device", "boot-device = disk1:2\n");
	expect_output("printenv boot-file", "boot-file = disk0:1,vmunix-UAT-35\n");
	expect_output("setenv boot-file /boot/vmunix", "Only a kernel of disk0 can be started.\n");
	expect(command("boot") == ZBL_MENU_BOOT, "boot");
	expect_text("its line", output_after("boot"), folded("Boot device: disk1:2  File and args: disk0:1,/vmunix-UAT-35 " BOOT_ARGS "\n"));
	expect_made("the made text",
		    "kernel=vmunix-UAT-35\nrootpart=PARTUUID=" STICK_ROOT_UUID "\n" SWAP_LINE "login=graphical\n");

	/* A saved root of another disk is named by its PARTUUID until the disks are read. */
	machine_reset("kernel=vmunix-UAT-35\nrootpart=PARTUUID=" STICK_ROOT_UUID "\n");
	open_cli();
	expect_output("printenv boot-device", "boot-device = PARTUUID=" STICK_ROOT_UUID "\n");
	expect(command("boot") == ZBL_MENU_BOOT, "boot");
	expect_text("by its PARTUUID", output_after("boot"),
		    folded("Boot device: PARTUUID=" STICK_ROOT_UUID "  File and args: disk0:1,/vmunix-UAT-35\n"));
	expect_made("unchanged", "kernel=vmunix-UAT-35\nrootpart=PARTUUID=" STICK_ROOT_UUID "\n");
	zbl_menu_refuse(&menu, "No.");
	expect_list("partitions", ZBL_OK_LIST_PARTITIONS, ZBL_OK_DISK_MAX, 0, 4);
	expect_output("printenv boot-device", "boot-device = disk1:2\n");
	expect_output("setenv boot-device disk0:3", "boot-device = disk0:3\n");
	expect_output("set-default boot-device", "boot-device = disk1:2\n");
	expect_output("printenv boot-device", "boot-device = disk1:2\n");

	/* A disk that is gone is named by the PARTUUID that is still chosen. */
	devices.disk_count = 1;
	devices.partition_count = 3;
	expect_output("printenv boot-device", "boot-device = PARTUUID=" STICK_ROOT_UUID "\n");
}

/* Reading again may number the disks anew; the chosen partition does not change. */
static void
test_renumber(void)
{
	machine_reset(PARTITION_CFG);
	open_cli();
	command("setenv boot-file disk0:1,vmunix-UAT-35");
	command("setenv boot-device disk1:2");
	renumber = 1;
	expect_list("partitions", ZBL_OK_LIST_PARTITIONS, ZBL_OK_DISK_MAX, 0, 4);
	expect_output("printenv boot-device", "boot-device = disk2:2\n");
	expect(command("boot") == ZBL_MENU_BOOT, "boot");
	expect_made("the same partition",
		    "kernel=vmunix-UAT-35\nrootpart=PARTUUID=" STICK_ROOT_UUID "\n" SWAP_LINE "login=graphical\n");
}

/* A medium that has no zedBSD partition of its own starts the system of the NVMe disk. */
static void
test_stick_boot(void)
{
	machine_reset(STICK_CFG);
	machine.partuuid = STICK_EFI_UUID;
	machine.partition_count = 0;
	open_cli();
	memset(&devices, 0, sizeof(devices));
	disk_add(STICK_PATH, 13U, 0xdU, 0, 57U * GIB, "SanDisk Ultra 1.00");
	partition_add(1U, 1024U * MIB, ZBL_OK_PARTITION_EFI, STICK_EFI_UUID, "");
	nvme_add();
	expect(expect_output("boot disk1", "Boot device: disk1:3  File and args: disk0:1,/vmunix-UAT-35\n") == ZBL_MENU_BOOT, "boot");
	expect_made("the made text", "kernel=vmunix-UAT-35\nrootpart=PARTUUID=" ROOT_UUID "\n");
}

/* dir of a partition: its names, its errors and stopping at the end of a page. */
static void
test_directory(void)
{
	static char names[60][16];
	static char wanted[4096];
	struct zbl_ok_text path;
	unsigned partition;
	unsigned index;
	size_t used;

	machine_reset(PARTITION_CFG);
	open_cli();

	/* Names padded to 32 columns, sizes to the right in 8, the dates; a directory only its name. */
	directory_set(ZBL_MENU_DIRECTORY_ALL);
	directory_name("vmunix", 5U * MIB, 12, 31, 9, 12, 0);
	directory_name("vmunix.old", 5U * MIB, 12, 30, 22, 40, 0);
	directory_name("modules", 0, 12, 1, 0, 0, 1);
	directory_name("a-name-that-is-longer-than-32-columns", 100U * 1024U, 1, 5, 8, 0, 0);
	expect_output("dir disk0:3,/boot",
		      "vmunix                              5 MB  Dec 31 09:12\n"
		      "vmunix.old                          5 MB  Dec 30 22:40\n"
		      "modules/\n"
		      "a-name-that-is-longer-than-32-columns   100 KB  Jan 5 08:00\n");
	expect(reads == 1, "the table is read once");
	expect(asked_partition == 2 && strcmp(asked_path, "/boot") == 0, "disk0:3 /boot");

	/* The top of the only zedBSD partition, and a path of either slash. */
	directory_set(ZBL_MENU_DIRECTORY_ALL);
	expect_output("dir disk0", "No files.\n");
	expect(asked_partition == 2 && strcmp(asked_path, "/") == 0, "the top");
	directory_set(ZBL_MENU_DIRECTORY_ALL);
	expect_output("dir DISK1:2,\\etc", "No files.\n");
	expect(asked_partition == 4 && strcmp(asked_path, "/etc") == 0, "disk1:2 /etc");
	directory_set(ZBL_MENU_DIRECTORY_ALL);
	expect_output("dir disk0:1,EFI", "No files.\n");
	expect(asked_partition == 0 && strcmp(asked_path, "/EFI") == 0, "any kind of partition");
	expect(reads == 1, "the table is kept");

	/* The ends that are errors. */
	directory_set(ZBL_MENU_DIRECTORY_NOT_FOUND);
	expect_output("dir disk0:3,/etcx", "/etcx was not found on disk0:3.\n");
	directory_set(ZBL_MENU_DIRECTORY_NOT_DIRECTORY);
	expect_output("dir disk0:3,/etc/rc", "/etc/rc is not a directory.\n");
	directory_set(ZBL_MENU_DIRECTORY_NO_FILE_SYSTEM);
	expect_output("dir disk0:2", "disk0:2 (zedBSD swap) has no file system that can be read.\n");
	directory_set(ZBL_MENU_DIRECTORY_IO);
	directory_name("etc", 0, 12, 1, 0, 0, 1);
	expect_output("dir disk0:3", "etc/\ndisk0:3 could not be read.\n");

	/* Names that are no partition. */
	expect_output("dir disk2", "disk2 has no zedBSD partition.\n");
	expect_output("dir disk0:9", "disk0 has no partition 9.\n");
	expect_output("dir disk5:1", "disk5: no such device.\n");

	/* More names than a page stop; a key takes the next page. */
	directory_set(ZBL_MENU_DIRECTORY_ALL);
	used = 0;
	for (index = 0; index < 60U; index++) {
		snprintf(names[index], sizeof(names[index]), "d%u", index);
		directory_name(names[index], 0, 12, 1, 0, 0, 1);
		used += (size_t)snprintf(wanted + used, sizeof(wanted) - used, "d%u/\n", index);
	}

	command("dir disk0:3");
	expect(strncmp(bottom_row(), "More", 4) == 0, "paused");
	expect(zbl_menu_directory(&menu, &partition, &path), "the directory is open");
	follow(press(ZBL_MENU_KEY_PAGE_DOWN));
	follow(type_char(' ', 0));
	follow(type_char(' ', 0));
	expect_text("all pages", output_after("dir disk0:3"), folded(wanted));

	/* q stops the list, and no directory is asked for. */
	directory_set(ZBL_MENU_DIRECTORY_ALL);
	for (index = 0; index < 60U; index++)
		directory_name(names[index], 0, 12, 1, 0, 0, 1);
	command("dir disk0:3");
	follow(type_char('q', 0));
	expect(!zbl_menu_directory(&menu, &partition, &path), "closed");
	expect_text("the prompt", bottom_row(), "ok ");

	/* A name that is not a partition's is the list of the kernels and images. */
	expect(command("dir UAT") == ZBL_MENU_DRAW, "dir of a word");
	expect(strstr(output_after("dir UAT"), "vmunix-UAT-35") != NULL, "the files");
}

/* The new commands in help, and boot's words for a partition. */
static void
test_help(void)
{
	machine_reset(PARTITION_CFG);
	open_cli();
	expect_output("help probe-scsi", "probe-scsi            look again for the disks, by what they hang on\n");
	expect_output("help probe-scsi-all", "probe-scsi            look again for the disks, by what they hang on\n");
	expect_output("help partitions", "partitions [DISK[:N]] list the partitions\n");
	expect_output("help show-disks", "show-disks            list the disks and choose one for Control-Y\n");
	expect_output("help devalias", "devalias              list the short names\n");
	expect_output("help show-devs", "show-devs             list the device paths\n");
	command("help");
	expect(strstr(output_after("help"),
		      "save                  save the settings as the usual ones\n"
		      "probe-scsi            look again for the disks, by what they hang on\n"
		      "partitions [DISK[:N]] list the partitions\n"
		      "show-disks            list the disks and choose one for Control-Y\n"
		      "devalias              list the short names\n"
		      "show-devs             list the device paths\n"
		      "dir DISK:N[,PATH]     list a directory\n"
		      "dir [PART]            list the kernels and images\n") != NULL,
	       "the lines before dir");
	command("help boot");
	expect(strstr(output_after("help boot"), "DEVICE is a name of partitions, as disk0:3, or disk0:1,IMAGE.") != NULL, "boot's DEVICE");
	expect(reads == 0, "help reads nothing");
}
