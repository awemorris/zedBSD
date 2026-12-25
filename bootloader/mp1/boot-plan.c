/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loading of stage 2, without the machine: it takes the files of the
 * system from the boot FAT32 partition of the card, puts them where the SBI
 * firmware and the kernel expect them, and writes the command line and the
 * ramdisk's range into the device tree.
 *
 * On an MBR card that is its first FAT32 partition.  On a GPT card it is the
 * first partition of a type FAT32 may have that opens and holds the
 * configuration; one that does not is passed over and remembered for the
 * report.  Once a partition has been taken, a failure of its files stops the
 * load: another partition may hold an older system.
 *
 * The card's contents are not trusted.  Every size and address is checked
 * before it is used, every write goes into a range of the memory map that
 * mp1.h names, and anything wrong stops the load with the reason.
 *
 * The order keeps the long reads last: the volume and the configuration, the
 * size of every file, the kernel's headers, the device tree, and only then the
 * firmware, the kernel and the ramdisk.
 */

#include "boot-plan.h"

#include "bootloader/include/riscv64-kernel-image.h"

#include "fdt-fill.h"

/* The ELF header of the kernel is read as one block. */
_Static_assert(ZBL_ELF_HEADER_BYTES == MP1_BLOCK_BYTES, "the kernel's header is one block");

/* The kernel is placed where it was linked, which is where the firmware enters it. */
_Static_assert(MP1_KERNEL_ADDRESS == RISCV64_KERNEL_LINK_PHYS_START, "the kernel's load address");

/* The buffer of the configuration file takes what the parser takes. */
_Static_assert(MP1_CONFIG_MAX_BYTES == ZBL_KERN_CONFIG_FILE_MAX, "the configuration's size");

static int boot_open_volume(struct mp1_boot_state *state, const struct mp1_boot_target *target, struct mp1_boot_failure *failure);
static int boot_open_gpt(struct mp1_boot_state *state, const struct mp1_boot_target *target, struct mp1_boot_failure *failure);
static int boot_try_partition(struct mp1_boot_state *state, const struct mp1_boot_target *target, uint32_t first, uint32_t blocks, struct mp1_boot_failure *failure);
static void boot_skip_partition(struct mp1_boot_state *state, uint32_t first, const struct mp1_boot_failure *failure);
static int boot_read_configuration(struct mp1_boot_state *state, struct mp1_boot_failure *failure);
static int boot_find_files(struct mp1_boot_state *state, struct mp1_boot_failure *failure);
static int boot_find_file(struct mp1_boot_state *state, struct mp1_boot_failure *failure, const char *path, const char *what, struct zbl_fat32_file *file);
static int boot_plan_kernel(struct mp1_boot_state *state, struct mp1_boot_failure *failure);
static int boot_place_device_tree(struct mp1_boot_state *state, const struct mp1_boot_target *target, struct mp1_boot_failure *failure);
static int boot_place_images(struct mp1_boot_state *state, const struct mp1_boot_target *target, struct mp1_boot_failure *failure);
static int boot_place_kernel(struct mp1_boot_state *state, const struct mp1_boot_target *target, struct mp1_boot_failure *failure);
static int boot_load_file(struct mp1_boot_state *state, const struct mp1_boot_target *target, struct mp1_boot_failure *failure, const char *what, struct zbl_fat32_file *file, uint64_t physical, uint8_t **placed);
static int boot_check_size(struct mp1_boot_failure *failure, uint32_t led, const char *what, uint32_t size, uint32_t limit);
static void boot_fail(struct mp1_boot_failure *failure, uint32_t led, const char *what, const char *how);
static void boot_fail_numbers(struct mp1_boot_failure *failure, uint32_t led, const char *what, const char *how, enum mp1_boot_detail detail, uint64_t first, uint64_t second);
static void boot_fail_fat32(struct mp1_boot_failure *failure, enum zbl_fat32_result result, uint32_t led, const char *what);
static void boot_zero(uint8_t *bytes, uint64_t count);

/*
 * Loads the system from the card into memory.
 */
int
mp1_boot_load(
	struct mp1_boot_state *state,
	const struct mp1_boot_target *target,
	struct mp1_boot_failure *failure)
{
	int status;

	/* Nothing to report of the partition table yet. */
	state->backup_gpt = 0U;
	state->skipped_count = 0U;

	/* Opens the card's boot FAT32 volume and names it by its serial. */
	status = boot_open_volume(state, target, failure);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* Reads the configuration, which names the kernel and the command line. */
	status = boot_read_configuration(state, failure);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* Finds every file of the system and checks its size. */
	status = boot_find_files(state, failure);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* Reads the kernel's headers and plans where it goes. */
	status = boot_plan_kernel(state, failure);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* Loads the device tree and fills it, before the long reads. */
	status = boot_place_device_tree(state, target, failure);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* Loads the firmware, the kernel and the ramdisk. */
	status = boot_place_images(state, target, failure);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* Succeeded: the memory holds the system, ready to be entered. */
	return MP1_BOOT_OK;
}

/*
 * Reads block 0, then opens the boot FAT32 partition of the MBR or the GPT it
 * describes and takes its serial.
 */
static int
boot_open_volume(
	struct mp1_boot_state *state,
	const struct mp1_boot_target *target,
	struct mp1_boot_failure *failure)
{
	enum zbl_fat32_result result;
	uint32_t first;
	uint32_t blocks;
	int read_error;
	int present;
	int status;

	/* Reads block 0 itself; a failure here is a failure of the card. */
	read_error = target->read(target->read_context, 0U, 1U, state->block);
	if (read_error != 0) {
		boot_fail_fat32(failure, ZBL_FAT32_IO, MP1_LED_PARTITION, "partition table");
		return MP1_BOOT_FAILED;
	}

	/* A disk with a protective entry is a GPT disk, and its MBR is not used. */
	present = zbl_gpt_present((const uint8_t *)state->block);
	if (present) {
		status = boot_open_gpt(state, target, failure);
		if (status != MP1_BOOT_OK)
			return MP1_BOOT_FAILED;

		/* Succeeded: a partition of the GPT is open. */
		return MP1_BOOT_OK;
	}

	/* Finds the FAT32 partition in the MBR's table. */
	result = zbl_mbr_find_fat32((const uint8_t *)state->block, &first, &blocks);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_PARTITION, "partition table");
		return MP1_BOOT_FAILED;
	}

	/* Checks the volume in it. */
	result = zbl_fat32_open(&state->volume, target->read, target->read_context, first, blocks);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_PARTITION, "FAT32");
		return MP1_BOOT_FAILED;
	}

	/* The serial is how the kernel finds this volume again. */
	result = zbl_fat32_uuid(&state->volume, state->uuid);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_PARTITION, "FAT32");
		return MP1_BOOT_FAILED;
	}

	/* Succeeded: the volume is open. */
	return MP1_BOOT_OK;
}

/*
 * Checks the GPT and takes the first partition that can boot.  When none can,
 * the failure is the first one's, or that the table names none.
 */
static int
boot_open_gpt(
	struct mp1_boot_state *state,
	const struct mp1_boot_target *target,
	struct mp1_boot_failure *failure)
{
	struct mp1_boot_failure candidate;
	enum zbl_fat32_result result;
	uint32_t first;
	uint32_t blocks;
	int status;

	/* Checks the table, or its backup. */
	result = zbl_gpt_open(&state->gpt, (const uint8_t *)state->block, target->read, target->read_context);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_PARTITION, "partition table");
		return MP1_BOOT_FAILED;
	}
	state->backup_gpt = state->gpt.backup;

	/* Takes the first partition that opens and holds the configuration. */
	for (;;) {
		/* Ends at the last candidate, or at a block of the table that cannot be read. */
		result = zbl_gpt_next_fat(&state->gpt, &first, &blocks);
		if (result != ZBL_FAT32_OK)
			break;

		status = boot_try_partition(state, target, first, blocks, &candidate);
		if (status == MP1_BOOT_OK) {
			/* The partition in use has nothing to report about the others. */
			state->skipped_count = 0U;
			return MP1_BOOT_OK;
		}

		/* Remembers why this one was passed over. */
		boot_skip_partition(state, first, &candidate);
	}

	/* Reports a table that could not be read further. */
	if (result != ZBL_FAT32_NO_PARTITION) {
		boot_fail_fat32(failure, result, MP1_LED_PARTITION, "partition table");
		return MP1_BOOT_FAILED;
	}

	/* Reports a table without any candidate. */
	if (state->skipped_count == 0U) {
		boot_fail_fat32(failure, result, MP1_LED_PARTITION, "partition table");
		return MP1_BOOT_FAILED;
	}

	/* Every candidate failed; the first one's reason is reported. */
	boot_fail(failure, state->skipped[0].led, state->skipped[0].what, state->skipped[0].how);
	return MP1_BOOT_FAILED;
}

/*
 * Tries one partition of a GPT: it must open as FAT32, have a serial and hold
 * the configuration file.  On MP1_BOOT_FAILED, failure says why.
 */
static int
boot_try_partition(
	struct mp1_boot_state *state,
	const struct mp1_boot_target *target,
	uint32_t first,
	uint32_t blocks,
	struct mp1_boot_failure *failure)
{
	enum zbl_fat32_result result;

	/* Checks the volume. */
	result = zbl_fat32_open(&state->volume, target->read, target->read_context, first, blocks);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_PARTITION, "FAT32");
		return MP1_BOOT_FAILED;
	}

	/* The serial is how the kernel finds this volume again. */
	result = zbl_fat32_uuid(&state->volume, state->uuid);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_PARTITION, "FAT32");
		return MP1_BOOT_FAILED;
	}

	/* A partition without the configuration holds other things. */
	result = zbl_fat32_lookup(&state->volume, MP1_CONFIG_PATH, &state->config_file);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_CONFIG, MP1_CONFIG_PATH);
		return MP1_BOOT_FAILED;
	}

	/* Succeeded: this is the partition to boot from. */
	return MP1_BOOT_OK;
}

/* Counts a partition passed over, keeping the reasons of the first ones. */
static void
boot_skip_partition(
	struct mp1_boot_state *state,
	uint32_t first,
	const struct mp1_boot_failure *failure)
{
	struct mp1_boot_skipped *skipped;

	/* Keeps the reason while there is room for it. */
	if (state->skipped_count < MP1_BOOT_SKIPPED_MAX) {
		skipped = &state->skipped[state->skipped_count];
		skipped->first = first;
		skipped->led = failure->led;
		skipped->what = failure->what;
		skipped->how = failure->how;
	}

	/* The count goes on past what is kept. */
	state->skipped_count++;
}

/* Reads and parses zedbsd.cfg. */
static int
boot_read_configuration(
	struct mp1_boot_state *state,
	struct mp1_boot_failure *failure)
{
	enum zbl_fat32_result result;
	enum zbl_uefi_kern_config_result parsed;
	const char *reason;
	uint32_t index;
	unsigned line;
	int status;

	/* Finds the file and refuses a size the buffer cannot take. */
	result = zbl_fat32_lookup(&state->volume, MP1_CONFIG_PATH, &state->config_file);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_CONFIG, MP1_CONFIG_PATH);
		return MP1_BOOT_FAILED;
	}
	status = boot_check_size(failure, MP1_LED_CONFIG, MP1_CONFIG_PATH, state->config_file.size, MP1_CONFIG_MAX_BYTES);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* Reads it whole. */
	result = zbl_fat32_read(&state->volume, &state->config_file, 0U, state->config_text, state->config_file.size);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_CONFIG, MP1_CONFIG_PATH);
		return MP1_BOOT_FAILED;
	}

	/* Parses it into the kernel's path and the command line. */
	line = 0U;
	parsed = zbl_uefi_kern_config_parse(&state->config, state->config_text, state->config_file.size, state->uuid, sizeof(state->uuid), &line);
	if (parsed != ZBL_UEFI_KERN_CONFIG_OK) {
		reason = zbl_uefi_kern_config_result_name(parsed);
		if (line == 0U) {
			boot_fail(failure, MP1_LED_CONFIG, MP1_CONFIG_PATH, reason);
			return MP1_BOOT_FAILED;
		}

		/* A reason that belongs to a line names it. */
		boot_fail_numbers(failure, MP1_LED_CONFIG, MP1_CONFIG_PATH, reason, MP1_BOOT_DETAIL_LINE, line, 0U);
		return MP1_BOOT_FAILED;
	}

	/* Keeps the path with its leading slash, which the reports show. */
	state->kernel_path[0] = '/';
	for (index = 0U; state->config.kernel_path[index] != '\0'; index++)
		state->kernel_path[index + 1U] = state->config.kernel_path[index];
	state->kernel_path[index + 1U] = '\0';

	/* Succeeded: the configuration is in the state. */
	return MP1_BOOT_OK;
}

/*
 * Finds the four files of the system and checks all their sizes, so that a
 * missing or oversized one is reported before anything long is read.
 */
static int
boot_find_files(
	struct mp1_boot_state *state,
	struct mp1_boot_failure *failure)
{
	enum zbl_fat32_result result;
	int status;

	/* The SBI firmware. */
	status = boot_find_file(state, failure, MP1_SBI_PATH, MP1_SBI_PATH, &state->sbi);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;
	status = boot_check_size(failure, MP1_LED_FILE, MP1_SBI_PATH, state->sbi.size, MP1_SBI_MAX_BYTES);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* The device tree. */
	status = boot_find_file(state, failure, MP1_DEVICE_TREE_PATH, MP1_DEVICE_TREE_PATH, &state->device_tree);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;
	status = boot_check_size(failure, MP1_LED_FILE, MP1_DEVICE_TREE_PATH, state->device_tree.size, MP1_DEVICE_TREE_MAX_BYTES);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/*
	 * The kernel.  Its file carries symbols and may be larger than the memory
	 * it takes, which the plan bounds; it must hold at least its header.
	 */
	status = boot_find_file(state, failure, state->config.kernel_path, state->kernel_path, &state->kernel);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;
	if (state->kernel.size == 0U) {
		boot_fail(failure, MP1_LED_FILE, state->kernel_path, "empty file");
		return MP1_BOOT_FAILED;
	}
	if (state->kernel.size < ZBL_ELF_HEADER_BYTES) {
		boot_fail_numbers(failure, MP1_LED_FILE, state->kernel_path, "too small", MP1_BOOT_DETAIL_TOO_SMALL, state->kernel.size, ZBL_ELF_HEADER_BYTES);
		return MP1_BOOT_FAILED;
	}

	/* The ramdisk, which a card may be without. */
	state->has_ramdisk = 0U;
	result = zbl_fat32_lookup(&state->volume, MP1_RAMDISK_PATH, &state->ramdisk);
	if (result == ZBL_FAT32_NOT_FOUND)
		return MP1_BOOT_OK;
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_FILE, MP1_RAMDISK_PATH);
		return MP1_BOOT_FAILED;
	}
	status = boot_check_size(failure, MP1_LED_FILE, MP1_RAMDISK_PATH, state->ramdisk.size, MP1_RAMDISK_MAX_BYTES);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;
	state->has_ramdisk = 1U;

	/* Succeeded: every file is there and fits its place. */
	return MP1_BOOT_OK;
}

/* Finds one of the files that must be there. */
static int
boot_find_file(
	struct mp1_boot_state *state,
	struct mp1_boot_failure *failure,
	const char *path,
	const char *what,
	struct zbl_fat32_file *file)
{
	enum zbl_fat32_result result;

	/* Looks the file up; any reason but success stops the load. */
	result = zbl_fat32_lookup(&state->volume, path, file);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_FILE, what);
		return MP1_BOOT_FAILED;
	}

	/* Succeeded: the file is found. */
	return MP1_BOOT_OK;
}

/*
 * Reads the first block of the kernel, plans its segments, and checks that the
 * firmware's fixed entry is the kernel's.
 */
static int
boot_plan_kernel(
	struct mp1_boot_state *state,
	struct mp1_boot_failure *failure)
{
	enum zbl_fat32_result result;
	uint64_t entry;
	int accepted;

	/* Reads the headers. */
	result = zbl_fat32_read(&state->volume, &state->kernel, 0U, state->block, ZBL_ELF_HEADER_BYTES);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_FILE, state->kernel_path);
		return MP1_BOOT_FAILED;
	}

	/* Plans the load; it takes only a kernel of this machine inside its window. */
	accepted = zbl_elf64_plan(state->block, state->kernel.size, &state->plan);
	if (!accepted) {
		boot_fail(failure, MP1_LED_KERNEL, state->kernel_path, "not a kernel for this machine");
		return MP1_BOOT_FAILED;
	}

	/* The firmware enters the kernel at one physical address. */
	entry = state->plan.entry - RISCV64_KERNEL_LINK_VIRT_BASE + RISCV64_KERNEL_LINK_PHYS_START;
	if (entry != MP1_KERNEL_ADDRESS) {
		boot_fail(failure, MP1_LED_KERNEL, state->kernel_path, "entry is not at 0x80200000");
		return MP1_BOOT_FAILED;
	}

	/* Succeeded: the plan places the kernel. */
	return MP1_BOOT_OK;
}

/* Loads the device tree to its place and writes the command line and ramdisk into it. */
static int
boot_place_device_tree(
	struct mp1_boot_state *state,
	const struct mp1_boot_target *target,
	struct mp1_boot_failure *failure)
{
	struct mp1_fdt_values values;
	struct mp1_fdt_error error;
	uint8_t *tree;
	int status;

	/* Loads the tree. */
	status = boot_load_file(state, target, failure, MP1_DEVICE_TREE_PATH, &state->device_tree, MP1_DEVICE_TREE_ADDRESS, &tree);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* Takes the command line the parser built, the ramdisk's range and the clock rates. */
	values.command_line = state->config.parameter_record.text;
	values.command_line_bytes = state->config.parameter_record.length;
	values.has_ramdisk = state->has_ramdisk;
	values.ramdisk_start = 0U;
	values.ramdisk_end = 0U;
	if (state->has_ramdisk != 0U) {
		values.ramdisk_start = MP1_RAMDISK_ADDRESS;
		values.ramdisk_end = MP1_RAMDISK_ADDRESS + state->ramdisk.size;
	}
	values.cpu_hz = target->cpu_hz;
	values.peripheral_hz = target->peripheral_hz;

	/* Fills the tree where it lies. */
	status = mp1_fdt_fill(tree, state->device_tree.size, &values, &state->rates, &error);
	if (status != MP1_FDT_OK) {
		if (error.counted == 0U) {
			boot_fail(failure, MP1_LED_DEVICE_TREE, MP1_DEVICE_TREE_PATH, error.how);
			return MP1_BOOT_FAILED;
		}

		/* A reason with sizes gives them. */
		boot_fail_numbers(failure, MP1_LED_DEVICE_TREE, MP1_DEVICE_TREE_PATH, error.how, MP1_BOOT_DETAIL_ROOM, error.length, error.needed);
		return MP1_BOOT_FAILED;
	}

	/* Succeeded: the tree is in place and filled. */
	return MP1_BOOT_OK;
}

/* Loads the SBI firmware, the kernel and the ramdisk, in this order. */
static int
boot_place_images(
	struct mp1_boot_state *state,
	const struct mp1_boot_target *target,
	struct mp1_boot_failure *failure)
{
	uint8_t *placed;
	int status;

	/* The SBI firmware. */
	status = boot_load_file(state, target, failure, MP1_SBI_PATH, &state->sbi, MP1_SBI_ADDRESS, &placed);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* The kernel, segment by segment. */
	status = boot_place_kernel(state, target, failure);
	if (status != MP1_BOOT_OK)
		return MP1_BOOT_FAILED;

	/* The ramdisk, if the card has one. */
	if (state->has_ramdisk != 0U) {
		status = boot_load_file(state, target, failure, MP1_RAMDISK_PATH, &state->ramdisk, MP1_RAMDISK_ADDRESS, &placed);
		if (status != MP1_BOOT_OK)
			return MP1_BOOT_FAILED;
	}

	/* Succeeded: every image is in memory. */
	return MP1_BOOT_OK;
}

/* Reads each segment of the kernel to its physical address and clears its bss. */
static int
boot_place_kernel(
	struct mp1_boot_state *state,
	const struct mp1_boot_target *target,
	struct mp1_boot_failure *failure)
{
	const struct zbl_elf64_segment *segment;
	enum zbl_fat32_result result;
	uint8_t *memory;
	uint32_t index;

	/* Announces the kernel once, by its file's size. */
	target->note(target->note_context, state->kernel_path, state->kernel.size);

	/* Takes the segments the plan accepted, which lie inside the kernel's window. */
	for (index = 0U; index < state->plan.segment_count; index++) {
		segment = &state->plan.segment[index];

		/* Takes the segment's memory. */
		memory = target->memory(target->memory_context, segment->physical, segment->memory_size);
		if (memory == NULL) {
			boot_fail(failure, MP1_LED_FILE, state->kernel_path, "no memory at its address");
			return MP1_BOOT_FAILED;
		}

		/* Reads the part the file holds, which the plan found inside the file. */
		result = zbl_fat32_read(&state->volume, &state->kernel, (uint32_t)segment->offset, memory, (uint32_t)segment->file_size);
		if (result != ZBL_FAT32_OK) {
			boot_fail_fat32(failure, result, MP1_LED_FILE, state->kernel_path);
			return MP1_BOOT_FAILED;
		}

		/* Clears the rest, the segment's bss. */
		boot_zero(memory + segment->file_size, segment->memory_size - segment->file_size);
	}

	/* Succeeded: the kernel is in place. */
	return MP1_BOOT_OK;
}

/* Announces a file, reads the whole of it to a physical address and says where it lies. */
static int
boot_load_file(
	struct mp1_boot_state *state,
	const struct mp1_boot_target *target,
	struct mp1_boot_failure *failure,
	const char *what,
	struct zbl_fat32_file *file,
	uint64_t physical,
	uint8_t **placed)
{
	enum zbl_fat32_result result;
	uint8_t *memory;

	/* Takes the memory; its size is the file's, which was checked. */
	memory = target->memory(target->memory_context, physical, file->size);
	if (memory == NULL) {
		boot_fail(failure, MP1_LED_FILE, what, "no memory at its address");
		return MP1_BOOT_FAILED;
	}

	/* Reads the file. */
	target->note(target->note_context, what, file->size);
	result = zbl_fat32_read(&state->volume, file, 0U, memory, file->size);
	if (result != ZBL_FAT32_OK) {
		boot_fail_fat32(failure, result, MP1_LED_FILE, what);
		return MP1_BOOT_FAILED;
	}

	/* Succeeded: the file is in memory. */
	*placed = memory;
	return MP1_BOOT_OK;
}

/* Refuses an empty file and one larger than its place. */
static int
boot_check_size(
	struct mp1_boot_failure *failure,
	uint32_t led,
	const char *what,
	uint32_t size,
	uint32_t limit)
{
	/* An empty file is nothing to load. */
	if (size == 0U) {
		boot_fail(failure, led, what, "empty file");
		return MP1_BOOT_FAILED;
	}

	/* A file must not run past its place. */
	if (size > limit) {
		boot_fail_numbers(failure, led, what, "too large", MP1_BOOT_DETAIL_TOO_LARGE, size, limit);
		return MP1_BOOT_FAILED;
	}

	/* Succeeded: the size fits. */
	return MP1_BOOT_OK;
}

/* Records a failure without numbers. */
static void
boot_fail(
	struct mp1_boot_failure *failure,
	uint32_t led,
	const char *what,
	const char *how)
{
	/* The same record, with no numbers. */
	boot_fail_numbers(failure, led, what, how, MP1_BOOT_DETAIL_NONE, 0U, 0U);
}

/* Records a failure and its numbers; the caller returns the failed result. */
static void
boot_fail_numbers(
	struct mp1_boot_failure *failure,
	uint32_t led,
	const char *what,
	const char *how,
	enum mp1_boot_detail detail,
	uint64_t first,
	uint64_t second)
{
	/* The record the caller reports. */
	failure->led = led;
	failure->what = what;
	failure->how = how;
	failure->detail = detail;
	failure->number[0] = first;
	failure->number[1] = second;
}

/*
 * Records a failure of the FAT32 reader.  A read error is the card's whatever
 * was being read; any other reason is the fault of what was being read.
 */
static void
boot_fail_fat32(
	struct mp1_boot_failure *failure,
	enum zbl_fat32_result result,
	uint32_t led,
	const char *what)
{
	const char *how;

	/* Names the reason. */
	how = zbl_fat32_result_name(result);

	/* The card could not be read. */
	if (result == ZBL_FAT32_IO)
		led = MP1_LED_SD_READ;

	/* Keeps the record. */
	boot_fail(failure, led, what, how);
}

/* Fills a range with zeros, without the C library a loader does not have. */
static void
boot_zero(
	uint8_t *bytes,
	uint64_t count)
{
	uint64_t index;

	/* Clears one byte at a time. */
	for (index = 0U; index < count; index++)
		bytes[index] = 0U;
}
