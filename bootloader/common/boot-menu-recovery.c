/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot menu's screens of a recovery and of a start that failed.
 *
 * A recovery boots a system image of the boot volume with a text console.
 * Its configuration is made from an empty one, so that no line of the saved
 * settings, broken or unwise, can stop it, and the person's choices have no
 * part in it.
 *
 * After a failed start the loader gives the configuration it tried, which is
 * copied, and the reason it failed.  The screen offers what can be done next;
 * nothing is started by itself.  Both kinds of start are made in the menu's
 * special room, apart from the choices' own.
 */

#include "bootloader/common/boot-menu-internal.h"

/* The line that names the images, the lines while there are none, and the code of a gap. */
#define CODE_GROUP_IMAGE (MENU_CODE_UNSELECTABLE + 0x180U)
#define CODE_RECOVERY_READING (MENU_CODE_UNSELECTABLE + 0x181U)
#define CODE_RECOVERY_NONE (MENU_CODE_UNSELECTABLE + 0x182U)
#define CODE_FAILED_GAP MENU_CODE_UNSELECTABLE

/* The rows of the failed screen. */
#define CODE_FAILED_KERNEL 1U
#define CODE_FAILED_CHOOSE 2U
#define CODE_FAILED_BEFORE 3U
#define CODE_FAILED_RECOVERY 4U
#define CODE_FAILED_CLI 5U
#define CODE_FAILED_RESTART 6U

/* The kernel a partition keeps from before, as it is named and as it is written. */
#define OLD_KERNEL_NAME "vmunix.old"
#define OLD_KERNEL_VALUE "rootpart:/boot/vmunix.old"

/* What stops a recovery whose image has no system, and the warnings' beginnings. */
#define TEXT_NO_IMAGE "No system image on the EFI partition. Copy rootfs-VERSION.img, vmunix-VERSION and data.img to it."
#define TEXT_UNWRITTEN "These settings cannot be written: "
#define TEXT_UNUSABLE "These settings cannot be used: "

static int image_is(const struct zbl_boot_item *item);
static const struct zbl_boot_item *image_kernel(const struct zbl_menu *menu, const char *image);
static const struct zbl_boot_item *data_named(const struct zbl_menu *menu, const char *name);
static const struct zbl_boot_item *recovery_data(const struct zbl_menu *menu);
static int kernel_before_offered(struct zbl_menu *menu);
static int same_string(const char *first, const char *second);
static enum zbl_menu_action special_boot(struct zbl_menu *menu);
static enum zbl_menu_action special_refuse(struct zbl_menu *menu, const char *head, const char *reason);
static enum zbl_menu_action kernel_before_boot(struct zbl_menu *menu);

/*
 * Shows why a start failed and what can be done.
 *
 * The configuration tried may be one of the menu's own, so it is copied
 * before anything changes.  The choices made so far stay, the countdown is
 * over and nothing is left behind the screen shown.  A start asked for on
 * the command line shows the reason there instead, and its settings go back
 * to those before it.
 */
enum zbl_menu_action
zbl_menu_fail(
	struct zbl_menu *menu,
	const char *reason,
	const struct zbl_config *tried)
{
	struct menu_text failure;
	enum zbl_menu_action action;

	/* Refuses a call without its menu. */
	if (menu == NULL)
		return ZBL_MENU_NONE;

	/* A start asked for on the command line goes back to it. */
	if (menu->ok_started) {
		action = menu_cli_failed(menu, reason);
		return action;
	}

	/* Takes what was tried. */
	menu->tried_known = 0;
	if (tried != NULL) {
		menu_config_copy(&menu->tried, tried);
		menu->tried_known = 1;
	}

	/* Keeps the reason, cut to the room. */
	menu_text_start(&failure, menu->failure, sizeof(menu->failure));
	if (reason != NULL)
		menu_text(&failure, reason);

	/* Nothing counts down, and an older refusal is gone. */
	menu->seconds = 0U;
	menu->note[0] = '\0';
	menu->refused = 0;

	/* Shows the screen of the failure. */
	action = menu_start_over(menu, ZBL_MENU_FAILED);

	/* Reports a disk to read, or a screen to draw. */
	return action;
}

/*
 * Makes the rows of the recovery: the images of the boot volume.
 */
void
menu_recovery_fill(
	struct zbl_menu *menu)
{
	const struct zbl_boot_list *list;
	uint32_t index;
	int found;
	int image;

	/* Before the disk is read there is one line. */
	if (!menu->listed) {
		menu_show_add(menu, CODE_RECOVERY_READING);
		return;
	}

	/* Lists the images in the order of the list. */
	menu_show_add(menu, CODE_GROUP_IMAGE);
	list = menu->machine->list;
	found = 0;
	for (index = 0U; index < list->count; index++) {
		image = image_is(&list->items[list->order[index]]);
		if (!image)
			continue;

		/* Lists it. */
		menu_show_add(menu, list->order[index]);
		found = 1;
	}

	/* No image says so. */
	if (!found)
		menu_show_add(menu, CODE_RECOVERY_NONE);
}

/*
 * Words a row of the recovery; an image that lacks its kernel or a data image
 * is off and says which.
 */
void
menu_recovery_row(
	const struct zbl_menu *menu,
	unsigned code,
	struct zbl_menu_row *row)
{
	const struct zbl_boot_item *item;
	const struct zbl_boot_item *kernel;
	const struct zbl_boot_item *data;
	const char *version;
	struct menu_text detail;
	size_t version_length;

	/* A line that cannot be selected is the group or a message. */
	if (code >= MENU_CODE_UNSELECTABLE) {
		row->kind = ZBL_MENU_ROW_GROUP;
		if (code == CODE_GROUP_IMAGE)
			menu_row_name(row, "Image");
		else if (code == CODE_RECOVERY_READING)
			menu_row_name(row, "Reading the disk.");
		else
			menu_row_name(row, "No system was found.");

		return;
	}

	/* An image is named by its file. */
	item = &menu->machine->list->items[code];
	row->kind = ZBL_MENU_ROW_ITEM;
	menu_row_name(row, item->name);

	/* Both a kernel of its version and a data image must be there. */
	kernel = image_kernel(menu, item->name);
	data = recovery_data(menu);
	if (kernel == NULL) {
		row->off = 1;
		menu_row_detail(row, "no kernel of this version");
		return;
	}

	/* Without data there is nowhere to write. */
	if (data == NULL) {
		row->off = 1;
		menu_row_detail(row, "no data image");
		return;
	}

	/* The version of the image's name, if it has one. */
	menu_text_start(&detail, row->detail, sizeof(row->detail));
	version = NULL;
	version_length = zbl_boot_name_version(item->name, &version);
	if (version_length != 0U)
		menu_text_bytes(&detail, version, version_length);
}

/*
 * Boots the recovery of the image of a row, made from an empty configuration.
 */
enum zbl_menu_action
menu_recovery_enter(
	struct zbl_menu *menu,
	unsigned code)
{
	const struct zbl_boot_item *item;
	const struct zbl_boot_item *kernel;
	const struct zbl_boot_item *data;
	enum zbl_config_result error;
	enum zbl_menu_action action;
	const char *reason;

	/* The row's image, with its kernel and data. */
	item = &menu->machine->list->items[code];
	kernel = image_kernel(menu, item->name);
	data = recovery_data(menu);
	if (kernel == NULL || data == NULL)
		return ZBL_MENU_NONE;

	/* Writes the image, data and kernel into an empty configuration. */
	menu->special.size = 0U;
	error = zbl_config_choose_image(&menu->special, &menu->scratch, item->name, data->name, kernel->name);

	/* Then a text login with the kernel's messages, and a shell as the first program. */
	if (error == ZBL_CONFIG_OK)
		error = zbl_config_set(&menu->special, "login", "console");
	if (error == ZBL_CONFIG_OK)
		error = zbl_config_set(&menu->special, "kmsg", "console");
	if (error == ZBL_CONFIG_OK)
		error = zbl_config_set(&menu->special, "init", "/bin/sh");

	/* A configuration that cannot be written stays on the screen. */
	if (error != ZBL_CONFIG_OK) {
		reason = zbl_config_result_name(error);
		action = special_refuse(menu, TEXT_UNWRITTEN, reason);
		return action;
	}

	/* Boots it. */
	action = special_boot(menu);

	/* Reports the boot, or the screen with a refusal. */
	return action;
}

/*
 * Gives the recovery's warning: nothing unless the disk holds no image.
 */
const char *
menu_recovery_warning(
	const struct zbl_menu *menu)
{
	size_t index;

	/* The line that says no system was found carries the warning. */
	for (index = 0U; index < menu->shown_count; index++) {
		if (menu->shown[index] == CODE_RECOVERY_NONE)
			return TEXT_NO_IMAGE;
	}

	/* No warning. */
	return "";
}

/*
 * Makes the rows of the failed screen.
 */
void
menu_failed_fill(
	struct zbl_menu *menu)
{
	int offered;

	/* The kernel before, when the disk has one for what was tried. */
	offered = kernel_before_offered(menu);
	if (offered)
		menu_show_add(menu, CODE_FAILED_KERNEL);

	/* Another choice is always there. */
	menu_show_add(menu, CODE_FAILED_CHOOSE);

	/* The settings before, when they differ from what was tried. */
	offered = menu_failed_before_offered(menu);
	if (offered)
		menu_show_add(menu, CODE_FAILED_BEFORE);

	/* The ways to repair, then the way out. */
	menu_show_add(menu, CODE_FAILED_RECOVERY);
	menu_show_add(menu, CODE_FAILED_CLI);
	menu_show_add(menu, CODE_FAILED_GAP);
	menu_show_add(menu, CODE_FAILED_RESTART);
}

/*
 * Words a row of the failed screen.
 */
void
menu_failed_row(
	const struct zbl_menu *menu,
	unsigned code,
	struct zbl_menu_row *row)
{
	/* The gap has nothing to word, and the menu's state is not read. */
	(void)menu;
	if (code == CODE_FAILED_GAP)
		return;

	/* Every other row can be taken. */
	row->kind = ZBL_MENU_ROW_ITEM;

	/* Words each row by what it does. */
	switch (code) {
	case CODE_FAILED_KERNEL:
		menu_row_name(row, "Start the kernel before");
		menu_row_detail(row, OLD_KERNEL_NAME);
		break;
	case CODE_FAILED_CHOOSE:
		menu_row_name(row, "Choose what to start");
		break;
	case CODE_FAILED_BEFORE:
		menu_row_name(row, "Start with the settings before");
		menu_row_detail(row, "zedbsd.bak");
		break;
	case CODE_FAILED_RECOVERY:
		menu_row_name(row, "Recovery");
		break;
	case CODE_FAILED_CLI:
		menu_row_name(row, "Command line");
		break;
	default:
		menu_row_name(row, "Restart");
		break;
	}
}

/*
 * Does what Enter does on a row of the failed screen.
 */
enum zbl_menu_action
menu_failed_enter(
	struct zbl_menu *menu,
	unsigned code)
{
	enum zbl_menu_action action;

	/* Each row starts, goes on or asks the loader to act. */
	switch (code) {
	case CODE_FAILED_KERNEL:
		action = kernel_before_boot(menu);
		break;
	case CODE_FAILED_CHOOSE:
		action = menu_go(menu, ZBL_MENU_CUSTOM);
		break;
	case CODE_FAILED_BEFORE:
		menu_base_set(menu, menu->machine->before);
		action = menu_go(menu, ZBL_MENU_CUSTOM);
		break;
	case CODE_FAILED_RECOVERY:
		action = menu_go(menu, ZBL_MENU_RECOVERY);
		break;
	case CODE_FAILED_CLI:
		action = menu_go(menu, ZBL_MENU_CLI);
		break;
	default:
		action = ZBL_MENU_RESTART;
		break;
	}

	/* Reports the action. */
	return action;
}

/*
 * Takes Escape on the failed screen: it goes to the main screen, with nothing
 * behind it.  Returns 0 for any other key.
 */
int
menu_failed_key(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key,
	enum zbl_menu_action *action)
{
	/* Only Escape is the screen's own. */
	if (key->kind != ZBL_MENU_KEY_ESCAPE)
		return 0;

	/* Shows the main screen. */
	*action = menu_start_over(menu, ZBL_MENU_MAIN);

	/* Reports the key used. */
	return 1;
}

/*
 * Reports whether the failed screen offers the settings before: they can be
 * booted and differ from what was tried.
 */
int
menu_failed_before_offered(
	const struct zbl_menu *menu)
{
	int same;

	/* Settings that cannot be booted are not offered. */
	if (!menu->before_good)
		return 0;

	/* Settings equal to the ones tried offer nothing new. */
	if (menu->tried_known) {
		same = menu_config_same(menu->machine->before, &menu->tried);
		if (same)
			return 0;
	}

	/* Reports settings worth a row. */
	return 1;
}

/* Reports whether an item of the list is a system image of the boot volume. */
static int
image_is(
	const struct zbl_boot_item *item)
{
	/* Only the boot volume's system images count. */
	if (item->kind != ZBL_BOOT_ITEM_SYSTEM || item->place != ZBL_BOOT_PLACE_FAT)
		return 0;

	/* Reports an image. */
	return 1;
}

/* Gives the first kernel of the boot volume that goes with an image, or NULL. */
static const struct zbl_boot_item *
image_kernel(
	const struct zbl_menu *menu,
	const char *image)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	uint32_t index;
	int pairs;

	/* Looks at the kernels of the boot volume in the order of the list. */
	list = menu->machine->list;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		if (item->kind != ZBL_BOOT_ITEM_KERNEL || item->place != ZBL_BOOT_PLACE_FAT)
			continue;

		/* Its version must be the image's. */
		pairs = zbl_boot_names_pair(item->name, image);
		if (pairs)
			return item;
	}

	/* No kernel goes with it. */
	return NULL;
}

/* Gives the data image of the boot volume with a name, the case not mattering, or NULL. */
static const struct zbl_boot_item *
data_named(
	const struct zbl_menu *menu,
	const char *name)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	uint32_t index;
	size_t length;
	int same;

	/* Measures the name looked for. */
	length = 0U;
	while (name[length] != '\0')
		length++;

	/* Looks among the data images. */
	list = menu->machine->list;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		if (item->kind != ZBL_BOOT_ITEM_DATA || item->place != ZBL_BOOT_PLACE_FAT)
			continue;

		/* Compares its name. */
		same = menu_name_is(name, length, item->name);
		if (same)
			return item;
	}

	/* No data image has the name. */
	return NULL;
}

/* Gives a recovery's data: data-recovery.img, else data.img, else the first data image; NULL when there is none. */
static const struct zbl_boot_item *
recovery_data(
	const struct zbl_menu *menu)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	uint32_t index;

	/* A data image kept apart for recovery comes first. */
	item = data_named(menu, "data-recovery.img");
	if (item != NULL)
		return item;

	/* Then the usual one. */
	item = data_named(menu, "data.img");
	if (item != NULL)
		return item;

	/* Then the first of the list. */
	list = menu->machine->list;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		if (item->kind == ZBL_BOOT_ITEM_DATA && item->place == ZBL_BOOT_PLACE_FAT)
			return item;
	}

	/* No data image at all. */
	return NULL;
}

/*
 * Reports whether the failed screen offers the kernel before: what was tried
 * can be booted, its system is a partition of the disk that keeps a
 * vmunix.old, and that was not the kernel tried.
 */
static int
kernel_before_offered(
	struct zbl_menu *menu)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	struct zbl_config_report report;
	struct menu_system system;
	struct menu_kernel kernel;
	uint32_t index;
	uint16_t number;
	int passed;
	int same;
	int tried;

	/* Nothing tried, or a disk not read, offers nothing. */
	if (!menu->tried_known || !menu->listed)
		return 0;

	/* What was tried must be a configuration that can be booted. */
	passed = zbl_config_check(menu->tried.text, menu->tried.size, ZBL_CONFIG_FOR_BOOT, menu->machine->uuid, &menu->workspace, &report);
	if (!passed)
		return 0;

	/* Its system must be a partition of this disk. */
	menu_system_of(menu, &menu->tried, &system);
	if (system.kind != ZBL_MENU_SYSTEM_PARTITION)
		return 0;

	/* Looks for that partition's vmunix.old; UFS tells the cases apart. */
	number = menu->machine->partitions[system.partition].number;
	menu_kernel_of(menu, &menu->tried, &kernel);
	list = menu->machine->list;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		if (item->kind != ZBL_BOOT_ITEM_KERNEL || item->place != number)
			continue;

		/* Another name is another kernel. */
		same = same_string(item->name, OLD_KERNEL_NAME);
		if (!same)
			continue;

		/* The one tried is no other. */
		tried = menu_kernel_is(&kernel, item);
		if (tried)
			return 0;

		/* Reports a kernel before to start. */
		return 1;
	}

	/* The partition keeps none. */
	return 0;
}

/* Reports whether two strings are the same byte for byte. */
static int
same_string(
	const char *first,
	const char *second)
{
	size_t index;

	/* Compares until either ends. */
	for (index = 0U; first[index] != '\0'; index++) {
		if (first[index] != second[index])
			return 0;
	}

	/* The other must end there too. */
	if (second[index] != '\0')
		return 0;

	/* Reports the same string. */
	return 1;
}

/* Boots the special configuration when the loader's parsers take it, and says why when not. */
static enum zbl_menu_action
special_boot(
	struct zbl_menu *menu)
{
	struct zbl_config_report report;
	enum zbl_menu_action action;
	int passed;

	/* Only a configuration that can be booted is booted. */
	passed = zbl_config_check(menu->special.text, menu->special.size, ZBL_CONFIG_FOR_BOOT, menu->machine->uuid, &menu->workspace, &report);
	if (!passed) {
		action = special_refuse(menu, TEXT_UNUSABLE, report.reason);
		return action;
	}

	/* Gives it to the loader. */
	menu->result = &menu->special;

	/* Reports the boot. */
	return ZBL_MENU_BOOT;
}

/* Refuses the special configuration and keeps the screen. */
static enum zbl_menu_action
special_refuse(
	struct zbl_menu *menu,
	const char *head,
	const char *reason)
{
	char sentence[ZBL_MENU_TEXT_SIZE];
	struct menu_text text;

	/* Words the refusal. */
	menu_text_start(&text, sentence, sizeof(sentence));
	menu_text(&text, head);
	menu_text(&text, reason);
	menu_text(&text, ".");

	/* Shows it until the next key. */
	zbl_menu_refuse(menu, sentence);

	/* Reports the screen to draw. */
	return ZBL_MENU_DRAW;
}

/* Boots what was tried with the kernel before in place of its own. */
static enum zbl_menu_action
kernel_before_boot(
	struct zbl_menu *menu)
{
	enum zbl_config_result error;
	enum zbl_menu_action action;
	const char *reason;

	/* Takes what was tried and names the kernel before. */
	menu_config_copy(&menu->special, &menu->tried);
	error = zbl_config_set(&menu->special, "kernel", OLD_KERNEL_VALUE);
	if (error != ZBL_CONFIG_OK) {
		reason = zbl_config_result_name(error);
		action = special_refuse(menu, TEXT_UNWRITTEN, reason);
		return action;
	}

	/* Boots it. */
	action = special_boot(menu);

	/* Reports the boot, or the screen with a refusal. */
	return action;
}
