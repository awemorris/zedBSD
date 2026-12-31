/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * From the boot menu's choices to a configuration.
 *
 * The menu holds the saved text, called the base, and the things chosen in
 * its place: a system, a kernel and a data image, and the lines changed by
 * hand.  Every change makes the configuration again from a copy of the base,
 * so nothing of an earlier choice stays behind, and a menu with nothing
 * chosen gives back the base byte for byte.  Every line is written through
 * boot-config-edit.h.  A saved text the loader would not boot is the base
 * without the lines its parsers cannot use.
 *
 * The made text is then checked, and the first thing that stops it being
 * booted or saved becomes the warning the screen shows.  When the choices
 * cannot be written, the made text is the base again and the menu offers no
 * start of it, so that nothing starts that the screen does not show.
 */

#include "bootloader/common/boot-menu-internal.h"

/* The kernel of a partition that names none. */
#define ROOT_KERNEL_VALUE "rootpart:/boot/vmunix"

/* The prefixes of a kernel on the root partition and of a file on the boot volume. */
#define ROOT_PREFIX "rootpart:"
#define BOOT0_PREFIX "boot0:"

/* What a partition's rootpart= value starts with, and the length of a PARTUUID. */
#define PARTUUID_PREFIX "PARTUUID="
#define PARTUUID_LENGTH 36U

/* How many lines of a saved text are left out at most, and how many of their numbers are named. */
#define LEFT_OUT_MAX 64U
#define LEFT_OUT_NAMED 8U

/* The warnings' fixed texts. */
#define TEXT_NO_DATA "The image needs a data image on the EFI partition. Copy data.img to it."
#define TEXT_NO_SYSTEM "Choose a system first."
#define TEXT_LEFT_OUT "Lines of zedbsd.cfg that cannot be used are left out: "

static size_t text_length(const char *string);
static char lower(char character);
static int bytes_start(const char *bytes, size_t length, const char *prefix);
static int name_copy(char *destination, const char *name, size_t length);
static void choice_clear(struct zbl_menu_choice *choice);
static int partition_of(const struct zbl_menu *menu, const char *value, size_t length);
static enum zbl_config_result kernel_write(struct zbl_menu *menu);
static enum zbl_config_result partition_apply(struct zbl_menu *menu);
static enum zbl_config_result image_apply(struct zbl_menu *menu);
static enum zbl_config_result base_apply(struct zbl_menu *menu);
static enum zbl_config_result other_apply(struct zbl_menu *menu);
static enum zbl_config_result choices_apply(struct zbl_menu *menu);
static int data_is_listed(const struct zbl_menu *menu, const struct zbl_boot_item *item);
static size_t data_default(const struct zbl_menu *menu, const char **name);
static void warning_build(struct zbl_menu *menu, enum zbl_config_result refusal);
static void mismatch_check(struct zbl_menu *menu);
static void line_build(struct zbl_menu *menu);
static void base_clean(struct zbl_menu *menu);
static void line_take_out(struct zbl_config *config, unsigned number);
static unsigned line_original(const uint16_t *left_out, unsigned count, unsigned number);
static void left_out_word(struct zbl_menu *menu, const uint16_t *left_out, unsigned count);
static int typed_partition(const struct zbl_menu *menu, struct menu_system *system);

/*
 * Takes the machine's configurations and makes the first configuration.
 *
 * A saved text the loader would not boot is the base without the lines that
 * cannot be used, and the first partition is chosen when it names no system.
 * A saved text beyond the file's bound counts as none.
 */
void
menu_config_init(
	struct zbl_menu *menu)
{
	const struct zbl_menu_machine *machine;
	struct zbl_config_report report;
	struct menu_system system;

	/* Reads the configurations from the machine. */
	machine = menu->machine;

	/* Tells whether the saved text can be booted. */
	menu->saved_good = 0;
	if (machine->saved != NULL)
		menu->saved_good = zbl_config_check(machine->saved->text, machine->saved->size, ZBL_CONFIG_FOR_BOOT, machine->uuid, &menu->workspace, &report);

	/* Tells the same of the settings before. */
	menu->before_good = 0;
	if (machine->before != NULL)
		menu->before_good = zbl_config_check(machine->before->text, machine->before->size, ZBL_CONFIG_FOR_BOOT, machine->uuid, &menu->workspace, &report);

	/* Starts the base from the saved text, or from nothing. */
	menu->base.size = 0U;
	if (machine->saved != NULL && machine->saved->size <= ZBL_KERN_CONFIG_FILE_MAX) {
		menu_config_copy(&menu->base, machine->saved);
		if (!menu->saved_good)
			base_clean(menu);
	}

	/* Tells whether boot0= names this volume. */
	menu->boot0_ok = zbl_config_boot0_is(&menu->base, machine->uuid, machine->partuuid);

	/* A base that names no system, and cannot be booted, takes the first partition. */
	choice_clear(&menu->choice);
	menu_system_of(menu, &menu->base, &system);
	if (!menu->saved_good && system.kind == ZBL_MENU_SYSTEM_NONE && machine->partition_count != 0U) {
		menu->choice.system = ZBL_MENU_SYSTEM_PARTITION;
		menu->choice.partition = 0U;
	}

	/* Makes the configuration from the choices. */
	menu_rebuild(menu);
}

/*
 * Makes the configuration again from the base, the choices and the lines
 * changed by hand, and finds the warning and the line the screen shows.
 */
void
menu_rebuild(
	struct zbl_menu *menu)
{
	struct menu_system system;
	const char *data;
	enum zbl_config_result refusal;
	size_t data_length;

	/* The text a boot action gave back no longer stands. */
	if (menu->result == &menu->made)
		menu->result = NULL;

	/* Starts from a copy of the base with nothing wrong. */
	menu_config_copy(&menu->made, &menu->base);
	menu->problem = MENU_PROBLEM_NONE;
	menu->problem_text[0] = '\0';
	menu->edit_refused = 0;
	menu->mismatched = 0;

	/* An image without a data image to write to cannot be written. */
	refusal = ZBL_CONFIG_OK;
	menu_system_effective(menu, &system);
	data_length = 0U;
	if (system.kind == ZBL_MENU_SYSTEM_IMAGE)
		data_length = menu_data_effective(menu, &data);

	/* Without one nothing is written. */
	if (system.kind == ZBL_MENU_SYSTEM_IMAGE && data_length == 0U) {
		menu->edit_refused = 1;
	} else {
		refusal = choices_apply(menu);
		if (refusal == ZBL_CONFIG_OK)
			refusal = menu_edits_apply(menu);

		if (refusal != ZBL_CONFIG_OK) {
			menu->edit_refused = 1;
			menu_config_copy(&menu->made, &menu->base);
		}
	}

	/* Names the first thing that stops a boot or a save, then the line. */
	warning_build(menu, refusal);
	mismatch_check(menu);
	line_build(menu);
}

/*
 * Makes another text the base, forgetting every choice and every line changed
 * by hand.
 */
void
menu_base_set(
	struct zbl_menu *menu,
	const struct zbl_config *base)
{
	const struct zbl_menu_machine *machine;

	/* Takes the text and forgets what was chosen over the old one. */
	menu_config_copy(&menu->base, base);
	choice_clear(&menu->choice);
	menu->edits_length = 0U;
	menu->dropped[0] = '\0';
	machine = menu->machine;
	menu->boot0_ok = zbl_config_boot0_is(&menu->base, machine->uuid, machine->partuuid);

	/* Makes the configuration again. */
	menu_rebuild(menu);
}

/*
 * Reports whether the settings before are offered: they can be booted and
 * differ from the saved text and from the base.
 */
int
menu_before_offered(
	const struct zbl_menu *menu)
{
	const struct zbl_config *before;
	const struct zbl_config *saved;
	int same;

	/* Settings that cannot be booted are not offered. */
	before = menu->machine->before;
	if (!menu->before_good)
		return 0;

	/* Settings equal to the saved ones offer nothing new. */
	saved = menu->machine->saved;
	if (saved != NULL) {
		same = menu_config_same(before, saved);
		if (same)
			return 0;
	}

	/* So do settings the menu already starts from. */
	same = menu_config_same(before, &menu->base);
	if (same)
		return 0;

	/* Reports settings worth a row. */
	return 1;
}

/*
 * Gives the machine's partition the base names, or -1 when it names none of
 * them.  An image's partition is the one set aside for the way back.
 */
int
menu_base_partition(
	const struct zbl_menu *menu)
{
	const char *value;
	const char *name;
	size_t length;
	int image;
	int partition;

	/* An image keeps its partition under menu.rootpart=. */
	name = "rootpart";
	image = zbl_config_uses_image(&menu->base);
	if (image)
		name = "menu.rootpart";

	/* Without the line there is no partition. */
	value = NULL;
	length = zbl_config_get(&menu->base, name, 0U, &value);
	if (length == 0U)
		return -1;

	/* Looks the value up among the disk's partitions. */
	partition = partition_of(menu, value, length);

	/* Reports the partition, or -1. */
	return partition;
}

/*
 * Reads the system a configuration names: an image, a partition of the disk,
 * another rootpart= value, or nothing.
 */
void
menu_system_of(
	const struct zbl_menu *menu,
	const struct zbl_config *config,
	struct menu_system *system)
{
	const char *value;
	size_t length;
	int prefixed;
	int partition;

	/* Starts with no system. */
	system->kind = ZBL_MENU_SYSTEM_NONE;
	system->partition = 0U;
	system->name = "";
	system->length = 0U;

	/* An overlay-root= line makes it an image, named without boot0:. */
	value = NULL;
	length = zbl_config_get(config, "overlay-root", 0U, &value);
	if (length != 0U) {
		prefixed = bytes_start(value, length, BOOT0_PREFIX);
		if (prefixed) {
			value += sizeof(BOOT0_PREFIX) - 1U;
			length -= sizeof(BOOT0_PREFIX) - 1U;
		}

		/* It is the image's name. */
		system->kind = ZBL_MENU_SYSTEM_IMAGE;
		system->name = value;
		system->length = length;
		return;
	}

	/* Without either line the system is not chosen. */
	length = zbl_config_get(config, "rootpart", 0U, &value);
	if (length == 0U)
		return;

	/* A PARTUUID of the disk names one of its partitions. */
	partition = partition_of(menu, value, length);
	if (partition >= 0) {
		system->kind = ZBL_MENU_SYSTEM_PARTITION;
		system->partition = (unsigned)partition;
		return;
	}

	/* Any other value is shown as it is. */
	system->kind = ZBL_MENU_SYSTEM_OTHER;
	system->name = value;
	system->length = length;
}

/*
 * Reads the system of the next boot: the chosen one, or the base's, with a
 * rootpart= changed by hand naming the partition of either.
 */
void
menu_system_effective(
	const struct zbl_menu *menu,
	struct menu_system *system)
{
	int typed;

	/* A rootpart= typed over a partition names the one booted. */
	if (menu->choice.system != ZBL_MENU_SYSTEM_IMAGE) {
		typed = typed_partition(menu, system);
		if (typed)
			return;
	}

	/* A chosen partition. */
	if (menu->choice.system == ZBL_MENU_SYSTEM_PARTITION) {
		system->kind = ZBL_MENU_SYSTEM_PARTITION;
		system->partition = menu->choice.partition;
		system->name = "";
		system->length = 0U;
		return;
	}

	/* A chosen image. */
	if (menu->choice.system == ZBL_MENU_SYSTEM_IMAGE) {
		system->kind = ZBL_MENU_SYSTEM_IMAGE;
		system->partition = 0U;
		system->name = menu->choice.image;
		system->length = text_length(menu->choice.image);
		return;
	}

	/* A chosen partition of another disk. */
	if (menu->choice.system == ZBL_MENU_SYSTEM_OTHER) {
		system->kind = ZBL_MENU_SYSTEM_OTHER;
		system->partition = 0U;
		system->name = menu->choice.other;
		system->length = text_length(menu->choice.other);
		return;
	}

	/* Nothing chosen leaves the base's system. */
	menu_system_of(menu, &menu->base, system);
}

/*
 * Reads the kernel a configuration names.
 *
 * A rootpart: kernel counts as one of a partition only when it is in /boot
 * of a partition of the disk; a kernel of the boot volume only when it is at
 * its top.
 */
void
menu_kernel_of(
	const struct zbl_menu *menu,
	const struct zbl_config *config,
	struct menu_kernel *kernel)
{
	struct menu_system system;
	const char *value;
	const char *rootpart;
	size_t length;
	size_t rootpart_length;
	size_t index;
	size_t last;
	int on_root;
	int in_boot;
	int image;
	int partition;

	/* Starts with no kernel. */
	kernel->place = 0U;
	kernel->name = "";
	kernel->length = 0U;

	/* Without a kernel= line there is nothing to read. */
	value = NULL;
	length = zbl_config_get(config, "kernel", 0U, &value);
	if (length == 0U)
		return;

	/* A kernel on the root partition loses its prefix. */
	on_root = bytes_start(value, length, ROOT_PREFIX);
	if (on_root) {
		value += sizeof(ROOT_PREFIX) - 1U;
		length -= sizeof(ROOT_PREFIX) - 1U;
	}

	/* The leading slash is not part of the path. */
	if (length != 0U && value[0] == '/') {
		value++;
		length--;
	}

	/* The name is what follows the last slash. */
	last = 0U;
	for (index = 0U; index < length; index++) {
		if (value[index] == '/')
			last = index + 1U;
	}

	/* Keeps the name. */
	kernel->name = value + last;
	kernel->length = length - last;

	/* A kernel of the boot volume is listed only from its top. */
	if (!on_root) {
		if (last == 0U)
			kernel->place = ZBL_BOOT_PLACE_FAT;

		return;
	}

	/* A kernel of a partition is listed only from /boot. */
	in_boot = bytes_start(value, length, "boot/");
	if (!in_boot || last != 5U)
		return;

	/* The partition is the one the same configuration names. */
	image = zbl_config_uses_image(config);
	partition = -1;
	if (image) {
		rootpart = NULL;
		rootpart_length = zbl_config_get(config, "menu.rootpart", 0U, &rootpart);
		if (rootpart_length != 0U)
			partition = partition_of(menu, rootpart, rootpart_length);
	} else {
		menu_system_of(menu, config, &system);
		if (system.kind == ZBL_MENU_SYSTEM_PARTITION)
			partition = (int)system.partition;
	}

	/* A partition the disk does not have leaves the place unknown. */
	if (partition < 0)
		return;

	/* The place is that partition's number. */
	kernel->place = menu->machine->partitions[partition].number;
}

/*
 * Reads the kernel the screens show: the made text's, or the chosen one when
 * the choices could not be written.
 */
void
menu_kernel_shown(
	const struct zbl_menu *menu,
	struct menu_kernel *kernel)
{
	/* The made text says what starts. */
	if (!menu->edit_refused) {
		menu_kernel_of(menu, &menu->made, kernel);
		return;
	}

	/* A chosen kernel stands even when it cannot be written yet. */
	if (menu->choice.kernel_set) {
		kernel->place = menu->choice.kernel_place;
		kernel->name = menu->choice.kernel;
		kernel->length = text_length(menu->choice.kernel);
		return;
	}

	/* Otherwise the base's kernel stays. */
	menu_kernel_of(menu, &menu->base, kernel);
}

/*
 * Gives the data image a configuration names, without boot0:; returns its
 * length, or 0 when it names none.
 */
size_t
menu_data_of(
	const struct zbl_config *config,
	const char **name)
{
	const char *value;
	size_t length;
	int prefixed;

	/* Without the line there is no data image. */
	value = NULL;
	length = zbl_config_get(config, "overlay-data", 0U, &value);
	if (length == 0U) {
		*name = "";
		return 0U;
	}

	/* The boot volume's qualifier is not part of the name. */
	prefixed = bytes_start(value, length, BOOT0_PREFIX);
	if (prefixed) {
		value += sizeof(BOOT0_PREFIX) - 1U;
		length -= sizeof(BOOT0_PREFIX) - 1U;
	}

	/* Succeeded: the name is inside the text. */
	*name = value;
	return length;
}

/*
 * Gives the data image an image boot would use; returns its length, or 0 when
 * there is none.
 */
size_t
menu_data_effective(
	const struct zbl_menu *menu,
	const char **name)
{
	size_t length;
	int image;

	/* The chosen one comes first. */
	if (menu->choice.data_set) {
		*name = menu->choice.data;
		length = text_length(menu->choice.data);
		return length;
	}

	/* An image keeps the data image it has. */
	image = zbl_config_uses_image(&menu->base);
	if (image) {
		length = menu_data_of(&menu->base, name);
		if (length != 0U)
			return length;
	}

	/* A newly chosen image takes one from the volume. */
	*name = "";
	if (menu->choice.system != ZBL_MENU_SYSTEM_IMAGE)
		return 0U;

	/* It takes data.img or the first one. */
	length = data_default(menu, name);

	/* Reports the image found, or none. */
	return length;
}

/*
 * Reports whether a kernel read from a configuration is the list's item.
 */
int
menu_kernel_is(
	const struct menu_kernel *kernel,
	const struct zbl_boot_item *item)
{
	size_t index;
	int same;

	/* The kernel must be of the item's volume. */
	if (kernel->place != item->place)
		return 0;

	/* FAT ignores case. */
	if (item->place == ZBL_BOOT_PLACE_FAT) {
		same = menu_name_is(kernel->name, kernel->length, item->name);
		return same;
	}

	/* UFS does not. */
	for (index = 0U; index < kernel->length; index++) {
		if (kernel->name[index] != item->name[index])
			return 0;
	}

	/* The item's name must end there. */
	if (item->name[kernel->length] != '\0')
		return 0;

	/* Reports the same file. */
	return 1;
}

/*
 * Reports whether a name of a given length is the item's, the case not
 * mattering.
 */
int
menu_name_is(
	const char *name,
	size_t length,
	const char *item)
{
	size_t index;
	char left;
	char right;

	/* Compares until the name's end; a shorter item ends the match. */
	for (index = 0U; index < length; index++) {
		left = lower(name[index]);
		right = lower(item[index]);
		if (left != right || right == '\0')
			return 0;
	}

	/* The item must end there too. */
	if (item[length] != '\0')
		return 0;

	/* Reports the same name. */
	return 1;
}

/*
 * Chooses a partition as the system.
 */
void
menu_choose_system_partition(
	struct zbl_menu *menu,
	unsigned partition)
{
	struct menu_system now;
	struct menu_system base;

	/* Choosing a system takes its kernel and partition lines back from the hand. */
	menu_edit_forget(menu, "kernel");
	menu_edit_forget(menu, "rootpart");

	/* Choosing the system already in place changes nothing else. */
	menu_system_effective(menu, &now);
	if (now.kind == ZBL_MENU_SYSTEM_PARTITION && now.partition == partition) {
		menu_rebuild(menu);
		return;
	}

	/* Another system takes its own kernel again. */
	menu->choice.kernel_set = 0;
	menu->choice.kernel_missing = 0;

	/* The base's own partition is no change. */
	menu_system_of(menu, &menu->base, &base);
	menu->choice.system = ZBL_MENU_SYSTEM_PARTITION;
	menu->choice.partition = partition;
	if (base.kind == ZBL_MENU_SYSTEM_PARTITION && base.partition == partition)
		menu->choice.system = ZBL_MENU_SYSTEM_NONE;

	/* Makes the configuration again. */
	menu_rebuild(menu);
}

/*
 * Chooses a partition of another disk as the system, named by its rootpart=
 * value.  The loader starts only a kernel of its own disk for it, so a chosen
 * or saved kernel of the boot volume stays and any other is left to the
 * partition.
 */
void
menu_choose_system_other(
	struct zbl_menu *menu,
	const char *value)
{
	struct menu_system base;
	struct menu_kernel kernel;
	char kept[ZBL_BOOT_NAME_STORAGE];
	size_t length;
	int keep;
	int same;
	int unchanged;

	/* A kernel of the boot volume in place now goes on with the new system. */
	menu_kernel_shown(menu, &kernel);
	keep = 0;
	if (kernel.place == ZBL_BOOT_PLACE_FAT && kernel.length != 0U)
		keep = name_copy(kept, kernel.name, kernel.length);

	/* Choosing a system takes its kernel and partition lines back from the hand. */
	menu_edit_forget(menu, "kernel");
	menu_edit_forget(menu, "rootpart");

	/* Another system takes its own kernel again. */
	menu->choice.kernel_set = 0;
	menu->choice.kernel_missing = 0;

	/* The base's own partition is no change. */
	length = text_length(value);
	menu_system_of(menu, &menu->base, &base);
	same = 0;
	if (base.kind == ZBL_MENU_SYSTEM_OTHER && base.length == length)
		same = menu_name_is(base.name, base.length, value);

	/* Takes the value, whose room holds a PARTUUID. */
	menu->choice.system = ZBL_MENU_SYSTEM_OTHER;
	if (same)
		menu->choice.system = ZBL_MENU_SYSTEM_NONE;

	if (length >= sizeof(menu->choice.other))
		length = sizeof(menu->choice.other) - 1U;

	(void)name_copy(menu->choice.other, value, length);

	/* The kept kernel is a change unless the base starts the same partition with it. */
	if (keep) {
		menu_kernel_of(menu, &menu->base, &kernel);
		unchanged = 0;
		if (same && kernel.place == ZBL_BOOT_PLACE_FAT)
			unchanged = menu_name_is(kernel.name, kernel.length, kept);

		if (!unchanged) {
			length = text_length(kept);
			(void)name_copy(menu->choice.kernel, kept, length);
			menu->choice.kernel_place = ZBL_BOOT_PLACE_FAT;
			menu->choice.kernel_set = 1;
		}
	}

	/* Makes the configuration again. */
	menu_rebuild(menu);
}

/*
 * Chooses a system image, with the kernel of its version from the boot volume
 * when it has one.
 */
void
menu_choose_system_image(
	struct zbl_menu *menu,
	const char *image)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	struct menu_system now;
	struct menu_system base;
	uint32_t index;
	size_t length;
	int same;
	int pairs;

	/* Choosing a system takes its kernel and partition lines back from the hand. */
	menu_edit_forget(menu, "kernel");
	menu_edit_forget(menu, "rootpart");

	/* Choosing the image already in place changes nothing else. */
	menu_system_effective(menu, &now);
	same = 0;
	if (now.kind == ZBL_MENU_SYSTEM_IMAGE)
		same = menu_name_is(now.name, now.length, image);

	/* Then there is nothing more to do. */
	if (same) {
		menu_rebuild(menu);
		return;
	}

	/* Another system takes its own kernel again. */
	menu->choice.kernel_set = 0;
	menu->choice.kernel_missing = 0;

	/* The base's own image is no change. */
	menu_system_of(menu, &menu->base, &base);
	same = 0;
	if (base.kind == ZBL_MENU_SYSTEM_IMAGE)
		same = menu_name_is(base.name, base.length, image);

	/* Choosing the base's image forgets the choice. */
	if (same) {
		menu->choice.system = ZBL_MENU_SYSTEM_NONE;
		menu_rebuild(menu);
		return;
	}

	/* Takes the image. */
	length = text_length(image);
	menu->choice.system = ZBL_MENU_SYSTEM_IMAGE;
	(void)name_copy(menu->choice.image, image, length);

	/* The first kernel of the image's version on the volume goes with it. */
	list = menu->machine->list;
	menu->choice.kernel_missing = 1;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		if (item->kind != ZBL_BOOT_ITEM_KERNEL || item->place != ZBL_BOOT_PLACE_FAT)
			continue;

		/* Its version must be the image's. */
		pairs = zbl_boot_names_pair(item->name, image);
		if (!pairs)
			continue;

		/* Takes it. */
		length = text_length(item->name);
		(void)name_copy(menu->choice.kernel, item->name, length);
		menu->choice.kernel_place = item->place;
		menu->choice.kernel_set = 1;
		menu->choice.kernel_missing = 0;
		break;
	}

	/* Makes the configuration again. */
	menu_rebuild(menu);
}

/*
 * Chooses a kernel by hand.
 */
void
menu_choose_kernel(
	struct zbl_menu *menu,
	const struct zbl_boot_item *item)
{
	struct menu_kernel base;
	size_t length;
	int same;

	/* A kernel chosen on the list answers the missing one and any typed. */
	menu->choice.kernel_missing = 0;
	menu_edit_forget(menu, "kernel");

	/* The base's own kernel is no change, unless the system changed. */
	menu_kernel_of(menu, &menu->base, &base);
	same = menu_kernel_is(&base, item);
	if (same && menu->choice.system == ZBL_MENU_SYSTEM_NONE) {
		menu->choice.kernel_set = 0;
		menu_rebuild(menu);
		return;
	}

	/* Takes the kernel with its volume. */
	length = text_length(item->name);
	(void)name_copy(menu->choice.kernel, item->name, length);
	menu->choice.kernel_place = item->place;
	menu->choice.kernel_set = 1;

	/* Makes the configuration again. */
	menu_rebuild(menu);
}

/*
 * Chooses a data image.
 */
void
menu_choose_data(
	struct zbl_menu *menu,
	const struct zbl_boot_item *item)
{
	const char *name;
	size_t length;
	int image;
	int same;

	/* The base's own data image is no change. */
	image = zbl_config_uses_image(&menu->base);
	same = 0;
	if (image) {
		length = menu_data_of(&menu->base, &name);
		same = menu_name_is(name, length, item->name);
	}

	/* The base's own image forgets the choice. */
	if (same) {
		menu->choice.data_set = 0;
		menu_rebuild(menu);
		return;
	}

	/* Takes the chosen image. */
	length = text_length(item->name);
	(void)name_copy(menu->choice.data, item->name, length);
	menu->choice.data_set = 1;

	/* Makes the configuration again. */
	menu_rebuild(menu);
}

/*
 * Copies a configuration byte by byte; there is no memcpy here.
 */
void
menu_config_copy(
	struct zbl_config *to,
	const struct zbl_config *from)
{
	size_t index;

	/* Copies the text and its size. */
	for (index = 0U; index < from->size; index++)
		to->text[index] = from->text[index];

	/* Then its size. */
	to->size = from->size;
}

/*
 * Reports whether two configurations are the same byte for byte.
 */
int
menu_config_same(
	const struct zbl_config *first,
	const struct zbl_config *second)
{
	size_t index;

	/* Texts of different sizes differ. */
	if (first->size != second->size)
		return 0;

	/* Compares every byte. */
	for (index = 0U; index < first->size; index++) {
		if (first->text[index] != second->text[index])
			return 0;
	}

	/* Reports the same text. */
	return 1;
}

/* Measures a string. */
static size_t
text_length(
	const char *string)
{
	size_t length;

	/* Counts the bytes before the NUL. */
	length = 0U;
	while (string[length] != '\0')
		length++;

	/* Reports the length. */
	return length;
}

/* Gives the lower case of an ASCII letter and any other byte as it is. */
static char
lower(
	char character)
{
	/* Only the capital letters change. */
	if (character >= 'A' && character <= 'Z')
		return (char)(character - 'A' + 'a');

	/* Reports the byte unchanged. */
	return character;
}

/* Reports whether bytes start with a prefix. */
static int
bytes_start(
	const char *bytes,
	size_t length,
	const char *prefix)
{
	size_t index;

	/* Compares each byte of the prefix, stopping at the end of the bytes. */
	for (index = 0U; prefix[index] != '\0'; index++) {
		if (index >= length)
			return 0;

		/* A different byte is no prefix. */
		if (bytes[index] != prefix[index])
			return 0;
	}

	/* Reports that the prefix is there. */
	return 1;
}

/*
 * Copies a file name of a given length into a name's room and terminates it.
 * Returns 0, leaving an empty name, when it does not fit.
 */
static int
name_copy(
	char *destination,
	const char *name,
	size_t length)
{
	size_t index;

	/* A name longer than the list holds is not one of its files. */
	destination[0] = '\0';
	if (length >= ZBL_BOOT_NAME_STORAGE)
		return 0;

	/* Copies and terminates it. */
	for (index = 0U; index < length; index++)
		destination[index] = name[index];

	/* Ends it. */
	destination[length] = '\0';

	/* Succeeded: the name is in place. */
	return 1;
}

/* Forgets every choice. */
static void
choice_clear(
	struct zbl_menu_choice *choice)
{
	/* No system, kernel or data image is chosen, and no kernel is missing. */
	choice->system = ZBL_MENU_SYSTEM_NONE;
	choice->partition = 0U;
	choice->image[0] = '\0';
	choice->other[0] = '\0';
	choice->kernel_set = 0;
	choice->kernel_place = 0U;
	choice->kernel[0] = '\0';
	choice->data_set = 0;
	choice->data[0] = '\0';
	choice->kernel_missing = 0;
}

/*
 * Finds the partition a rootpart= value names, the PARTUUID's case not
 * mattering.  Returns -1 for a value of another form or of no partition of
 * the disk.
 */
static int
partition_of(
	const struct zbl_menu *menu,
	const char *value,
	size_t length)
{
	const struct zbl_menu_partition *partition;
	unsigned count;
	unsigned index;
	size_t at;
	int prefixed;
	char left;
	char right;

	/* Only a PARTUUID can be looked up. */
	prefixed = bytes_start(value, length, PARTUUID_PREFIX);
	if (!prefixed || length != sizeof(PARTUUID_PREFIX) - 1U + PARTUUID_LENGTH)
		return -1;

	/* The UUID follows the prefix. */
	value += sizeof(PARTUUID_PREFIX) - 1U;

	/* Looks at each partition the menu offers. */
	count = menu->machine->partition_count;
	if (count > ZBL_MENU_PARTITION_MAX)
		count = ZBL_MENU_PARTITION_MAX;

	/* Compares the UUID with each one's. */
	for (index = 0U; index < count; index++) {
		partition = &menu->machine->partitions[index];
		for (at = 0U; at < PARTUUID_LENGTH; at++) {
			left = lower(value[at]);
			right = lower(partition->partuuid[at]);
			if (left != right)
				break;
		}

		/* The whole UUID matched. */
		if (at == PARTUUID_LENGTH)
			return (int)index;
	}

	/* Reports no partition. */
	return -1;
}

/* Writes the chosen kernel's kernel= line. */
static enum zbl_config_result
kernel_write(
	struct zbl_menu *menu)
{
	char value[sizeof("rootpart:/boot/") + ZBL_BOOT_NAME_STORAGE];
	struct menu_text text;
	enum zbl_config_result error;

	/* A partition's kernel is in its /boot; the boot volume's at its top. */
	menu_text_start(&text, value, sizeof(value));
	if (menu->choice.kernel_place != ZBL_BOOT_PLACE_FAT)
		menu_text(&text, ROOT_PREFIX "/boot/");

	/* Then the file's name. */
	menu_text(&text, menu->choice.kernel);

	/* Writes the line. */
	error = zbl_config_set(&menu->made, "kernel", value);

	/* Reports what the editor said. */
	return error;
}

/* Writes a chosen partition, and the kernel that goes with it. */
static enum zbl_config_result
partition_apply(
	struct zbl_menu *menu)
{
	char value[sizeof(PARTUUID_PREFIX) + PARTUUID_LENGTH];
	struct menu_text text;
	const struct zbl_menu_partition *partition;
	const char *given;
	const char *kernel;
	enum zbl_config_result error;
	size_t length;
	int base;
	int image;
	int on_root;

	/* Words the chosen partition's rootpart= value. */
	partition = &menu->machine->partitions[menu->choice.partition];
	menu_text_start(&text, value, sizeof(value));
	menu_text(&text, PARTUUID_PREFIX);
	menu_text_bytes(&text, partition->partuuid, PARTUUID_LENGTH);

	/* An image's own partition comes back as it was written. */
	base = menu_base_partition(menu);
	image = zbl_config_uses_image(&menu->base);
	given = value;
	if (image && base == (int)menu->choice.partition)
		given = NULL;

	/* Writes the partition. */
	error = zbl_config_choose_partition(&menu->made, &menu->scratch, given);
	if (error != ZBL_CONFIG_OK)
		return error;

	/* A kernel chosen by hand is written. */
	if (menu->choice.kernel_set) {
		error = kernel_write(menu);
		return error;
	}

	/* The same partition keeps its kernel. */
	if (base == (int)menu->choice.partition)
		return ZBL_CONFIG_OK;

	/* Another partition boots its own installed kernel, not the old one's. */
	kernel = NULL;
	length = zbl_config_get(&menu->made, "kernel", 0U, &kernel);
	on_root = 1;
	if (length != 0U)
		on_root = bytes_start(kernel, length, ROOT_PREFIX);

	/* Only a kernel on the root partition changes. */
	if (!on_root)
		return ZBL_CONFIG_OK;

	/* Writes the installed kernel. */
	error = zbl_config_set(&menu->made, "kernel", ROOT_KERNEL_VALUE);

	/* Reports what the editor said. */
	return error;
}

/* Writes a chosen image with its data image and kernel. */
static enum zbl_config_result
image_apply(
	struct zbl_menu *menu)
{
	char data[ZBL_BOOT_NAME_STORAGE];
	const char *name;
	const char *kernel;
	enum zbl_config_result error;
	size_t length;
	int copied;

	/* The data image was found before this is called. */
	length = menu_data_effective(menu, &name);
	copied = name_copy(data, name, length);
	if (!copied)
		return ZBL_CONFIG_BAD_VALUE;

	/* Only a kernel of the boot volume goes with an image. */
	kernel = NULL;
	if (menu->choice.kernel_set && menu->choice.kernel_place == ZBL_BOOT_PLACE_FAT)
		kernel = menu->choice.kernel;

	/* Writes the image with its data image and kernel. */
	error = zbl_config_choose_image(&menu->made, &menu->scratch, menu->choice.image, data, kernel);

	/* Reports what the editor said. */
	return error;
}

/* Writes a kernel or data image chosen over the base's own system. */
static enum zbl_config_result
base_apply(
	struct zbl_menu *menu)
{
	char system[ZBL_BOOT_NAME_STORAGE];
	struct menu_system base;
	const char *kernel;
	enum zbl_config_result error;
	int copied;

	/* A new data image of the base's image names all three again. */
	menu_system_of(menu, &menu->base, &base);
	if (base.kind == ZBL_MENU_SYSTEM_IMAGE && menu->choice.data_set) {
		copied = name_copy(system, base.name, base.length);
		if (!copied)
			return ZBL_CONFIG_BAD_VALUE;

		/* Takes the kernel chosen by hand, if any. */
		kernel = NULL;
		if (menu->choice.kernel_set)
			kernel = menu->choice.kernel;

		/* Writes the three. */
		error = zbl_config_choose_image(&menu->made, &menu->scratch, system, menu->choice.data, kernel);
		return error;
	}

	/* A kernel alone changes its line only. */
	if (!menu->choice.kernel_set)
		return ZBL_CONFIG_OK;

	/* Writes its line. */
	error = kernel_write(menu);

	/* Reports what the editor said. */
	return error;
}

/* Writes a partition of another disk, named by its rootpart= value, and the kernel chosen with it. */
static enum zbl_config_result
other_apply(
	struct zbl_menu *menu)
{
	enum zbl_config_result error;

	/* Takes back what an image set aside and names the partition. */
	error = zbl_config_choose_partition(&menu->made, &menu->scratch, menu->choice.other);
	if (error != ZBL_CONFIG_OK)
		return error;

	/* Without a chosen kernel the partition keeps the one in place. */
	if (!menu->choice.kernel_set)
		return ZBL_CONFIG_OK;

	/* Writes its line. */
	error = kernel_write(menu);

	/* Reports what the editor said. */
	return error;
}

/* Writes the choices into the copy of the base. */
static enum zbl_config_result
choices_apply(
	struct zbl_menu *menu)
{
	enum zbl_config_result error;

	/* Each kind of system is written its own way. */
	switch (menu->choice.system) {
	case ZBL_MENU_SYSTEM_PARTITION:
		error = partition_apply(menu);
		break;
	case ZBL_MENU_SYSTEM_IMAGE:
		error = image_apply(menu);
		break;
	case ZBL_MENU_SYSTEM_OTHER:
		error = other_apply(menu);
		break;
	default:
		error = base_apply(menu);
		break;
	}

	/* Reports the first refusal. */
	return error;
}

/* Reports whether an item of the list is a data image of the boot volume. */
static int
data_is_listed(
	const struct zbl_menu *menu,
	const struct zbl_boot_item *item)
{
	/* The list must have been read. */
	if (!menu->listed)
		return 0;

	/* Only the boot volume's data images count. */
	if (item->kind != ZBL_BOOT_ITEM_DATA || item->place != ZBL_BOOT_PLACE_FAT)
		return 0;

	/* Reports a data image. */
	return 1;
}

/* Gives data.img, or the first data image of the list when there is no data.img. */
static size_t
data_default(
	const struct zbl_menu *menu,
	const char **name)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	const char *first;
	uint32_t index;
	size_t length;
	int data;
	int same;

	/* Before the list is read there is nothing to take. */
	if (!menu->listed)
		return 0U;

	/* Looks for data.img, remembering the first data image. */
	list = menu->machine->list;
	first = NULL;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		data = data_is_listed(menu, item);
		if (!data)
			continue;

		/* Remembers the first. */
		if (first == NULL)
			first = item->name;

		/* data.img wins over it. */
		same = menu_name_is("data.img", 8U, item->name);
		if (same) {
			first = item->name;
			break;
		}
	}

	/* No data image at all. */
	if (first == NULL)
		return 0U;

	/* Hands out the name. */
	*name = first;
	length = text_length(first);
	return length;
}

/*
 * Finds the first warning that stops a boot or a save, in the order they are
 * reported, and words it.
 */
static void
warning_build(
	struct zbl_menu *menu,
	enum zbl_config_result refusal)
{
	const struct zbl_menu_machine *machine;
	struct zbl_config_report report;
	struct zbl_config_report boot_report;
	struct menu_system system;
	struct menu_text text;
	const char *data;
	const char *version;
	const char *reason;
	size_t data_length;
	size_t version_length;
	int passed;

	/* Words the warning into its own room. */
	machine = menu->machine;
	menu_text_start(&text, menu->problem_text, sizeof(menu->problem_text));
	menu_system_effective(menu, &system);

	/* An image whose version has no kernel on the volume. */
	if (system.kind == ZBL_MENU_SYSTEM_IMAGE && menu->choice.kernel_missing) {
		menu->problem = MENU_PROBLEM_KERNEL_MISSING;
		version = NULL;
		version_length = zbl_boot_name_version(menu->choice.image, &version);
		menu_text(&text, "The image needs a kernel on the EFI partition. Copy vmunix");
		if (version_length != 0U) {
			menu_text(&text, "-");
			menu_text_bytes(&text, version, version_length);
		}

		/* Ends the sentence. */
		menu_text(&text, " to it.");
		return;
	}

	/* An image with no data image. */
	data_length = 0U;
	if (system.kind == ZBL_MENU_SYSTEM_IMAGE)
		data_length = menu_data_effective(menu, &data);

	/* Nothing can be written without one. */
	if (system.kind == ZBL_MENU_SYSTEM_IMAGE && data_length == 0U) {
		menu->problem = MENU_PROBLEM_DATA_MISSING;
		menu_text(&text, TEXT_NO_DATA);
		return;
	}

	/* No system at all. */
	if (system.kind == ZBL_MENU_SYSTEM_NONE) {
		menu->problem = MENU_PROBLEM_NO_SYSTEM;
		menu_text(&text, TEXT_NO_SYSTEM);
		return;
	}

	/* An edit the editor refused. */
	if (refusal != ZBL_CONFIG_OK) {
		menu->problem = MENU_PROBLEM_REFUSED;
		reason = zbl_config_result_name(refusal);
		menu_text(&text, "These settings cannot be written: ");
		menu_text(&text, reason);
		menu_text(&text, ".");
		return;
	}

	/* A text that passes as it would be saved has nothing wrong. */
	passed = zbl_config_check(menu->made.text, menu->made.size, ZBL_CONFIG_FOR_SAVE, machine->uuid, &menu->workspace, &report);
	if (passed)
		return;

	/* A text that cannot even be booted. */
	passed = zbl_config_check(menu->made.text, menu->made.size, ZBL_CONFIG_FOR_BOOT, machine->uuid, &menu->workspace, &boot_report);
	if (!passed) {
		menu->problem = MENU_PROBLEM_UNUSABLE;
		menu_text(&text, "These settings cannot be used: ");
		menu_text(&text, boot_report.reason);
		if (boot_report.line != 0U) {
			menu_text(&text, " (line ");
			menu_number(&text, boot_report.line);
			menu_text(&text, ")");
		}

		/* Ends the sentence. */
		menu_text(&text, ".");
		return;
	}

	/* One that can start once but not be saved. */
	menu->problem = MENU_PROBLEM_NOT_SAVABLE;
	menu_text(&text, "These settings can be used once but not saved: ");
	menu_text(&text, report.reason);
	menu_text(&text, ".");
}

/* Tells whether the made image and its kernel are of different versions. */
static void
mismatch_check(
	struct zbl_menu *menu)
{
	char kernel_name[ZBL_BOOT_NAME_STORAGE];
	char system_name[ZBL_BOOT_NAME_STORAGE];
	struct menu_system system;
	struct menu_kernel kernel;
	int kernel_copied;
	int system_copied;
	int pairs;

	/* Only a written image has versions to compare. */
	if (menu->edit_refused)
		return;

	/* Reads what was written. */
	menu_system_of(menu, &menu->made, &system);
	if (system.kind != ZBL_MENU_SYSTEM_IMAGE)
		return;

	/* A name too long to be a listed file never pairs. */
	menu_kernel_of(menu, &menu->made, &kernel);
	kernel_copied = name_copy(kernel_name, kernel.name, kernel.length);
	system_copied = name_copy(system_name, system.name, system.length);
	pairs = 0;
	if (kernel_copied && system_copied)
		pairs = zbl_boot_names_pair(kernel_name, system_name);

	/* Different versions are marked. */
	if (!pairs)
		menu->mismatched = 1;
}

/* Writes the made text on one line, without the menu. lines, a blank between lines. */
static void
line_build(
	struct zbl_menu *menu)
{
	const unsigned char *text;
	size_t size;
	size_t index;
	size_t at;
	int pending;

	/* Takes the menu. lines out into the scratch room. */
	size = zbl_config_strip_menu(menu->made.text, menu->made.size, menu->scratch.text);
	text = menu->scratch.text;

	/*
	 * Joins the lines, leaving out the endings and empty lines.  A blank
	 * takes the place of each ending, so the line is never longer than the
	 * text and the NUL after its last byte fits.
	 */
	at = 0U;
	pending = 0;
	for (index = 0U; index < size && at + 1U < sizeof(menu->line); index++) {
		if (text[index] == '\n') {
			pending = 1;
			continue;
		}

		/* A carriage return before a new line is left out. */
		if (text[index] == '\r' && index + 1U < size && text[index + 1U] == '\n')
			continue;

		/* A blank stands for the lines' ends. */
		if (pending && at != 0U) {
			menu->line[at] = ' ';
			at++;
		}

		/* Keeps the byte. */
		pending = 0;
		menu->line[at] = (char)text[index];
		at++;
	}

	/* Ends the line. */
	menu->line[at] = '\0';
}

/*
 * Takes out of the base the lines the loader's parsers cannot use, one at a
 * time, and words which lines of the saved text they were.  A failure that
 * belongs to no line stops it, and so does the most lines it takes out.
 */
static void
base_clean(
	struct zbl_menu *menu)
{
	uint16_t left_out[LEFT_OUT_MAX];
	struct zbl_config_report report;
	unsigned count;
	unsigned original;
	unsigned at;
	int passed;

	/* Takes out the line the parsers blame until none is blamed. */
	for (count = 0U; count < LEFT_OUT_MAX; count++) {
		passed = zbl_config_check(menu->base.text, menu->base.size, ZBL_CONFIG_FOR_BOOT, menu->machine->uuid, &menu->workspace, &report);
		if (passed)
			break;

		/* A failure of no line is left for the screens to say. */
		if (report.line == 0U)
			break;

		/* Keeps the line's number in the saved text, in order. */
		original = line_original(left_out, count, report.line);
		for (at = count; at != 0U && left_out[at - 1U] > original; at--)
			left_out[at] = left_out[at - 1U];

		/* Puts it in its place and takes the line out. */
		left_out[at] = (uint16_t)original;
		line_take_out(&menu->base, report.line);
	}

	/* Words what was left out. */
	if (count != 0U)
		left_out_word(menu, left_out, count);
}

/* Takes the line of a number, its ending with it, out of a text. */
static void
line_take_out(
	struct zbl_config *config,
	unsigned number)
{
	size_t start;
	size_t end;
	size_t index;
	unsigned line;

	/* Finds where the line starts. */
	start = 0U;
	for (line = 1U; line < number && start < config->size; start++) {
		if (config->text[start] == '\n')
			line++;
	}

	/* Finds where it ends, past its LF. */
	end = start;
	while (end < config->size && config->text[end] != '\n')
		end++;

	/* The LF goes with the line. */
	if (end < config->size)
		end++;

	/* Moves the rest down over it. */
	for (index = end; index < config->size; index++)
		config->text[start + index - end] = config->text[index];

	/* Shortens the text. */
	config->size -= end - start;
}

/* Turns a line's number in the text left into its number in the saved text. */
static unsigned
line_original(
	const uint16_t *left_out,
	unsigned count,
	unsigned number)
{
	unsigned line;
	unsigned kept;
	unsigned index;
	int gone;

	/* Counts the saved text's lines that are still there, up to the number-th. */
	line = 0U;
	kept = 0U;
	while (kept < number) {
		line++;
		gone = 0;
		for (index = 0U; index < count; index++) {
			if (left_out[index] == line) {
				gone = 1;
				break;
			}
		}

		/* A line still there counts. */
		if (!gone)
			kept++;
	}

	/* Reports the line's number in the saved text. */
	return line;
}

/* Words the warning that names the lines left out. */
static void
left_out_word(
	struct zbl_menu *menu,
	const uint16_t *left_out,
	unsigned count)
{
	struct menu_text text;
	unsigned index;

	/* Names the first lines. */
	menu_text_start(&text, menu->dropped, sizeof(menu->dropped));
	menu_text(&text, TEXT_LEFT_OUT);
	for (index = 0U; index < count && index < LEFT_OUT_NAMED; index++) {
		if (index != 0U)
			menu_text(&text, ", ");

		/* Writes the number. */
		menu_number(&text, left_out[index]);
	}

	/* Says that there are others. */
	if (count > LEFT_OUT_NAMED)
		menu_text(&text, " and more");

	/* Ends the sentence. */
	menu_text(&text, ".");
}

/* Reads the system a rootpart= changed by hand names; returns 0 when there is no such line. */
static int
typed_partition(
	const struct zbl_menu *menu,
	struct menu_system *system)
{
	static const char name[] = "rootpart";
	const char *token;
	size_t length;
	size_t at;
	unsigned record;
	int taken_away;
	int more;
	int partition;

	/* Looks among the records for the partition's line. */
	for (record = 0U;; record++) {
		more = menu_edit_at(menu, record, &token, &length, &taken_away);
		if (!more)
			break;

		/* The name is followed by '=' or, taken out, by nothing. */
		if (length < sizeof(name) - 1U)
			continue;

		/* Compares the name. */
		for (at = 0U; at < sizeof(name) - 1U; at++) {
			if (token[at] != name[at])
				break;
		}

		/* Another name. */
		if (at != sizeof(name) - 1U)
			continue;

		/* A name taken out leaves no system. */
		system->partition = 0U;
		system->name = "";
		system->length = 0U;
		if (taken_away && length == at) {
			system->kind = ZBL_MENU_SYSTEM_NONE;
			return 1;
		}

		/* A longer name is another one. */
		if (taken_away || length <= at || token[at] != '=')
			continue;

		/* A PARTUUID of the disk names its partition; any other value is shown as it is. */
		token += at + 1U;
		length -= at + 1U;
		partition = partition_of(menu, token, length);
		if (partition >= 0) {
			system->kind = ZBL_MENU_SYSTEM_PARTITION;
			system->partition = (unsigned)partition;
		} else {
			system->kind = ZBL_MENU_SYSTEM_OTHER;
			system->name = token;
			system->length = length;
		}

		/* The line was found. */
		return 1;
	}

	/* No line names a partition. */
	return 0;
}
