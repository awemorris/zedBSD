/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
  * The record of the text screen the kernel is handed is read as the loader
 * leaves boot services, and checked with the HAL's own validation.
 */

/*
 * The host test of the UEFI loader's boot menu at boot time.
 *
 * It builds bootloader/uefi/bootx64.c into the program and runs its
 * efi_main against a fake firmware: a screen in memory, keys given at a
 * number of 20 ms stalls, a FAT volume, GPT partitions holding UFS images,
 * page and pool allocations, variables and a reset.  A run ends where the
 * loader leaves boot services, halts, resets the machine, or has stalled for
 * longer than the case allows.  The cases of saving the boot settings let the
 * trial configuration be written and look at the order of what was done.
 *
 *   uefi-menu-run-host-test --write-kernel FILE SEED
 *   uefi-menu-run-host-test --write-copies DIRECTORY
 *   uefi-menu-run-host-test ROOT-A.img ROOT-B.img NO-BOOT.img DIRECTORY
 *
 * --write-copies makes a tree of files for each copy of the settings a case
 * needs on a root partition; the script makes an image of each beside the
 * tree, which the run reads from DIRECTORY.
 *
 * The expected texts, kernels and counts are written by hand.
 */

#define _GNU_SOURCE

#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ucontext.h>

#define efi_main loader_efi_main
#include "bootloader/uefi/bootx64.c"
#include "bootloader/common/boot-menu-draw.h"
#include "bootloader/common/gallant-font.h"
#undef efi_main
#include "drivers/generic/text-draw.h"
#include "src/hal/x86_64/bsp-pcat/handoff-validation.h"

/* The transition code the loader copies: two words that are never run. */
__asm__(".pushsection .data\n"
	".globl zbl_transition_start\n"
	".globl zbl_transition_quiet\n"
	".globl zbl_transition_end\n"
	"zbl_transition_start: .zero 8\n"
	"zbl_transition_quiet: .zero 8\n"
	"zbl_transition_end:\n"
	".popsection\n");

/* The made kernel: where its segment lies in the file and how long it is. */
#define KERNEL_SEGMENT_OFFSET	0x2000U
#define KERNEL_SEGMENT_BYTES	(64U * 1024U)
#define KERNEL_SEGMENT_ZERO	0x3000U
#define KERNEL_FILE_BYTES	(KERNEL_SEGMENT_OFFSET + KERNEL_SEGMENT_BYTES)

/* The screen of the fake display and the pages one picture of it takes. */
#define SCREEN_WIDTH		800U
#define SCREEN_HEIGHT		600U
#define SCREEN_PIXELS		(1024U * 768U)
#define PICTURE_PAGES		469U

/* The disks, their places and the device path bytes of each. */
#define FAKE_DISKS		136U
#define DISK_ESP		0U
#define DEVICE_PATH_BYTES	128U
#define ESP_SECTORS		65536U

/* The follow-up tables of the fake firmware. */
#define FAKE_RECORDS		64U
#define FAKE_FILES		16U
#define FAKE_KEYS		256U
#define CONSOLE_BYTES		65536U
#define MANY_FILES		1100U

/* The bytes of the text view's row at the two modes: 66 and 80 columns of 12 by 22 pixels. */
#define STRIP_BYTES_800		(66U * 12U * 22U * 4U)
#define STRIP_BYTES_1024	(80U * 12U * 22U * 4U)

/* The keys a wait that does not stall may read before the run is taken to hang. */
#define EMPTIES_MOST		1000000U

/* Where the low block and the kernel are placed. */
#define LOW_BASE		0x100000ULL

/* How a run ended. */
enum outcome {
	RUN_BOOTED = 1,
	RUN_HALTED,
	RUN_RESET,
	RUN_GAVE_UP
};

struct fake_record {
	void *address;
	UINTN amount;
	int used;
};

struct fake_disk {
	EFI_BLOCK_IO_PROTOCOL block;
	EFI_BLOCK_IO_MEDIA media;
	uint8_t path[DEVICE_PATH_BYTES];
	uint8_t *image;
	uint64_t image_bytes;
	int present;
	int broken;

	/* The disk of the device path, which a pull takes away whole. */
	unsigned unit;
};

struct fake_entry {
	char name[64];
	uint8_t *bytes;
	UINT64 length;
	unsigned day;
	int present;
	int unreadable;
};

struct fake_file {
	EFI_FILE_PROTOCOL protocol;
	struct fake_entry *entry;
	UINT64 position;
	unsigned next;
};

struct scripted_key {
	unsigned at;
	CHAR16 character;
	uint16_t scan;

	/* Typed only once the loader has emptied the input once. */
	int later;

	/* Typed only after this many looks at an empty keyboard since the last stall. */
	unsigned empties;

	/* The disk that stops answering when this key is read; 0 is none. */
	unsigned breaks;

	/* A block device of the disk that is pulled out when this key is read; 0 is none. */
	unsigned pulls;
};

/* The PARTUUIDs of the two root partitions and their texts, written by hand. */
static const uint8_t uuid_a[16] = { 0xa1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static const uint8_t uuid_b[16] = { 0xb2, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static const uint8_t uuid_esp[16] = { 0xee, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
#define TEXT_A "030201a1-0504-0706-0809-0a0b0c0d0e0f"
#define TEXT_B "030201b2-0504-0706-0809-0a0b0c0d0e0f"

/* The usual configuration: the FAT volume's kernel on partition A. */
#define USUAL "kernel=vmunix\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=800x600\n"

/* The disks and images. */
static struct fake_disk disks[FAKE_DISKS];
static uint8_t *image_a;
static uint8_t *image_b;
static uint8_t *image_no_boot;
static uint64_t image_a_bytes;
static uint64_t image_b_bytes;
static uint64_t image_no_boot_bytes;
static uint8_t esp_image[1024 * 1024];

/* The FAT volume. */
static struct fake_entry entries[MANY_FILES + FAKE_FILES];
static unsigned entry_count;
static uint8_t kernels[2][KERNEL_FILE_BYTES];
static uint8_t image_bytes_small[100];
static int directory_fails;

/* Faults the cases of a failed start ask for. */
static int kernel_read_failures;
static int refuse_places;
static int gop_absent;
static unsigned modifiers_held;
static unsigned modifiers_until;

/* The reads of the root partitions and the searches for a copy of the settings on them. */
static unsigned root_reads;
static unsigned copy_searches;

/* Files left open, and whether the root partition was open while the menu was up. */
static int open_files;
static int root_left_open;

/* Counts of what the loader did to the disk, the variables and the machine. */
static int file_writes;
static int variable_writes;
static int indication_writes;
static EFI_STATUS indication_status;

/* The firmware's boot variables and what was written to BootNext. */
struct boot_variable {
	char name[16];
	uint8_t data[256];
	UINTN size;
};

static struct boot_variable boot_variables[8];
static unsigned boot_variable_count;
static int next_writes;

/*
 * The save of the boot settings: whether the trial configuration can be
 * written, the faults asked of its write and of its mark, the mark's
 * attributes, and the order of what was done.  A letter is added for each
 * step: k a kernel file closed, t the trial written, v the mark set, f the
 * volume's top flushed, c the volume's top closed.
 */
static int trial_writable;
static int trial_write_failures;
static int try_set_failures;
static UINT32 try_attributes;
static char events[512];
static size_t event_count;
static UINT32 next_attributes;
static uint8_t next_bytes[2];
static UINTN next_size;
static EFI_STATUS next_status;
static EFI_STATUS next_clear_status;
static int reset_returns;
static int resets;
static int reset_type;
static int reset_words_shown;
static char reset_words[ZBL_MENU_TEXT_SIZE];
static int watchdog_stops;
static unsigned controller_connects;

/* Whether the command line said it looks for the disks while they were read. */
static int looking_seen;

/* The whole disks' blocks: the first has no table, the second a GPT written here. */
static uint8_t disk0_blocks[1024 * 1024];
static uint8_t disk1_blocks[1024 * 1024];

/* Memory. */
static struct fake_record page_records[FAKE_RECORDS];
static struct fake_record pool_records[FAKE_RECORDS];
static int picture_budget;
static int pictures_allocated;
static int bad_frees;
static int pictures_at_kernel;
static int storage_budget;
static int storage_allocated;
static int strip_budget;
static unsigned page_calls;
static unsigned pool_calls;
static uint64_t page_total;
static uint64_t pool_total;
static int forbidden_calls;

/* The screen as it was when the command line's view was last given back. */
static uint32_t closed_screen[SCREEN_PIXELS];

/* The screen. */
static uint32_t screen[SCREEN_PIXELS] __attribute__((aligned(4096)));
static int screen_has(const uint32_t *pixels, const char *text);
static uint32_t expected_screen[SCREEN_PIXELS];
static unsigned screen_checks;
static unsigned screen_mismatches;
static EFI_GRAPHICS_OUTPUT_MODE_INFORMATION mode_info;
static EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE gop_mode;
static EFI_GRAPHICS_OUTPUT_PROTOCOL gop;

/* Keys and time. */
static struct scripted_key script[FAKE_KEYS];
static unsigned script_count;
static unsigned script_next;
static int input_emptied;
static unsigned stall_calls;
static unsigned stall_limit;
static unsigned empty_reads;
static unsigned checked_next;

/* What the run left to look at. */
static enum outcome ran;
static sigjmp_buf stopped;
static char boot_parameters[1024];
static unsigned boot_seed;
static int pictures_at_exit;
static char console_text[CONSOLE_BYTES];
static size_t console_used;

/* The firmware's tables. */
static EFI_BOOT_SERVICES boot_services;
static EFI_RUNTIME_SERVICES runtime_services;
static EFI_SYSTEM_TABLE system_table;
static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL text_output;
static EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL input_ex;
static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL file_system;
static EFI_LOADED_IMAGE_PROTOCOL loaded_image;
static EFI_CONFIGURATION_TABLE tables[1];
static uint8_t rsdp[64];
static uint8_t loader_image[0x2000] __attribute__((aligned(4096)));
static int image_token;
static int console_token;

static unsigned checks_made;
static unsigned checks_failed;
static const char *case_name = "";

static void
check(int condition, const char *what)
{
	checks_made++;
	if (condition)
		return;
	printf("FAIL: %s: %s\n", case_name, what);
	checks_failed++;
}

static void
put_le(uint8_t *bytes, uint64_t value, unsigned width)
{
	unsigned index;

	for (index = 0; index < width; index++)
		bytes[index] = (uint8_t)(value >> (index * 8U));
}

static void
write_kernel_bytes(uint8_t *file, uint8_t seed)
{
	uint64_t virtual_address;
	uint8_t *program;
	uint32_t word;

	memset(file, 0, KERNEL_FILE_BYTES);
	virtual_address = AMD64_KERNEL_LINK_VIRT_BASE + AMD64_KERNEL_LINK_PHYS_START;
	memcpy(file, "\177ELF\2\1\1", 7);
	put_le(file + 16, 2, 2);
	put_le(file + 18, 62, 2);
	put_le(file + 20, 1, 4);
	put_le(file + 24, virtual_address, 8);
	put_le(file + 32, 64, 8);
	put_le(file + 52, 64, 2);
	put_le(file + 54, 56, 2);
	put_le(file + 56, 1, 2);
	program = file + 64;
	put_le(program + 0, 1, 4);
	put_le(program + 4, 5, 4);
	put_le(program + 8, KERNEL_SEGMENT_OFFSET, 8);
	put_le(program + 16, virtual_address, 8);
	put_le(program + 24, AMD64_KERNEL_LINK_PHYS_START, 8);
	put_le(program + 32, KERNEL_SEGMENT_BYTES, 8);
	put_le(program + 40, KERNEL_SEGMENT_BYTES + KERNEL_SEGMENT_ZERO, 8);
	put_le(program + 48, 0x1000, 8);
	for (word = 0; word < KERNEL_SEGMENT_BYTES / 4U; word++)
		put_le(file + KERNEL_SEGMENT_OFFSET + word * 4U, ((uint32_t)seed << 24) + word, 4);
}

/* Memory. */

static int
record_add(struct fake_record *records, void *address, UINTN amount)
{
	unsigned index;

	for (index = 0; index < FAKE_RECORDS; index++) {
		if (!records[index].used) {
			records[index].address = address;
			records[index].amount = amount;
			records[index].used = 1;
			return 1;
		}
	}
	return 0;
}

static int
pictures_held(void)
{
	unsigned index;
	int held;

	held = 0;
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (page_records[index].used && page_records[index].amount == PICTURE_PAGES)
			held++;
	}
	return held;
}

static EFI_STATUS EFIAPI
fake_allocate_pages(int type, int memory_type, UINTN pages, EFI_PHYSICAL_ADDRESS *address)
{
	void *wanted;
	void *mapped;
	int flags;

	(void)memory_type;
	page_calls++;
	page_total += pages;
	wanted = 0;
	flags = MAP_PRIVATE | MAP_ANONYMOUS;
	if (type == AllocateAddress && refuse_places)
		return EFI_NOT_FOUND;
	if (type == AllocateAddress) {
		wanted = (void *)(uintptr_t)*address;
		flags |= MAP_FIXED_NOREPLACE;
		pictures_at_kernel += pictures_held();
	} else if (type == AllocateMaxAddress) {
		/* The low block is placed; no other bounded request is granted. */
		if (*address != LOW_BLOCK_MAX)
			return EFI_OUT_OF_RESOURCES;
		wanted = (void *)(uintptr_t)LOW_BASE;
		flags |= MAP_FIXED_NOREPLACE;
	}
	if (pages == MENU_STORAGE_PAGES) {
		if (storage_budget <= 0)
			return EFI_OUT_OF_RESOURCES;
		storage_budget--;
		storage_allocated++;
	}
	if (pages == PICTURE_PAGES) {
		if (picture_budget <= 0)
			return EFI_OUT_OF_RESOURCES;
		picture_budget--;
		pictures_allocated++;
	}
	mapped = mmap(wanted, pages * PAGE_SIZE, PROT_READ | PROT_WRITE, flags, -1, 0);
	if (mapped == MAP_FAILED)
		return EFI_NOT_FOUND;
	if (!record_add(page_records, mapped, pages))
		return EFI_OUT_OF_RESOURCES;
	*address = (EFI_PHYSICAL_ADDRESS)(uintptr_t)mapped;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_free_pages(EFI_PHYSICAL_ADDRESS address, UINTN pages)
{
	unsigned index;

	for (index = 0; index < FAKE_RECORDS; index++) {
		if (!page_records[index].used ||
		    page_records[index].address != (void *)(uintptr_t)address ||
		    page_records[index].amount != pages)
			continue;
		(void)munmap(page_records[index].address, pages * PAGE_SIZE);
		page_records[index].used = 0;
		return EFI_SUCCESS;
	}
	bad_frees++;
	return EFI_INVALID_PARAMETER;
}

static EFI_STATUS EFIAPI
fake_allocate_pool(int memory_type, UINTN amount, void **pool)
{
	void *storage;

	(void)memory_type;
	pool_calls++;
	pool_total += amount;
	if (amount == STRIP_BYTES_800 || amount == STRIP_BYTES_1024) {
		if (strip_budget <= 0)
			return EFI_OUT_OF_RESOURCES;
		strip_budget--;
	}
	storage = malloc(amount);
	if (storage == 0)
		return EFI_OUT_OF_RESOURCES;
	if (!record_add(pool_records, storage, amount)) {
		free(storage);
		return EFI_OUT_OF_RESOURCES;
	}
	*pool = storage;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_free_pool(void *pool)
{
	unsigned index;
	int console;

	/* The command line's view is the pool given back while the menu's pictures are held. */
	console = zbl_menu_console(&boot_menu);
	if (console && pictures_held() > 0)
		memcpy(closed_screen, screen, sizeof(screen));

	for (index = 0; index < FAKE_RECORDS; index++) {
		if (!pool_records[index].used || pool_records[index].address != pool)
			continue;
		free(pool);
		pool_records[index].used = 0;
		return EFI_SUCCESS;
	}
	bad_frees++;
	return EFI_INVALID_PARAMETER;
}

static EFI_STATUS EFIAPI
fake_get_memory_map(UINTN *map_size, EFI_MEMORY_DESCRIPTOR *map, UINTN *map_key, UINTN *descriptor_size, UINT32 *descriptor_version)
{
	*descriptor_size = sizeof(*map);
	*descriptor_version = 1U;
	*map_key = 1U;
	if (map == 0 || *map_size < sizeof(*map)) {
		*map_size = sizeof(*map);
		return EFI_BUFFER_TOO_SMALL;
	}
	memset(map, 0, sizeof(*map));
	map->Type = EfiConventionalMemory;
	map->PhysicalStart = 0x200000ULL;
	map->NumberOfPages = 0x10000ULL;
	*map_size = sizeof(*map);
	return EFI_SUCCESS;
}

/* The text screen's record and the screen as the kernel is given them. */
static struct zbl6_text_screen kernel_record;
static int kernel_record_taken;
static uint32_t kernel_screen[SCREEN_PIXELS];

/* Reports whether the HAL's early console takes the record on the handoff's framebuffer. */
static int
record_taken(
	const struct zbl6_handoff_v3 *common)
{
	struct zbl6_framebuffer framebuffer;
	struct drv_text_layout layout;
	struct zbl6_text_grid grid;

	framebuffer.physical_base = common->framebuffer_base;
	framebuffer.size = common->framebuffer_size;
	framebuffer.width = common->framebuffer_width;
	framebuffer.height = common->framebuffer_height;
	framebuffer.stride = common->framebuffer_stride;
	framebuffer.format = common->framebuffer_format;
	if (!drv_text_layout_make(&layout, framebuffer.width, framebuffer.height) || !layout.gallant)
		return 0;
	grid.scale = layout.scale;
	grid.columns = layout.columns;
	grid.rows = layout.rows;
	grid.left = layout.left;
	grid.top = layout.top;
	return zbl6_text_screen_valid(&kernel_record, &framebuffer, &grid);
}

/* Leaving boot services ends the run, after what the kernel would get is read. */
static EFI_STATUS EFIAPI
fake_exit_boot_services(EFI_HANDLE image, UINTN map_key)
{
	const struct zbl6_handoff_v8_uefi *handoff;
	const uint32_t *words;
	size_t length;

	(void)image;
	(void)map_key;
	handoff = (const void *)(uintptr_t)(LOW_BASE + HANDOFF_OFFSET);
	length = handoff->prefix.parameters.length;
	if (length >= sizeof(boot_parameters))
		length = sizeof(boot_parameters) - 1U;
	memcpy(boot_parameters, handoff->prefix.parameters.text, length);
	boot_parameters[length] = '\0';
	words = (const void *)(uintptr_t)AMD64_KERNEL_LINK_PHYS_START;
	boot_seed = words[1] >> 24;
	memcpy(&kernel_record, (const void *)(uintptr_t)(LOW_BASE + ZBL6_TEXT_SCREEN_OFFSET), sizeof(kernel_record));
	kernel_record_taken = record_taken(&handoff->prefix.common.common);
	memcpy(kernel_screen, screen, sizeof(screen));
	pictures_at_exit = pictures_held();
	siglongjmp(stopped, RUN_BOOTED);
}

/* What the loader never does: write a block, set a file's information or reset a device. */
static EFI_STATUS EFIAPI
fake_forbidden(void)
{
	forbidden_calls++;
	return EFI_DEVICE_ERROR;
}

static EFI_STATUS EFIAPI
fake_input_reset(EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *self, BOOLEAN verify)
{
	(void)self;
	(void)verify;
	forbidden_calls++;
	return EFI_DEVICE_ERROR;
}

/* Disks. */

static EFI_STATUS EFIAPI
fake_read_blocks(EFI_BLOCK_IO_PROTOCOL *block, UINT32 media_id, UINT64 lba, UINTN amount, void *buffer)
{
	struct fake_disk *disk;

	(void)media_id;
	disk = (struct fake_disk *)block;
	if (disk != &disks[DISK_ESP])
		root_reads++;
	if (disk->broken || disk->image == 0 || lba * 512U + amount > disk->image_bytes)
		return EFI_DEVICE_ERROR;
	memcpy(buffer, disk->image + lba * 512U, amount);
	return EFI_SUCCESS;
}

static void
make_device_path(uint8_t *path, unsigned disk, unsigned partition, const uint8_t *signature, int gpt)
{
	uint8_t *node;

	memset(path, 0, DEVICE_PATH_BYTES);
	node = path;
	node[0] = 2;
	node[1] = 1;
	node[2] = 12;
	node += 12;
	node[0] = 1;
	node[1] = 1;
	node[2] = 6;
	node += 6;
	node[0] = 3;
	node[1] = 18;
	node[2] = 10;
	node[4] = (uint8_t)disk;
	node += 10;
	if (partition != 0U) {
		node[0] = 4;
		node[1] = 1;
		node[2] = 42;
		put_le(node + 4, partition, 4);
		put_le(node + 8, 2048U * partition, 8);
		put_le(node + 16, 32768U, 8);
		memcpy(node + 24, signature, 16);
		node[40] = gpt ? 2 : 1;
		node[41] = gpt ? 2 : 1;
		node += 42;
	}
	node[0] = 0x7f;
	node[1] = 0xff;
	node[2] = 4;
}

static void
set_disk(unsigned index, uint8_t *image, uint64_t bytes, unsigned disk, unsigned partition, const uint8_t *signature, int gpt)
{
	struct fake_disk *slot;

	slot = &disks[index];
	memset(slot, 0, sizeof(*slot));
	slot->present = 1;
	slot->image = image;
	slot->image_bytes = bytes;
	slot->media.MediaId = 7U;
	slot->media.MediaPresent = 1;
	slot->media.LogicalPartition = 1;
	slot->media.BlockSize = 512U;
	slot->media.LastBlock = (index == DISK_ESP ? ESP_SECTORS : bytes / 512U) - 1U;
	slot->block.Media = &slot->media;
	slot->block.ReadBlocks = fake_read_blocks;
	slot->block.WriteBlocks = (void *)fake_forbidden;
	slot->block.Reset = (void *)fake_forbidden;
	slot->unit = disk;
	make_device_path(slot->path, disk, partition, signature, gpt);
}

/* A whole disk, whose path names no partition. */
static void
set_whole_disk(unsigned index, uint8_t *image, uint64_t bytes, unsigned disk)
{
	set_disk(index, image, bytes, disk, 0, 0, 0);
	disks[index].media.LogicalPartition = 0;
}

static EFI_STATUS EFIAPI
fake_locate_handle_buffer(int search, const EFI_GUID *protocol, void *key, UINTN *count, EFI_HANDLE **handles)
{
	EFI_HANDLE *list;
	UINTN used;
	unsigned index;
	int filesystem;

	(void)key;
	if (search == ByProtocol && memcmp(protocol, &EFI_BLOCK_IO_PROTOCOL_GUID, sizeof(*protocol)) == 0 &&
	    zbl_menu_console(&boot_menu) && screen_has(screen, "Looking for disks..."))
		looking_seen = 1;
	if (fake_allocate_pool(EfiLoaderData, FAKE_DISKS * sizeof(*list), (void **)&list) != EFI_SUCCESS)
		return EFI_OUT_OF_RESOURCES;
	filesystem = search == ByProtocol && memcmp(protocol, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, sizeof(*protocol)) == 0;
	used = 0;
	for (index = 0; index < FAKE_DISKS; index++) {
		if (!disks[index].present || (filesystem && index != DISK_ESP))
			continue;
		list[used] = &disks[index];
		used++;
	}
	*count = used;
	*handles = list;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_connect_controller(EFI_HANDLE controller, EFI_HANDLE *driver, void *remaining, BOOLEAN recursive)
{
	(void)controller;
	(void)driver;
	(void)remaining;
	(void)recursive;
	controller_connects++;
	return EFI_SUCCESS;
}

/* The search for a copy of the settings, counted on its way to the loader's own. */
int __real_zbl_uefi_root_copy_find(const struct zbl_uefi_partitions *partitions, const char *uuid, struct zbl_ufs_work *work, struct zbl_config_workspace *workspace, struct zbl_config *copy);
int __wrap_zbl_uefi_root_copy_find(const struct zbl_uefi_partitions *partitions, const char *uuid, struct zbl_ufs_work *work, struct zbl_config_workspace *workspace, struct zbl_config *copy);

int
__wrap_zbl_uefi_root_copy_find(const struct zbl_uefi_partitions *partitions, const char *uuid, struct zbl_ufs_work *work, struct zbl_config_workspace *workspace, struct zbl_config *copy)
{
	copy_searches++;
	return __real_zbl_uefi_root_copy_find(partitions, uuid, work, workspace, copy);
}

/* Files. */

static EFI_STATUS EFIAPI fake_open(EFI_FILE_PROTOCOL *directory, EFI_FILE_PROTOCOL **file, const CHAR16 *path, UINT64 mode, UINT64 attributes);
static struct fake_entry *find_entry(const char *name);
static void set_entry(const char *name, const void *bytes, size_t length, unsigned day);

/* Adds a step to the record of what was done; the same step in a row is one. */
static void
event_add(char step)
{
	if (event_count > 0U && events[event_count - 1U] == step)
		return;
	if (event_count + 1U >= sizeof(events))
		return;
	events[event_count] = step;
	event_count++;
	events[event_count] = '\0';
}

static EFI_STATUS EFIAPI
fake_close(EFI_FILE_PROTOCOL *protocol)
{
	struct fake_file *file;

	file = (struct fake_file *)protocol;
	if (file->entry == 0)
		event_add('c');
	else if (strncasecmp(file->entry->name, "vmunix", 6) == 0)
		event_add('k');
	open_files--;
	free(protocol);
	return EFI_SUCCESS;
}

static void
fill_information(const struct fake_entry *entry, EFI_FILE_INFO *info, UINTN size)
{
	memset(info, 0, size);
	info->Size = size;
	info->FileSize = entry->length;
	info->ModificationTime.Year = 2026;
	info->ModificationTime.Month = 1;
	info->ModificationTime.Day = (uint8_t)entry->day;
}

static EFI_STATUS EFIAPI
fake_read(EFI_FILE_PROTOCOL *protocol, UINTN *amount, void *buffer)
{
	struct fake_file *file;
	struct fake_entry *entry;
	UINTN name_length;
	UINTN required;
	UINTN index;
	UINT64 left;
	CHAR16 *name;

	file = (struct fake_file *)protocol;

	/* The root gives one entry a call. */
	if (file->entry == 0) {
		if (directory_fails)
			return EFI_DEVICE_ERROR;
		while (file->next < entry_count && !entries[file->next].present)
			file->next++;
		if (file->next >= entry_count) {
			*amount = 0;
			return EFI_SUCCESS;
		}
		entry = &entries[file->next];
		name_length = strlen(entry->name);
		required = __builtin_offsetof(EFI_FILE_INFO, FileName) + (name_length + 1U) * sizeof(CHAR16);
		if (*amount < required) {
			*amount = required;
			return EFI_BUFFER_TOO_SMALL;
		}
		fill_information(entry, buffer, required);
		name = (CHAR16 *)(void *)((uint8_t *)buffer + __builtin_offsetof(EFI_FILE_INFO, FileName));
		for (index = 0; index <= name_length; index++)
			name[index] = (CHAR16)entry->name[index];
		*amount = required;
		file->next++;
		return EFI_SUCCESS;
	}

	if (file->entry->unreadable)
		return EFI_DEVICE_ERROR;
	if (kernel_read_failures > 0 && file->position >= KERNEL_SEGMENT_OFFSET &&
	    strcasecmp(file->entry->name, "vmunix") == 0) {
		kernel_read_failures--;
		return EFI_DEVICE_ERROR;
	}

	left = 0;
	if (file->position < file->entry->length)
		left = file->entry->length - file->position;
	if (*amount > left)
		*amount = (UINTN)left;
	memcpy(buffer, file->entry->bytes + file->position, *amount);
	file->position += *amount;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_set_position(EFI_FILE_PROTOCOL *protocol, UINT64 position)
{
	struct fake_file *file;

	file = (struct fake_file *)protocol;
	file->position = position;
	file->next = 0;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_get_info(EFI_FILE_PROTOCOL *protocol, const EFI_GUID *type, UINTN *amount, void *buffer)
{
	struct fake_file *file;
	UINTN required;

	file = (struct fake_file *)protocol;
	required = __builtin_offsetof(EFI_FILE_INFO, FileName) + sizeof(CHAR16);

	/* A volume that can be written has room. */
	if (trial_writable && file->entry == 0 && memcmp(type, &EFI_FILE_SYSTEM_INFO_ID, sizeof(*type)) == 0) {
		EFI_FILE_SYSTEM_INFO *system_information;

		if (buffer == 0 || *amount < sizeof(*system_information)) {
			*amount = sizeof(*system_information);
			return EFI_BUFFER_TOO_SMALL;
		}
		system_information = buffer;
		memset(system_information, 0, sizeof(*system_information));
		system_information->Size = sizeof(*system_information);
		system_information->VolumeSize = 64U << 20;
		system_information->FreeSpace = 32U << 20;
		system_information->BlockSize = 4096U;
		*amount = sizeof(*system_information);
		return EFI_SUCCESS;
	}
	if (file->entry == 0 && memcmp(type, &EFI_FILE_INFO_ID, sizeof(*type)) != 0)
		return EFI_UNSUPPORTED;
	if (buffer == 0 || *amount < required) {
		*amount = required;
		return EFI_BUFFER_TOO_SMALL;
	}
	/* The top of the volume is a directory. */
	if (file->entry == 0) {
		memset(buffer, 0, required);
		((EFI_FILE_INFO *)buffer)->Size = required;
		((EFI_FILE_INFO *)buffer)->Attribute = EFI_FILE_DIRECTORY;
	} else {
		fill_information(file->entry, buffer, required);
	}
	*amount = required;
	return EFI_SUCCESS;
}

/* Whether an entry is the trial configuration of a volume that can be written. */
static int
entry_is_writable_trial(const struct fake_entry *entry)
{
	if (!trial_writable || entry == 0)
		return 0;
	return strcasecmp(entry->name, "zedtry.cfg") == 0;
}

static EFI_STATUS EFIAPI
fake_write(EFI_FILE_PROTOCOL *protocol, UINTN *amount, void *buffer)
{
	struct fake_file *file;
	struct fake_entry *entry;
	UINT64 end;
	int writable;

	/* Only the trial can be written, and only when the case asks. */
	file = (struct fake_file *)protocol;
	entry = file->entry;
	writable = entry_is_writable_trial(entry);
	if (!writable) {
		file_writes++;
		return EFI_DEVICE_ERROR;
	}
	if (trial_write_failures > 0) {
		trial_write_failures--;
		return EFI_DEVICE_ERROR;
	}
	end = file->position + *amount;
	if (end > entry->length) {
		entry->bytes = realloc(entry->bytes, (size_t)end + 1U);
		entry->length = end;
	}
	memcpy(entry->bytes + file->position, buffer, *amount);
	file->position = end;
	event_add('t');
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_delete(EFI_FILE_PROTOCOL *protocol)
{
	struct fake_file *file;

	int writable;

	file = (struct fake_file *)protocol;
	writable = entry_is_writable_trial(file->entry);
	if (writable || (file->entry != 0 && strcasecmp(file->entry->name, "zedonce.cfg") == 0))
		file->entry->present = 0;
	else
		file_writes++;
	open_files--;
	free(protocol);
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_flush(EFI_FILE_PROTOCOL *protocol)
{
	struct fake_file *file;

	file = (struct fake_file *)protocol;
	if (file->entry == 0)
		event_add('f');
	return EFI_SUCCESS;
}

static struct fake_file *
make_file(struct fake_entry *entry)
{
	struct fake_file *file;

	file = calloc(1, sizeof(*file));
	if (file == 0) {
		printf("FAIL: no memory\n");
		exit(1);
	}
	file->protocol.Open = fake_open;
	file->protocol.Close = fake_close;
	file->protocol.Read = fake_read;
	file->protocol.Write = fake_write;
	file->protocol.Delete = fake_delete;
	file->protocol.Flush = fake_flush;
	file->protocol.SetPosition = fake_set_position;
	file->protocol.GetInfo = fake_get_info;
	file->protocol.SetInfo = (void *)fake_forbidden;
	file->entry = entry;
	open_files++;
	return file;
}

static struct fake_entry *
find_entry(const char *name)
{
	unsigned index;

	for (index = 0; index < entry_count; index++) {
		if (entries[index].present && strcasecmp(entries[index].name, name) == 0)
			return &entries[index];
	}
	return 0;
}

static EFI_STATUS EFIAPI
fake_open(EFI_FILE_PROTOCOL *directory, EFI_FILE_PROTOCOL **file, const CHAR16 *path, UINT64 mode, UINT64 attributes)
{
	struct fake_entry *entry;
	char name[64];
	size_t used;

	(void)directory;
	(void)attributes;
	if (*path == '\\')
		path++;
	for (used = 0; path[used] != 0 && used + 1U < sizeof(name); used++)
		name[used] = (char)path[used];
	name[used] = '\0';
	entry = find_entry(name);
	if (trial_writable && strcasecmp(name, "zedtry.cfg") == 0) {
		/* A trial that is not there is made when it is asked for. */
		if (entry == 0 && (mode & EFI_FILE_MODE_CREATE) != 0) {
			set_entry(name, "", 0, 1);
			entry = find_entry(name);
		}
	} else if ((mode & (EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE)) != 0 && strcasecmp(name, "zedonce.cfg") != 0) {
		file_writes++;
	}
	if (entry == 0)
		return EFI_NOT_FOUND;
	*file = &make_file(entry)->protocol;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_open_volume(void *self, EFI_FILE_PROTOCOL **root)
{
	(void)self;
	*root = &make_file(0)->protocol;
	return EFI_SUCCESS;
}

static void
set_entry(const char *name, const void *bytes, size_t length, unsigned day)
{
	struct fake_entry *entry;

	entry = find_entry(name);
	if (entry == 0) {
		entry = &entries[entry_count];
		entry_count++;
		memset(entry, 0, sizeof(*entry));
		(void)snprintf(entry->name, sizeof(entry->name), "%s", name);
	} else {
		free(entry->bytes);
	}
	entry->bytes = malloc(length + 1U);
	memcpy(entry->bytes, bytes, length);
	entry->length = length;
	entry->day = day;
	entry->present = 1;
}

static void
set_text(const char *name, const char *text)
{
	set_entry(name, text, strlen(text), 1);
}

/* The screen. */

static EFI_STATUS EFIAPI
fake_query_mode(EFI_GRAPHICS_OUTPUT_PROTOCOL *self, UINT32 index, UINTN *size, EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **info)
{
	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *made;

	(void)self;
	if (index >= 2U)
		return EFI_INVALID_PARAMETER;
	if (fake_allocate_pool(EfiLoaderData, sizeof(*made), (void **)&made) != EFI_SUCCESS)
		return EFI_OUT_OF_RESOURCES;
	memset(made, 0, sizeof(*made));
	made->HorizontalResolution = index == 0U ? SCREEN_WIDTH : 1024U;
	made->VerticalResolution = index == 0U ? SCREEN_HEIGHT : 768U;
	made->PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
	made->PixelsPerScanLine = made->HorizontalResolution;
	*size = sizeof(*made);
	*info = made;
	return EFI_SUCCESS;
}

static void
choose_mode(unsigned index)
{
	memset(&mode_info, 0, sizeof(mode_info));
	mode_info.HorizontalResolution = index == 0U ? SCREEN_WIDTH : 1024U;
	mode_info.VerticalResolution = index == 0U ? SCREEN_HEIGHT : 768U;
	mode_info.PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
	mode_info.PixelsPerScanLine = mode_info.HorizontalResolution;
	gop_mode.MaxMode = 2U;
	gop_mode.Mode = index;
	gop_mode.Info = &mode_info;
	gop_mode.SizeOfInfo = sizeof(mode_info);
	gop_mode.FrameBufferBase = (EFI_PHYSICAL_ADDRESS)(uintptr_t)screen;
	gop_mode.FrameBufferSize = (UINTN)mode_info.HorizontalResolution * mode_info.VerticalResolution * 4U;
}

static EFI_STATUS EFIAPI
fake_set_mode(EFI_GRAPHICS_OUTPUT_PROTOCOL *self, UINT32 index)
{
	(void)self;
	if (index >= 2U)
		return EFI_UNSUPPORTED;
	choose_mode(index);
	memset(screen, 0, sizeof(screen));
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_blt(EFI_GRAPHICS_OUTPUT_PROTOCOL *self, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *buffer, int operation,
	 UINTN source_x, UINTN source_y, UINTN destination_x, UINTN destination_y,
	 UINTN width, UINTN height, UINTN delta)
{
	uint32_t *pixels;
	uint32_t screen_width;
	uint32_t screen_height;
	UINTN stride;
	UINTN x;
	UINTN y;

	(void)self;
	pixels = (uint32_t *)(void *)buffer;
	screen_width = mode_info.HorizontalResolution;
	screen_height = mode_info.VerticalResolution;
	stride = delta / 4U;
	if (stride == 0U)
		stride = width;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			if (operation == EfiBltVideoFill && destination_x + width <= screen_width && destination_y + height <= screen_height)
				screen[(destination_y + y) * screen_width + destination_x + x] = pixels[0];
			else if (operation == EfiBltVideoToBltBuffer && source_x + width <= screen_width && source_y + height <= screen_height)
				pixels[(destination_y + y) * stride + destination_x + x] = screen[(source_y + y) * screen_width + source_x + x];
			else if (operation == EfiBltBufferToVideo && destination_x + width <= screen_width && destination_y + height <= screen_height)
				screen[(destination_y + y) * screen_width + destination_x + x] = pixels[(source_y + y) * stride + source_x + x];
			else
				return EFI_INVALID_PARAMETER;
		}
	}
	return EFI_SUCCESS;
}

/* Keys and time. */

static void
key(unsigned at, CHAR16 character, uint16_t scan)
{
	script[script_count].at = at;
	script[script_count].character = character;
	script[script_count].scan = scan;
	script[script_count].later = 0;
	script[script_count].empties = 0;
	script[script_count].breaks = 0;
	script[script_count].pulls = 0;
	script_count++;
}

/* A key typed while the loader runs without stalling. */
static void
key_busy(unsigned at, CHAR16 character, uint16_t scan)
{
	key(at, character, scan);
	script[script_count - 1U].empties = 3;
}

/* Types a text, a key at each stall from the given one; returns the stall after the last. */
static unsigned
type_keys(unsigned at, const char *text)
{
	while (*text != '\0') {
		key(at, (CHAR16)*text, 0);
		at++;
		text++;
	}
	return at;
}

/* Types a text and Return; returns a stall well after. */
static unsigned
type_line(unsigned at, const char *text)
{
	at = type_keys(at, text);
	key(at, '\r', 0);
	return at + 10U;
}

/* A key typed after the loader's first look at the keyboard. */
static void
key_later(unsigned at, CHAR16 character)
{
	key(at, character, 0);
	script[script_count - 1U].later = 1;
}

/* Control-C, as the control character: the command line from the first screen. */
static void
open_command_line(unsigned at)
{
	key(at, 0x03, 0);
}

/* Control-C and the command "menu": the menu, ready for a key at the tenth stall after. */
static void
open_menu(unsigned at)
{
	open_command_line(at);
	(void)type_keys(at + 1U, "menu\r");
}

#define KEY_PLAIN(at)	key((at), 'x', 0)
#define KEY_ENTER(at)	key((at), '\r', 0)
#define KEY_UP(at)	key((at), 0, 1)
#define KEY_DOWN(at)	key((at), 0, 2)
#define KEY_ESC(at)	key((at), 0, 0x17)

/* Takes every block device of one block device's disk away. */
static void
pull_disk(unsigned index)
{
	unsigned at;
	unsigned unit;

	unit = disks[index].unit;
	for (at = 0; at < FAKE_DISKS; at++) {
		if (disks[at].present && disks[at].unit == unit)
			disks[at].present = 0;
	}
}

static EFI_STATUS EFIAPI
fake_read_key_ex(EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *self, EFI_KEY_DATA *data)
{
	(void)self;
	data->KeyState.KeyShiftState = EFI_SHIFT_STATE_VALID;
	if (stall_calls < modifiers_until)
		data->KeyState.KeyShiftState |= modifiers_held;
	if (script_next < script_count && script[script_next].at <= stall_calls &&
	    (!script[script_next].later || input_emptied) && empty_reads >= script[script_next].empties) {
		if (script[script_next].breaks != 0U)
			disks[script[script_next].breaks].broken = 1;
		if (script[script_next].pulls != 0U)
			pull_disk(script[script_next].pulls);
		data->Key.ScanCode = script[script_next].scan;
		data->Key.UnicodeChar = script[script_next].character;
		script_next++;
		return EFI_SUCCESS;
	}
	input_emptied = 1;
	empty_reads++;
	if (empty_reads > EMPTIES_MOST)
		siglongjmp(stopped, RUN_GAVE_UP);
	return EFI_NOT_READY;
}

static EFI_STATUS EFIAPI
fake_set_state(EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *self, uint8_t *toggle)
{
	(void)self;
	(void)toggle;
	return EFI_SUCCESS;
}

/* Draws one row of the text grid of the current mode, as the loader's view does. */
static void
grid_row_draw(uint32_t *picture, const struct zbl_text_layout *layout, const char *text, size_t length, int cursor, int mark)
{
	struct zbl_canvas canvas;
	unsigned width;

	width = layout->columns * ZBL_GALLANT_WIDTH;
	zbl_canvas_init(&canvas, picture, width, ZBL_GALLANT_HEIGHT, width);
	zbl_text_row_draw(&canvas, layout, text, length, cursor, mark);
}

/* Reports whether a row of a picture of the screen shows exactly the text, with the cursor and the mark told. */
static int
row_at(const uint32_t *pixels, unsigned row, const char *text, int cursor, int mark)
{
	static uint32_t picture[ZBL_TEXT_COLUMNS * ZBL_GALLANT_WIDTH * ZBL_GALLANT_HEIGHT];
	struct zbl_text_layout layout;
	unsigned width;
	unsigned y;
	size_t at;

	zbl_text_layout_make(&layout, mode_info.HorizontalResolution, mode_info.VerticalResolution);
	width = layout.columns * ZBL_GALLANT_WIDTH;
	grid_row_draw(picture, &layout, text, strlen(text), cursor, mark);
	for (y = 0; y < ZBL_GALLANT_HEIGHT; y++) {
		at = ((size_t)layout.top + row * ZBL_GALLANT_HEIGHT + y) * mode_info.HorizontalResolution + (size_t)layout.left;
		if (memcmp(pixels + at, picture + (size_t)y * width, width * 4U) != 0)
			return 0;
	}
	return 1;
}

/* Reports whether any row of a picture of the screen starts with the text. */
static int
screen_has(const uint32_t *pixels, const char *text)
{
	static uint32_t picture[ZBL_TEXT_COLUMNS * ZBL_GALLANT_WIDTH * ZBL_GALLANT_HEIGHT];
	struct zbl_text_layout layout;
	unsigned width;
	unsigned row;
	unsigned y;
	size_t at;
	int same;

	zbl_text_layout_make(&layout, mode_info.HorizontalResolution, mode_info.VerticalResolution);
	width = layout.columns * ZBL_GALLANT_WIDTH;
	grid_row_draw(picture, &layout, text, strlen(text), ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	for (row = 0; row < layout.rows; row++) {
		same = 1;
		for (y = 0; y < ZBL_GALLANT_HEIGHT && same; y++) {
			at = ((size_t)layout.top + row * ZBL_GALLANT_HEIGHT + y) * mode_info.HorizontalResolution + (size_t)layout.left;
			same = memcmp(pixels + at, picture + (size_t)y * width, strlen(text) * ZBL_GALLANT_WIDTH * 4U) == 0;
		}
		if (same)
			return 1;
	}
	return 0;
}

/* Reports whether the screen shows the command line's rows as the menu has them, on white. */
static int
console_matches(void)
{
	static uint32_t picture[ZBL_TEXT_COLUMNS * ZBL_GALLANT_WIDTH * ZBL_GALLANT_HEIGHT];
	struct zbl_text_layout layout;
	struct zbl_ok_view view;
	unsigned width;
	unsigned row;
	unsigned y;
	size_t pixels;
	size_t at;
	int mark;

	zbl_text_layout_make(&layout, mode_info.HorizontalResolution, mode_info.VerticalResolution);
	width = layout.columns * ZBL_GALLANT_WIDTH;
	pixels = (size_t)mode_info.HorizontalResolution * mode_info.VerticalResolution;
	for (at = 0; at < pixels; at++)
		expected_screen[at] = 0x00ffffffU;
	for (row = 0; row < layout.rows; row++) {
		zbl_menu_console_row(&boot_menu, row, &view);
		mark = view.mark;
		if (mark == ZBL_OK_NO_MARK)
			mark = ZBL_TEXT_NO_MARK;
		grid_row_draw(picture, &layout, view.text, view.length, view.cursor, mark);
		for (y = 0; y < ZBL_GALLANT_HEIGHT; y++) {
			at = ((size_t)layout.top + row * ZBL_GALLANT_HEIGHT + y) * mode_info.HorizontalResolution + (size_t)layout.left;
			memcpy(expected_screen + at, picture + (size_t)y * width, width * 4U);
		}
	}
	return memcmp(expected_screen, screen, pixels * 4U) == 0;
}

/* A turn of a wait: while the menu is up, the screen must be its picture or its rows. */
static EFI_STATUS EFIAPI
fake_stall(UINTN microseconds)
{
	struct zbl_canvas canvas;

	(void)microseconds;
	stall_calls++;
	empty_reads = 0;
	if (pictures_held() > 0 && root_partition.mounted)
		root_left_open = 1;
	if (pictures_held() > 0 && zbl_menu_console(&boot_menu)) {
		if (script_next != checked_next) {
			checked_next = script_next;
			screen_checks++;
			if (!console_matches())
				screen_mismatches++;
		}
	} else
	/* A countdown is redrawn only now and then, so it is not compared. */
	if (pictures_held() > 0 && boot_menu.machine != 0 && boot_menu.seconds == 0U && mode_info.HorizontalResolution == SCREEN_WIDTH) {
		if (script_next != checked_next) {
			checked_next = script_next;
			memset(expected_screen, 0, sizeof(expected_screen));
			zbl_canvas_init(&canvas, expected_screen, SCREEN_WIDTH, SCREEN_HEIGHT, SCREEN_WIDTH);
			zbl_menu_draw(&boot_menu, &canvas);
			screen_checks++;
			if (memcmp(expected_screen, screen, SCREEN_WIDTH * SCREEN_HEIGHT * 4U) != 0)
				screen_mismatches++;
		}
	}
	if (stall_calls >= stall_limit)
		siglongjmp(stopped, RUN_GAVE_UP);
	return EFI_SUCCESS;
}

/* The rest of the firmware. */

static EFI_STATUS EFIAPI
fake_output_string(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *self, const CHAR16 *string)
{
	(void)self;
	while (*string != 0 && console_used + 1U < CONSOLE_BYTES) {
		console_text[console_used] = (char)*string;
		console_used++;
		string++;
	}
	console_text[console_used] = '\0';
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_locate_protocol(const EFI_GUID *protocol, void *registration, void **interface)
{
	(void)registration;
	if (!gop_absent && memcmp(protocol, &EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
		*interface = &gop;
		return EFI_SUCCESS;
	}
	return EFI_NOT_FOUND;
}

static EFI_STATUS EFIAPI
fake_handle_protocol(EFI_HANDLE handle, const EFI_GUID *protocol, void **interface)
{
	struct fake_disk *disk;

	if (handle == &image_token && memcmp(protocol, &EFI_LOADED_IMAGE_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
		*interface = &loaded_image;
		return EFI_SUCCESS;
	}
	if (handle == &console_token) {
		if (memcmp(protocol, &EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_GUID, sizeof(*protocol)) != 0)
			return EFI_UNSUPPORTED;
		*interface = &input_ex;
		return EFI_SUCCESS;
	}
	if ((uintptr_t)handle < (uintptr_t)disks || (uintptr_t)handle >= (uintptr_t)(disks + FAKE_DISKS))
		return EFI_UNSUPPORTED;
	disk = handle;
	if (!disk->present)
		return EFI_UNSUPPORTED;
	if (memcmp(protocol, &EFI_DEVICE_PATH_PROTOCOL_GUID, sizeof(*protocol)) == 0)
		*interface = disk->path;
	else if (memcmp(protocol, &EFI_BLOCK_IO_PROTOCOL_GUID, sizeof(*protocol)) == 0)
		*interface = &disk->block;
	else if (memcmp(protocol, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, sizeof(*protocol)) == 0 && disk == &disks[DISK_ESP])
		*interface = &file_system;
	else
		return EFI_UNSUPPORTED;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_set_watchdog(UINTN timeout, UINT64 code, UINTN size, CHAR16 *data)
{
	(void)code;
	(void)size;
	(void)data;
	if (timeout == 0)
		watchdog_stops++;
	return EFI_SUCCESS;
}

static void
boot_variable_set(const char *name, const void *data, UINTN size)
{
	struct boot_variable *variable;

	variable = &boot_variables[boot_variable_count];
	boot_variable_count++;
	(void)snprintf(variable->name, sizeof(variable->name), "%s", name);
	memcpy(variable->data, data, size);
	variable->size = size;
}

/* A Boot#### entry of a partition of another disk, in the short form. */
static void
boot_entry_set(unsigned number, const char *description, const uint8_t *signature)
{
	uint8_t option[256];
	uint8_t path[DEVICE_PATH_BYTES];
	char name[16];
	size_t used;
	size_t length;
	size_t index;

	/* HD(1, signature) and its end node. */
	memset(path, 0, sizeof(path));
	path[0] = 4;
	path[1] = 1;
	path[2] = 42;
	put_le(path + 4, 1, 4);
	memcpy(path + 24, signature, 16);
	path[40] = 2;
	path[41] = 2;
	path[42] = 0x7f;
	path[43] = 0xff;
	path[44] = 4;
	length = 46;

	memset(option, 0, sizeof(option));
	put_le(option, 1, 4);
	put_le(option + 4, length, 2);
	used = 6;
	for (index = 0; index <= strlen(description); index++) {
		put_le(option + used, (uint8_t)description[index], 2);
		used += 2;
	}
	memcpy(option + used, path, length);
	used += length;
	(void)snprintf(name, sizeof(name), "Boot%04X", number);
	boot_variable_set(name, option, used);
}

static EFI_STATUS EFIAPI
fake_get_variable(CHAR16 *name, const EFI_GUID *vendor, UINT32 *attributes, UINTN *size, void *data)
{
	char plain[24];
	unsigned index;
	size_t at;

	(void)vendor;
	for (at = 0; name[at] != 0 && at + 1U < sizeof(plain); at++)
		plain[at] = (char)name[at];
	plain[at] = '\0';
	for (index = 0; index < boot_variable_count; index++) {
		if (strcmp(boot_variables[index].name, plain) != 0)
			continue;
		if (*size < boot_variables[index].size) {
			*size = boot_variables[index].size;
			return EFI_BUFFER_TOO_SMALL;
		}
		memcpy(data, boot_variables[index].data, boot_variables[index].size);
		*size = boot_variables[index].size;
		if (attributes != 0)
			*attributes = 7U;
		return EFI_SUCCESS;
	}
	if (name[0] == 'O' && name[13] == 'S' && *size >= 8U) {
		/* OsIndicationsSupported: the firmware setup can be asked for. */
		memset(data, 0, 8U);
		((uint8_t *)data)[0] = 1;
		*size = 8U;
		if (attributes != 0)
			*attributes = 6U;
		return EFI_SUCCESS;
	}
	return EFI_NOT_FOUND;
}

/* The variable of this name, or 0. */
static struct boot_variable *
find_variable(const char *name)
{
	unsigned index;

	for (index = 0; index < boot_variable_count; index++) {
		if (strcmp(boot_variables[index].name, name) == 0)
			return &boot_variables[index];
	}
	return 0;
}

/* Sets or removes the mark of a trial, which is read back. */
static EFI_STATUS
try_variable_set(UINT32 attributes, UINTN size, const void *data)
{
	struct boot_variable *variable;

	variable = find_variable("ZedbsdBootTry");
	if (size == 0) {
		if (variable != 0)
			variable->name[0] = '\0';
		return EFI_SUCCESS;
	}
	variable_writes++;
	if (try_set_failures > 0) {
		try_set_failures--;
		return EFI_DEVICE_ERROR;
	}
	try_attributes = attributes;
	event_add('v');
	if (variable == 0) {
		boot_variable_set("ZedbsdBootTry", data, size);
		return EFI_SUCCESS;
	}
	memcpy(variable->data, data, size);
	variable->size = size;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_set_variable(CHAR16 *name, const EFI_GUID *vendor, UINT32 attributes, UINTN size, const void *data)
{
	(void)vendor;
	if (name[0] == 'Z' && name[6] == 'B' && name[10] == 'T')
		return try_variable_set(attributes, size, data);
	if (name[0] == 'B' && name[4] == 'N') {
		next_writes++;
		next_attributes = attributes;
		next_size = size;
		if (size == sizeof(next_bytes))
			memcpy(next_bytes, data, size);
		if (size == 0)
			return next_clear_status;
		return next_status;
	}
	if (name[0] == 'O') {
		indication_writes++;
		return indication_status;
	}
	if (size != 0 && !(name[0] == 'Z' && name[6] == 'B' && name[10] == 'K'))
		variable_writes++;
	return EFI_SUCCESS;
}

static void EFIAPI
fake_reset_system(int type, EFI_STATUS status, UINTN size, void *data)
{
	struct zbl_canvas canvas;

	(void)status;
	(void)size;
	(void)data;
	resets++;
	reset_type = type;

	/* A machine that shows no menu has its words on the console. */
	if (boot_menu.machine == 0) {
		if (reset_returns)
			return;
		siglongjmp(stopped, RUN_RESET);
	}

	/* The command line shows its words as rows; nothing draws after this call. */
	if (zbl_menu_console(&boot_menu)) {
		reset_words[0] = '\0';
		reset_words_shown = console_matches();
		if (reset_returns)
			return;
		siglongjmp(stopped, RUN_RESET);
	}

	/* The words must be on the screen already: nothing draws after this call. */
	(void)snprintf(reset_words, sizeof(reset_words), "%s", boot_menu.refused ? boot_menu.refusal : "");
	memset(expected_screen, 0, sizeof(expected_screen));
	zbl_canvas_init(&canvas, expected_screen, SCREEN_WIDTH, SCREEN_HEIGHT, SCREEN_WIDTH);
	zbl_menu_draw(&boot_menu, &canvas);
	reset_words_shown = memcmp(expected_screen, screen, SCREEN_WIDTH * SCREEN_HEIGHT * 4U) == 0;
	if (reset_returns)
		return;
	siglongjmp(stopped, RUN_RESET);
}

/* A privileged instruction: cli is the loader halting; a read of CR4 reads zero. */
static void
fault(int signal_number, siginfo_t *information, void *context)
{
	static const int registers[16] = { REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
					   REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15 };
	ucontext_t *state;
	const uint8_t *code;
	unsigned high;
	unsigned at;

	(void)information;
	state = context;
	code = (const uint8_t *)state->uc_mcontext.gregs[REG_RIP];
	if (code[0] == 0xfaU)
		siglongjmp(stopped, RUN_HALTED);
	at = 0;
	high = 0;
	if ((code[0] & 0xf0U) == 0x40U) {
		high = (code[0] & 1U) * 8U;
		at = 1;
	}
	if (code[at] == 0x0fU && code[at + 1U] == 0x20U) {
		state->uc_mcontext.gregs[registers[high + (code[at + 2U] & 7U)]] = 0;
		state->uc_mcontext.gregs[REG_RIP] += at + 3U;
		return;
	}
	printf("FAIL: unexpected fault (signal %d)\n", signal_number);
	exit(1);
}

/* The worlds. */

/* Forgets the loader's pages, as a restart of the machine does. */
static void
pages_forget(void)
{
	unsigned index;

	for (index = 0; index < FAKE_RECORDS; index++) {
		if (page_records[index].used) {
			(void)munmap(page_records[index].address, page_records[index].amount * PAGE_SIZE);
			page_records[index].used = 0;
		}
	}
	menu_storage = 0;
}

static void
world_reset(void)
{
	unsigned index;

	pages_forget();
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (pool_records[index].used) {
			free(pool_records[index].address);
			pool_records[index].used = 0;
		}
	}
	for (index = 0; index < entry_count; index++) {
		free(entries[index].bytes);
		entries[index].bytes = 0;
		entries[index].present = 0;
	}
	entry_count = 0;
	memset(disks, 0, sizeof(disks));
	set_disk(DISK_ESP, esp_image, sizeof(esp_image), 0, 1, uuid_esp, 1);
	set_disk(1, image_a, image_a_bytes, 0, 2, uuid_a, 1);
	set_disk(2, image_b, image_b_bytes, 0, 3, uuid_b, 1);

	set_entry("vmunix", kernels[0], KERNEL_FILE_BYTES, 1);
	set_entry("vmunix-2", kernels[1], KERNEL_FILE_BYTES, 9);
	set_entry("rootfs.img", image_bytes_small, sizeof(image_bytes_small), 1);
	set_entry("data.img", image_bytes_small, sizeof(image_bytes_small), 1);
	set_text("zedbsd.cfg", USUAL);

	memset(&root_partition, 0, sizeof(root_partition));
	memset(&boot_menu, 0, sizeof(boot_menu));
	held_start = 0;
	held_length = 0;
	file_writes = 0;
	variable_writes = 0;
	trial_writable = 0;
	trial_write_failures = 0;
	try_set_failures = 0;
	try_attributes = 0;
	events[0] = '\0';
	event_count = 0;
	indication_writes = 0;
	indication_status = EFI_SUCCESS;
	boot_variable_count = 0;
	next_writes = 0;
	next_attributes = 0;
	next_size = 0;
	memset(next_bytes, 0, sizeof(next_bytes));
	next_status = EFI_SUCCESS;
	next_clear_status = EFI_SUCCESS;
	reset_returns = 0;
	resets = 0;
	reset_type = -1;
	reset_words_shown = 0;
	reset_words[0] = '\0';
	watchdog_stops = 0;
	picture_budget = 1000;
	pictures_allocated = 0;
	pictures_at_kernel = 0;
	storage_budget = 1000;
	storage_allocated = 0;
	strip_budget = 1000;
	forbidden_calls = 0;
	pictures_at_exit = -1;
	bad_frees = 0;
	directory_fails = 0;
	kernel_read_failures = 0;
	refuse_places = 0;
	gop_absent = 0;
	gop.Blt = fake_blt;
	modifiers_held = 0;
	modifiers_until = 0;
	open_files = 0;
	root_left_open = 0;
	root_reads = 0;
	copy_searches = 0;
	screen_checks = 0;
	screen_mismatches = 0;
	looking_seen = 0;
	script_count = 0;
	script_next = 0;
	choose_mode(0);
	memset(screen, 0, sizeof(screen));
}

/* Runs the loader until it ends, giving keys at their stalls. */
static void
run(unsigned limit)
{
	int code;

	stall_calls = 0;
	empty_reads = 0;
	page_calls = 0;
	pool_calls = 0;
	page_total = 0;
	pool_total = 0;
	memset(closed_screen, 0, sizeof(closed_screen));
	controller_connects = 0;
	stall_limit = limit;
	script_next = 0;
	input_emptied = 0;
	console_used = 0;
	console_text[0] = '\0';
	boot_parameters[0] = '\0';
	boot_seed = 0;
	checked_next = ~0U;
	code = sigsetjmp(stopped, 1);
	if (code == 0) {
		(void)loader_efi_main(&image_token, &system_table);
		ran = 0;
		return;
	}
	ran = (enum outcome)code;
}

/* What every finished run must keep: no write but the allowed ones, and the menu's pages gone. */
static void
check_clean(void)
{
	check(file_writes == 0, "no file was written");
	check(variable_writes == 0, "no variable was written");
	check(next_writes == 0, "BootNext was not written");
	check(bad_frees == 0, "nothing was freed twice");
	check(screen_mismatches == 0, "the screen is the menu's picture");
	check(forbidden_calls == 0, "no block, file or device was written or reset");
	check(!root_left_open, "the root partition was closed while the menu was up");
}

static void
check_booted(unsigned seed, const char *part)
{
	check(ran == RUN_BOOTED, "the kernel was started");
	check(boot_seed == seed, "the expected kernel was loaded");
	check(strstr(boot_parameters, part) != 0, "the parameters hold the expected text");
	check(pictures_at_kernel == 0, "no picture was held while the kernel was loaded");
	check(pictures_at_exit == 0, "no picture was held at the end");
	check(open_files == 0, "no file was left open");
	check_clean();
}

/*
 * Boots the text the menu made as zedbsd.cfg without a key, and compares the
 * kernel and the parameters with what the menu booted.
 */
static void
check_same_as_file(void)
{
	static char text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	static char parameters[sizeof(boot_parameters)];
	const struct zbl_config *result;
	unsigned seed;
	size_t size;

	result = zbl_menu_result(&boot_menu);
	check(result != 0, "the menu has its result");
	if (result == 0)
		return;
	size = result->size;
	memcpy(text, result->text, size);
	text[size] = '\0';
	memcpy(parameters, boot_parameters, sizeof(parameters));
	seed = boot_seed;

	script_count = 0;
	set_text("zedbsd.cfg", text);
	pages_forget();
	memset(&root_partition, 0, sizeof(root_partition));
	run(5000);
	check(ran == RUN_BOOTED, "the same text boots from a file");
	check(boot_seed == seed, "the same kernel from a file");
	check(strcmp(boot_parameters, parameters) == 0, "the same parameters from a file");
}

/* The cases. */

static void
test_usual(void)
{
	case_name = "no key";
	world_reset();
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(pictures_allocated == 0, "the menu was not opened");
	check(watchdog_stops == 0, "the watchdog was left");

	case_name = "key, Enter";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_UP(30);
	KEY_ENTER(40);
	run(5000);
	check(pictures_allocated == 2, "the menu took two pictures");
	check(screen_checks > 0, "the menu was drawn");
	check(watchdog_stops == 1, "the watchdog was stopped");
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check_same_as_file();
}

static void
test_choices(void)
{
	static const char before[] = "kernel=vmunix-2\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=800x600\n";

	case_name = "another kernel, once";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_ENTER(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	KEY_DOWN(70);
	KEY_DOWN(80);
	KEY_DOWN(90);
	KEY_DOWN(100);
	KEY_ENTER(110);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);
	check_same_as_file();

	case_name = "a partition's kernel";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_ENTER(40);
	KEY_UP(50);
	KEY_ENTER(60);
	KEY_DOWN(70);
	KEY_DOWN(80);
	KEY_DOWN(90);
	KEY_DOWN(100);
	KEY_ENTER(110);
	run(5000);
	check_booted(4, "rootpart=PARTUUID=" TEXT_A);
	check_same_as_file();

	case_name = "another partition";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_ENTER(50);
	KEY_DOWN(60);
	KEY_ENTER(70);
	KEY_DOWN(80);
	KEY_DOWN(90);
	KEY_DOWN(100);
	KEY_ENTER(110);
	run(5000);
	check(ran == RUN_BOOTED, "the kernel was started");
	check(strstr(boot_parameters, "rootpart=PARTUUID=" TEXT_B) != 0, "the second partition is the root");
	check_clean();
	check_same_as_file();

	case_name = "a system image";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_ENTER(50);
	KEY_DOWN(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	KEY_DOWN(90);
	KEY_DOWN(100);
	KEY_DOWN(110);
	KEY_ENTER(120);
	run(5000);
	check(ran == RUN_BOOTED, "the kernel was started");
	check(strstr(boot_parameters, "overlay-root=") != 0, "an image is the system");
	check(strstr(boot_parameters, "rootfs.img") != 0, "the image is named");
	check_clean();
	check_same_as_file();

	case_name = "an option";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_ENTER(70);
	key(80, ' ', 0);
	KEY_ESC(90);
	KEY_DOWN(100);
	KEY_ENTER(110);
	run(5000);
	check_booted(1, "kmsg=console");
	check_same_as_file();

	case_name = "the settings before";
	world_reset();
	set_text("zedbsd.bak", before);
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	KEY_DOWN(90);
	KEY_DOWN(100);
	KEY_DOWN(110);
	KEY_DOWN(120);
	KEY_ENTER(130);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);
	check_same_as_file();
}

static void
test_time(void)
{
	case_name = "sixty seconds";
	world_reset();
	open_command_line(10);
	run(10000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(stall_calls >= 3010U && stall_calls < 3100U, "sixty seconds passed on the command line");

	case_name = "a key at the last second";
	world_reset();
	open_command_line(10);
	key(10U + 59U * 50U, 'z', 0);
	run(10U + 59U * 50U + 600U * 50U);
	check(ran == RUN_GAVE_UP, "nothing starts after a key");
	check(boot_menu.seconds == 0U, "the countdown ended");
	check_clean();
}

static void
test_leave(void)
{
	case_name = "Esc opens the command line";
	world_reset();
	open_menu(10);
	KEY_ESC(20);
	run(500);
	check(ran == RUN_GAVE_UP, "nothing starts");
	check(boot_menu.screen == ZBL_MENU_CLI && boot_menu.depth == 1U, "the command line is over the menu");
	check(boot_menu.seconds == 0U, "the countdown ended");
	check(pictures_allocated == 4, "the menu was run again for the command line");

	case_name = "Esc twice, then Start zedBSD";
	world_reset();
	open_menu(10);
	KEY_ESC(20);
	KEY_ESC(30);
	KEY_ENTER(40);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(pictures_allocated == 4, "the menu was made once");

	case_name = "Esc from the menu again, the command line again";
	world_reset();
	open_menu(10);
	KEY_ESC(20);
	KEY_ESC(30);
	KEY_ESC(40);
	run(500);
	check(boot_menu.screen == ZBL_MENU_CLI, "the command line is up");

	/* What was chosen in the menu stays after leaving it. */
	case_name = "a choice kept through the command line";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_ENTER(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	KEY_ESC(70);
	KEY_ESC(80);
	KEY_ESC(90);
	KEY_DOWN(100);
	KEY_ENTER(110);
	KEY_DOWN(120);
	KEY_DOWN(130);
	KEY_DOWN(140);
	KEY_DOWN(150);
	KEY_ENTER(160);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);
}

/* Paints what the firmware left on the screen before the loader ran. */
static void
paint_firmware_picture(void)
{
	size_t index;

	for (index = 0; index < (size_t)mode_info.HorizontalResolution * mode_info.VerticalResolution; index++)
		screen[index] = 0x00c0d0e0U ^ (uint32_t)(index % 251U);
	memcpy(expected_screen, screen, sizeof(screen));
}

static int
screen_is_black(void)
{
	size_t index;

	for (index = 0; index < (size_t)mode_info.HorizontalResolution * mode_info.VerticalResolution; index++) {
		if (screen[index] != 0U)
			return 0;
	}
	return 1;
}

#define FIRMWARE_LOGO_TEXT USUAL "kmsg=quiet\nlogo=firmware\n"

/* The same without the wait, as an image with the firmware's logo names it. */
#define FIRMWARE_LOGO_NO_WAIT "kernel=vmunix\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=0\nvideo=800x600\nkmsg=quiet\nlogo=firmware\n"

/* logo=firmware: the picture stays through a start without the first screen, and is black after it. */
static void
test_firmware_logo(void)
{
	case_name = "firmware logo, no key";
	world_reset();
	set_text("zedbsd.cfg", FIRMWARE_LOGO_TEXT);
	paint_firmware_picture();
	run(5000);
	check_booted(1, "logo=firmware");
	check(screen_is_black(), "the screen is black after the first screen");
	check(console_used == 0U, "no text was written");

	case_name = "firmware logo, menu.wait=0";
	world_reset();
	set_text("zedbsd.cfg", FIRMWARE_LOGO_NO_WAIT);
	paint_firmware_picture();
	run(5000);
	check_booted(1, "logo=firmware");
	check(memcmp(screen, expected_screen, (size_t)mode_info.HorizontalResolution * mode_info.VerticalResolution * 4U) == 0,
	      "the firmware's picture is left");
	check(stall_calls == 0U && console_used == 0U, "no wait, no text");

	/* Control-C typed while the loader runs opens the command line without the first screen. */
	case_name = "firmware logo, menu.wait=0, Control-C typed";
	world_reset();
	set_text("zedbsd.cfg", FIRMWARE_LOGO_NO_WAIT);
	paint_firmware_picture();
	key_later(0, 0x03);
	run(1);
	check(ran == RUN_GAVE_UP && boot_menu.machine != 0 && boot_menu.screen == ZBL_MENU_CLI, "the command line is up at once");
	check(pictures_held() == 2, "the command line holds its pictures");

	case_name = "firmware logo, Esc from the menu";
	world_reset();
	set_text("zedbsd.cfg", FIRMWARE_LOGO_TEXT);
	paint_firmware_picture();
	open_menu(10);
	KEY_ESC(20);
	KEY_ESC(30);
	KEY_ENTER(40);
	run(5000);
	check_booted(1, "logo=firmware");
	check(screen_is_black(), "the screen is black after the menu");

	case_name = "firmware logo, booted from the menu";
	world_reset();
	set_text("zedbsd.cfg", FIRMWARE_LOGO_TEXT);
	paint_firmware_picture();
	open_menu(10);
	KEY_DOWN(20);
	KEY_UP(30);
	KEY_ENTER(40);
	run(5000);
	check_booted(1, "logo=firmware");
	check(screen_is_black(), "the screen is black after the menu");
}

/* Reports whether a row of the screen shows exactly the text, without a cursor or the mark. */
static int
row_shows(unsigned row, const char *text)
{
	static uint32_t picture[ZBL_TEXT_COLUMNS * ZBL_GALLANT_WIDTH * ZBL_GALLANT_HEIGHT];
	struct zbl_text_layout layout;
	struct zbl_canvas canvas;
	unsigned width;
	unsigned y;
	size_t at;

	zbl_text_layout_make(&layout, mode_info.HorizontalResolution, mode_info.VerticalResolution);
	width = layout.columns * ZBL_GALLANT_WIDTH;
	zbl_canvas_init(&canvas, picture, width, ZBL_GALLANT_HEIGHT, width);
	zbl_text_row_draw(&canvas, &layout, text, strlen(text), ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	for (y = 0; y < ZBL_GALLANT_HEIGHT; y++) {
		at = ((size_t)layout.top + row * ZBL_GALLANT_HEIGHT + y) * mode_info.HorizontalResolution + (size_t)layout.left;
		if (memcmp(screen + at, picture + (size_t)y * width, width * 4U) != 0)
			return 0;
	}
	return 1;
}

/* The row of the first screen without a notice that says what is started. */
#define ROW_BOOT	7U

/* A start with no menu.wait= line: one and a half seconds on the first screen. */
#define NO_WAIT_LINE "kernel=rootpart:/boot/vmunix\nrootpart=PARTUUID=" TEXT_A "\nvideo=800x600\n"

/* What the first screen says of a usual start of the boot partition's kernel. */
#define FIRST_LINE "Boot device: disk0:1  File and args:"

/* The first screen and the ways from it. */
static void
test_first_screen(void)
{
	case_name = "a usual start of a root kernel";
	world_reset();
	set_text("zedbsd.cfg", NO_WAIT_LINE);
	run(10);
	check(ran == RUN_GAVE_UP, "the wait is running");
	check(row_at(screen, ROW_BOOT, "Boot device: disk0:2  File and args:", 37, ZBL_TEXT_NO_MARK),
	      "the root partition is named, the cursor after it");
	check(row_shows(ROW_BOOT + 1U, "") && row_shows(ROW_BOOT + 2U, ""), "nothing under it");

	world_reset();
	set_text("zedbsd.cfg", NO_WAIT_LINE);
	run(5000);
	check_booted(3, "rootpart=PARTUUID=" TEXT_A);
	check(stall_calls == 75U, "one and a half seconds");
	check(controller_connects == 3U, "every controller connected once, as the kernel's reading needs");
	check(pictures_allocated == 0, "the menu was not opened");

	case_name = "a usual start of a FAT kernel";
	world_reset();
	run(10);
	check(row_at(screen, ROW_BOOT, "Boot device: disk0:1  File and args:", 37, ZBL_TEXT_NO_MARK),
	      "the boot partition is named");

	world_reset();
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(stall_calls == 50U && controller_connects == 0U, "one second, nothing connected");

	case_name = "Return at the first screen";
	world_reset();
	KEY_ENTER(10);
	run(500);
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_CLI && boot_menu.depth == 1U, "the command line is up");
	check(row_shows(ROW_BOOT, FIRST_LINE) && row_shows(ROW_BOOT + 1U, ""), "an empty row under what is started");
	check(row_at(screen, ROW_BOOT + 2U, "ok ", 3, ZBL_TEXT_NO_MARK), "then the prompt, the Return not typed");

	case_name = "a letter at the first screen";
	world_reset();
	KEY_PLAIN(10);
	run(500);
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_CLI, "the command line is up");
	check(row_at(screen, ROW_BOOT + 2U, "ok ", 3, ZBL_TEXT_NO_MARK), "the letter not typed");

	case_name = "an arrow at the first screen";
	world_reset();
	KEY_UP(20);
	run(500);
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_CLI, "the command line is up");

	case_name = "Escape at the first screen";
	world_reset();
	KEY_ESC(30);
	run(500);
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_CLI, "the command line is up");

	case_name = "Control-C at the first screen";
	world_reset();
	open_command_line(10);
	run(500);
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_CLI && boot_menu.depth == 1U, "the command line is up");

	case_name = "Control-C, Esc and Esc";
	world_reset();
	open_command_line(10);
	KEY_ESC(20);
	run(500);
	check(boot_menu.screen == ZBL_MENU_MAIN, "Escape shows the menu");
	world_reset();
	open_command_line(10);
	KEY_ESC(20);
	KEY_ESC(30);
	run(500);
	check(boot_menu.screen == ZBL_MENU_CLI, "Escape on the menu shows the command line");

	case_name = "Control-C, then sixty seconds";
	world_reset();
	open_command_line(10);
	run(10000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(stall_calls >= 3010U && stall_calls < 3100U, "sixty seconds passed on the command line");

	case_name = "a letter ends the sixty seconds, between the screens too";
	world_reset();
	open_command_line(10);
	key(20, 'x', 0);
	KEY_ESC(30);
	KEY_ESC(40);
	run(20000);
	check(ran == RUN_GAVE_UP, "nothing starts by itself");
	check(boot_menu.seconds == 0U, "the countdown ended");

	case_name = "boot typed on the command line";
	world_reset();
	open_command_line(10);
	key(20, 'b', 0);
	key(30, 'o', 0);
	key(40, 'o', 0);
	key(50, 't', 0);
	KEY_ENTER(60);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(screen_is_black(), "the screen is black after the command line");

	/* A Return left from the firmware's menu counts for nothing. */
	case_name = "Return before the first screen";
	world_reset();
	KEY_ENTER(0);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(pictures_allocated == 0 && stall_calls == 50U, "no menu");
}

/* The settings of the keys typed ahead, with and without the wait of the first screen. */
#define NO_WAIT_SETTINGS "kernel=vmunix\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=0\nvideo=800x600\n"

/* The keys typed as the loader starts, before and after its first look at the keyboard. */
static void
test_typed_ahead(void)
{
	static const char *const settings[2] = { NO_WAIT_SETTINGS, USUAL };
	static const unsigned waited[2] = { 0U, 50U };
	static const char *const names[2] = { "menu.wait=0", "menu.wait=1" };
	char name[96];
	unsigned wait;
	unsigned later;

	for (wait = 0; wait < 2U; wait++) {
		for (later = 0; later < 2U; later++) {
			/* Control-C opens the command line only when nothing is waited for; else it is dropped. */
			(void)snprintf(name, sizeof(name), "%s, Control-C typed %s", names[wait], later ? "while loading" : "at the start");
			case_name = name;
			world_reset();
			set_text("zedbsd.cfg", settings[wait]);
			if (later)
				key_later(0, 0x03);
			else
				key(0, 0x03, 0);
			if (waited[wait] == 0U) {
				run(1);
				check(ran == RUN_GAVE_UP && boot_menu.machine != 0 && boot_menu.screen == ZBL_MENU_CLI,
				      "the command line is up at once");
				check(pictures_held() == 2, "the command line holds its pictures");
			} else {
				run(5000);
				check_booted(1, "rootpart=PARTUUID=" TEXT_A);
				check(pictures_allocated == 0 && stall_calls == waited[wait], "no menu");
			}

			/* A letter counts for nothing: the usual start goes on. */
			(void)snprintf(name, sizeof(name), "%s, a letter typed %s", names[wait], later ? "while loading" : "at the start");
			case_name = name;
			world_reset();
			set_text("zedbsd.cfg", settings[wait]);
			if (later)
				key_later(0, 'x');
			else
				KEY_PLAIN(0);
			run(5000);
			check_booted(1, "rootpart=PARTUUID=" TEXT_A);
			check(pictures_allocated == 0 && stall_calls == waited[wait], "no menu");

			/* A Return counts for nothing: the usual start goes on. */
			(void)snprintf(name, sizeof(name), "%s, Return typed %s", names[wait], later ? "while loading" : "at the start");
			case_name = name;
			world_reset();
			set_text("zedbsd.cfg", settings[wait]);
			if (later)
				key_later(0, '\r');
			else
				KEY_ENTER(0);
			run(5000);
			check_booted(1, "rootpart=PARTUUID=" TEXT_A);
			check(pictures_allocated == 0 && stall_calls == waited[wait], "no menu");
		}

		/* Ctrl changes the boot and opens nothing, with a key typed or without. */
		(void)snprintf(name, sizeof(name), "%s, Ctrl held", names[wait]);
		case_name = name;
		world_reset();
		set_text("zedbsd.cfg", settings[wait]);
		modifiers_held = EFI_LEFT_CONTROL_PRESSED;
		modifiers_until = 100;
		run(5000);
		check_booted(1, "kmsg=console");
		check(pictures_allocated == 0 && stall_calls == waited[wait], "no menu");

		(void)snprintf(name, sizeof(name), "%s, Ctrl with a key at the start", names[wait]);
		case_name = name;
		world_reset();
		set_text("zedbsd.cfg", settings[wait]);
		modifiers_held = EFI_LEFT_CONTROL_PRESSED;
		modifiers_until = 100;
		KEY_PLAIN(0);
		run(5000);
		check_booted(1, "kmsg=console");
		check(pictures_allocated == 0 && stall_calls == waited[wait], "no menu");

		/*
		 * Without a wait the Ctrl of Control-C is no boot key: what boots from
		 * the command line has no kmsg=console.  With one, the Control-C is
		 * dropped and the Ctrl held stays a boot key.
		 */
		(void)snprintf(name, sizeof(name), "%s, Ctrl and Control-C at the start", names[wait]);
		case_name = name;
		world_reset();
		set_text("zedbsd.cfg", settings[wait]);
		modifiers_held = EFI_LEFT_CONTROL_PRESSED;
		modifiers_until = 100;
		key(0, 0x03, 0);
		(void)type_line(120, "boot");
		run(5000);
		check_booted(1, "rootpart=PARTUUID=" TEXT_A);
		if (waited[wait] == 0U)
			check(strstr(boot_parameters, "kmsg=console") == 0, "no kmsg=console");
		else
			check(strstr(boot_parameters, "kmsg=console") != 0, "kmsg=console");
	}
}

static void
test_pictures(void)
{
	static struct loader_context flusher;

	case_name = "one picture";
	world_reset();
	picture_budget = 1;
	open_menu(10);
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_UP(40);
	KEY_UP(50);
	KEY_ENTER(60);
	run(5000);
	check(pictures_allocated == 1, "one picture was taken");
	check(screen_checks > 0, "the menu was drawn");
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);

	case_name = "no picture";
	world_reset();
	picture_budget = 0;
	open_command_line(10);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(strstr(console_text, "loader: no memory for the menu") != 0, "the reason is on the screen");
	flusher.system = &system_table;
	flusher.boot = &boot_services;
	console_flush(&flusher);
	check(strstr(console_text, "loader: no memory for the menu") != 0, "the reason is told");
}

static void
test_refusals(void)
{
	static const char before[] = "kernel=vmunix-2\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=1600x900\n";

	case_name = "a video mode the screen has not";
	world_reset();
	set_text("zedbsd.bak", before);
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	KEY_DOWN(90);
	KEY_DOWN(100);
	KEY_DOWN(110);
	KEY_DOWN(120);
	KEY_ENTER(130);
	run(1000);
	check(ran == RUN_GAVE_UP, "nothing starts");
	check(boot_menu.refused, "the refusal is shown");
	check(strcmp(boot_menu.refusal, "This screen has no mode of that size.") == 0, "the refusal says why");
	check(screen_checks > 0, "the menu was drawn");
	check_clean();

	case_name = "the usual start after a refusal";
	world_reset();
	set_text("zedbsd.bak", before);
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	KEY_DOWN(90);
	KEY_DOWN(100);
	KEY_DOWN(110);
	KEY_DOWN(120);
	KEY_ENTER(130);
	KEY_ESC(140);
	KEY_ESC(150);
	KEY_ESC(160);
	KEY_ENTER(170);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);

	case_name = "firmware settings";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	run(5000);
	check(ran == RUN_RESET, "the machine restarts");
	check(indication_writes == 1, "the firmware settings were asked for");
	check(reset_type == EfiResetCold, "it is a restart");
	check(strcmp(reset_words, "Restarting into firmware settings...") == 0 && reset_words_shown, "the words came first");
	check_clean();

	case_name = "firmware settings refused";
	world_reset();
	indication_status = EFI_DEVICE_ERROR;
	open_menu(10);
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	run(500);
	check(resets == 0, "the machine goes on");
	check(boot_menu.refused && strcmp(boot_menu.refusal, "The firmware settings cannot be opened from here.") == 0, "the refusal is told");
	check_clean();

	case_name = "restart";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_ENTER(70);
	run(5000);
	check(ran == RUN_RESET, "the machine restarts");
	check(indication_writes == 0, "no variable for a restart");
	check(reset_type == EfiResetCold, "it is a restart");
	check(strcmp(reset_words, "Restarting...") == 0 && reset_words_shown, "the words came first");
	check_clean();

	case_name = "power off";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	run(5000);
	check(ran == RUN_RESET, "the machine turns off");
	check(reset_type == EfiResetShutdown, "it is a power off");
	check(strcmp(reset_words, "Turning off...") == 0 && reset_words_shown, "the words came first");
	check_clean();
}

/* Three entries: the loader's own, which is the current one, and two others. */
static void
other_systems(void)
{
	static const uint8_t order_bytes[6] = { 0, 0, 1, 0, 2, 0 };
	static const uint8_t current_bytes[2] = { 0, 0 };

	boot_variable_set("BootOrder", order_bytes, sizeof(order_bytes));
	boot_variable_set("BootCurrent", current_bytes, sizeof(current_bytes));
	boot_entry_set(0, "zedBSD", uuid_esp);
	boot_entry_set(1, "Windows Boot Manager", uuid_a);
	boot_entry_set(2, "UEFI: USB", uuid_b);
}

static void
test_other_systems(void)
{
	/* Main: Start zedBSD, Choose, Recovery, Command line, Start another system. */
	case_name = "another system";
	world_reset();
	other_systems();
	open_menu(10);
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	run(5000);
	check(ran == RUN_RESET, "the machine restarts");
	check(reset_type == EfiResetCold, "it is a restart");
	check(next_writes == 1 && next_size == 2U && next_attributes == 7U, "BootNext was written once");
	check(next_bytes[0] == 2 && next_bytes[1] == 0, "it names the second entry");
	check(strcmp(reset_words, "Restarting into UEFI: USB...") == 0 && reset_words_shown, "the words came first");
	check(variable_writes == 0 && indication_writes == 0 && file_writes == 0, "nothing else was written");

	case_name = "BootNext refused";
	world_reset();
	other_systems();
	next_status = EFI_DEVICE_ERROR;
	open_menu(10);
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	KEY_ENTER(70);
	run(500);
	check(resets == 0, "the machine goes on");
	check(next_writes == 1, "one try");
	check(boot_menu.refused &&
	      strcmp(boot_menu.refusal, "The firmware did not take the choice. Use the firmware's own boot menu.") == 0,
	      "the refusal is told");
	check(variable_writes == 0 && indication_writes == 0 && file_writes == 0, "nothing else was written");

	case_name = "the restart does not happen";
	world_reset();
	other_systems();
	reset_returns = 1;
	open_menu(10);
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	run(500);
	check(resets == 1, "one restart was asked");
	check(next_writes == 2 && next_size == 0U && next_attributes == 7U, "BootNext was written and then taken back");
	check(boot_menu.refused &&
	      strcmp(boot_menu.refusal, "The firmware did not do it. Use the power button.") == 0,
	      "the refusal is told");
	check(variable_writes == 0 && indication_writes == 0 && file_writes == 0, "nothing else was written");

	case_name = "the restart does not happen and BootNext stays";
	world_reset();
	other_systems();
	reset_returns = 1;
	next_clear_status = EFI_DEVICE_ERROR;
	open_menu(10);
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	run(500);
	check(resets == 1, "one restart was asked");
	check(next_writes == 2 && next_size == 0U, "one try to take BootNext back");
	check(boot_menu.refused &&
	      strcmp(boot_menu.refusal, "The firmware did not do it. Use the power button.") == 0,
	      "the refusal is told");
	check(variable_writes == 0 && indication_writes == 0 && file_writes == 0, "nothing else was written");

	case_name = "the list opened and left";
	world_reset();
	other_systems();
	open_menu(10);
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	KEY_ESC(70);
	KEY_ESC(80);
	KEY_ESC(90);
	KEY_ENTER(100);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
}

/* A configuration file of exactly the largest size, padded with offered options. */
static void
padded_configuration(char *text, size_t size, const char *kernel)
{
	size_t used;
	size_t line;

	used = (size_t)sprintf(text, "kernel=%s\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=800x600\n", kernel);
	while (used < size) {
		line = size - used;
		if (line > 300U)
			line = 300U;
		if (size - used - line != 0U && size - used - line < 20U)
			line -= 20U;
		memset(text + used, 'a', line);
		memcpy(text + used, "menu.option=x=", 14);
		text[used + line - 1U] = '\n';
		used += line;
	}
	text[size] = '\0';
}

static void
test_sizes(void)
{
	static char usual[ZBL_KERN_CONFIG_FILE_MAX + 101];
	static char before[ZBL_KERN_CONFIG_FILE_MAX + 101];

	case_name = "settings of the largest size";
	world_reset();
	padded_configuration(usual, ZBL_KERN_CONFIG_FILE_MAX, "vmunix");
	set_text("zedbsd.cfg", usual);
	open_menu(10);
	KEY_ENTER(20);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);

	case_name = "settings before of the largest size";
	world_reset();
	padded_configuration(before, ZBL_KERN_CONFIG_FILE_MAX, "vmunix-2");
	set_text("zedbsd.bak", before);
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	KEY_DOWN(90);
	KEY_DOWN(100);
	KEY_DOWN(110);
	KEY_DOWN(120);
	KEY_ENTER(130);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);

	case_name = "broken settings larger than that";
	world_reset();
	padded_configuration(usual, ZBL_KERN_CONFIG_FILE_MAX + 100U, "vmunix-2");
	set_text("zedbsd.cfg", usual);
	set_text("zedbsd.bak", USUAL);
	open_menu(10);
	KEY_ENTER(20);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
}

/* The partitions found, and their PARTUUID texts read back by the configuration's parser. */
static void
find_boot_partitions(void)
{
	static struct zbl_uefi_partition_path disk;
	enum zbl_uefi_device_path_result parsed;

	parsed = zbl_uefi_partition_path_parse((const EFI_DEVICE_PATH_PROTOCOL *)disks[DISK_ESP].path, DEVICE_PATH_BYTES, &disk);
	check(parsed == ZBL_UEFI_DEVICE_PATH_OK, "the boot partition's path parses");
	zbl_uefi_partitions_find(&boot_services, &disk, &root_work, &boot_partitions);
}

static void
check_partuuid(const char *text, const uint8_t *signature)
{
	static struct loader_context context;
	static struct discovered_volume discovered;
	static struct zbl_uefi_kern_config configuration;
	char file[128];
	unsigned hold;
	int length;
	EFI_STATUS status;

	context.system = &system_table;
	context.boot = &boot_services;
	context.quiet_console = 1;
	memset(&discovered, 0, sizeof(discovered));
	(void)strcpy(discovered.uuid, "1234-ABCD");
	length = sprintf(file, "kernel=vmunix\nrootpart=PARTUUID=%s\n", text);
	status = parse_configuration(&context, &discovered, ZBL_UEFI_CONFIG_FILE_ZEDBSD, (const uint8_t *)file, (UINTN)length, &configuration, &hold);
	check(status == EFI_SUCCESS, "the text is taken by the parser");
	check(memcmp(discovered.root_files.partuuid, signature, 16) == 0, "the text reads back to the same bytes");
}

static void
test_partitions(void)
{
	static uint8_t junk[1024 * 1024];
	static uint8_t signatures[FAKE_DISKS][16];
	unsigned index;
	static struct zbl_boot_list own_list;
	struct zbl_boot_list *list;
	int whole;

	list = &own_list;

	case_name = "no partition";
	world_reset();
	disks[1].present = 0;
	disks[2].present = 0;
	find_boot_partitions();
	check(boot_partitions.count == 0U && !boot_partitions.incomplete, "none is found");

	case_name = "one partition";
	world_reset();
	disks[2].present = 0;
	find_boot_partitions();
	check(boot_partitions.count == 1U && boot_partitions.table[0].number == 2U, "one is found");
	check(strcmp(boot_partitions.table[0].partuuid, TEXT_A) == 0, "its PARTUUID");
	check(boot_partitions.table[0].size == image_a_bytes, "its size");
	check_partuuid(boot_partitions.table[0].partuuid, uuid_a);

	case_name = "three partitions out of order";
	world_reset();
	set_disk(1, image_a, image_a_bytes, 0, 7, uuid_a, 1);
	set_disk(2, image_b, image_b_bytes, 0, 3, uuid_b, 1);
	set_disk(3, image_no_boot, image_no_boot_bytes, 0, 5, uuid_esp, 1);
	find_boot_partitions();
	check(boot_partitions.count == 3U, "three are found");
	check(boot_partitions.table[0].number == 3U && boot_partitions.table[1].number == 5U &&
	      boot_partitions.table[2].number == 7U, "in the order of their numbers");

	case_name = "others passed over";
	world_reset();
	set_disk(1, image_a, image_a_bytes, 1, 2, uuid_a, 1);
	set_disk(2, image_b, image_b_bytes, 0, 3, uuid_b, 0);
	set_disk(3, junk, sizeof(junk), 0, 4, uuid_esp, 1);
	find_boot_partitions();
	check(boot_partitions.count == 0U && !boot_partitions.incomplete,
	      "another disk, an MBR partition and another file system are not listed");

	case_name = "an unreadable partition";
	world_reset();
	disks[1].broken = 1;
	find_boot_partitions();
	check(boot_partitions.count == 1U && boot_partitions.table[0].number == 3U, "the other is found");
	check(boot_partitions.incomplete, "the list is not whole");

	case_name = "more partitions than are listed";
	world_reset();
	for (index = 1; index <= 129U; index++) {
		memcpy(signatures[index], uuid_a, 16);
		signatures[index][15] = (uint8_t)index;
		set_disk(index, image_a, image_a_bytes, 0, 130U - index + 1U, signatures[index], 1);
	}
	find_boot_partitions();
	check(boot_partitions.count == ZBL_MENU_PARTITION_MAX, "the most are listed");
	check(boot_partitions.table[0].number == 2U && boot_partitions.table[127].number == 129U,
	      "the smallest numbers are kept");
	check(boot_partitions.incomplete, "the list is not whole");

	case_name = "kernels of the partitions";
	world_reset();
	set_disk(3, image_no_boot, image_no_boot_bytes, 0, 4, uuid_esp, 1);
	find_boot_partitions();
	zbl_boot_list_init(list);
	whole = zbl_uefi_partitions_list(&boot_partitions, &root_work, list);
	check(whole, "a partition without /boot is no error");
	check(list->count == 3U, "two kernels of one and one of the other");

	case_name = "one partition unreadable";
	find_boot_partitions();
	disks[2].broken = 1;
	zbl_boot_list_init(list);
	whole = zbl_uefi_partitions_list(&boot_partitions, &root_work, list);
	check(!whole, "the list is not whole");
	check(list->count == 2U, "the other partition's kernels are listed");

	case_name = "the kind of disk";
	world_reset();
	check(strcmp(zbl_uefi_disk_name((const EFI_DEVICE_PATH_PROTOCOL *)disks[DISK_ESP].path, DEVICE_PATH_BYTES), "SATA disk") == 0, "SATA");
	disks[DISK_ESP].path[19] = 0x17;
	check(strcmp(zbl_uefi_disk_name((const EFI_DEVICE_PATH_PROTOCOL *)disks[DISK_ESP].path, DEVICE_PATH_BYTES), "NVMe disk") == 0, "NVMe");
	disks[DISK_ESP].path[19] = 5;
	check(strcmp(zbl_uefi_disk_name((const EFI_DEVICE_PATH_PROTOCOL *)disks[DISK_ESP].path, DEVICE_PATH_BYTES), "USB disk") == 0, "USB");
	disks[DISK_ESP].path[19] = 0x1a;
	check(strcmp(zbl_uefi_disk_name((const EFI_DEVICE_PATH_PROTOCOL *)disks[DISK_ESP].path, DEVICE_PATH_BYTES), "SD card") == 0, "SD");
	disks[DISK_ESP].path[19] = 0x1d;
	check(strcmp(zbl_uefi_disk_name((const EFI_DEVICE_PATH_PROTOCOL *)disks[DISK_ESP].path, DEVICE_PATH_BYTES), "eMMC") == 0, "eMMC");
	disks[DISK_ESP].path[19] = 0x0b;
	check(strcmp(zbl_uefi_disk_name((const EFI_DEVICE_PATH_PROTOCOL *)disks[DISK_ESP].path, DEVICE_PATH_BYTES), "Disk") == 0, "any other");
}

/* The list the menu shows: opened by looking at the kernels. */
static void
open_kernel_list(void)
{
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_ENTER(40);
	run(200);
}

static void
test_list(void)
{
	static uint8_t one = 1;
	char name[64];
	unsigned index;

	case_name = "a whole list";
	world_reset();
	set_disk(3, image_no_boot, image_no_boot_bytes, 0, 4, uuid_esp, 1);
	open_kernel_list();
	check(boot_menu.listed && !boot_menu.incomplete, "the list is whole");
	check(menu_storage->list.count == 7U, "three of the partitions and four of the volume");
	check_clean();

	case_name = "an unreadable EFI volume";
	world_reset();
	directory_fails = 1;
	open_kernel_list();
	check(boot_menu.listed && boot_menu.incomplete, "the list is not whole");
	check(menu_storage->list.count == 3U, "the partitions' kernels are listed");
	check_clean();

	case_name = "too many files";
	world_reset();
	for (index = 0; index < 1030U; index++) {
		(void)sprintf(name, "vmunix-%u", index);
		set_entry(name, &one, 1, 1);
	}
	open_kernel_list();
	check(boot_menu.listed && boot_menu.incomplete, "the list is not whole");
	check_clean();
}

/* What the failure screen of a case holds, and a start from it. */
#define TAIL_A "rootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=800x600\n"
#define ROOT_USUAL "kernel=rootpart:/boot/vmunix\n" TAIL_A
#define NOTHING_A "kernel=nothing\n" TAIL_A
#define NO_CONFIGURATION_TEXT "There is no zedbsd.cfg on the boot disk."

static void
remove_entry(const char *name)
{
	struct fake_entry *entry;

	entry = find_entry(name);
	if (entry != 0)
		entry->present = 0;
}

static void
set_unreadable(const char *name)
{
	struct fake_entry *entry;

	entry = find_entry(name);
	if (entry != 0)
		entry->unreadable = 1;
}

static int
records_held(const struct fake_record *records)
{
	unsigned index;
	int held;

	held = 0;
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (records[index].used)
			held++;
	}
	return held;
}

/* The rows of text views that are still held. */
static int
strips_held(void)
{
	unsigned index;
	int held;

	held = 0;
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (pool_records[index].used && (pool_records[index].amount == STRIP_BYTES_800 || pool_records[index].amount == STRIP_BYTES_1024))
			held++;
	}
	return held;
}

/* A run that stays on the failure screen with this reason and these settings tried. */
static void
check_failed(const char *reason, const char *tried)
{
	check(ran == RUN_GAVE_UP, "nothing starts");
	check(boot_menu.machine != 0 && boot_menu.screen == ZBL_MENU_FAILED, "the failure screen is up");
	check(strcmp(boot_menu.failure, reason) == 0, "its reason");
	if (strcmp(boot_menu.failure, reason) != 0)
		printf("  got \"%s\"\n", boot_menu.failure);
	if (tried == 0) {
		check(!boot_menu.tried_known, "no settings were tried");
	} else {
		check(boot_menu.tried_known && boot_menu.tried.size == strlen(tried) &&
		      memcmp(boot_menu.tried.text, tried, strlen(tried)) == 0, "the settings tried");
	}
	check(pictures_held() == 2, "the menu holds its pictures");
	check(records_held(page_records) == 3, "no page but the pictures and the menu's storage is held");
	check(records_held(pool_records) == 0, "no pool is held");
	check(open_files == 1, "only the volume's top is open");
	check(screen_checks > 0, "the screen was drawn");
	check_clean();
}

/* A case of one configuration that cannot be started. */
static void
failed_case(const char *name, const char *text, const char *reason, const char *tried)
{
	case_name = name;
	world_reset();
	if (text != 0)
		set_text("zedbsd.cfg", text);
	run(2000);
	check_failed(reason, tried);
}

static void
test_failure_reasons(void)
{
	static uint8_t junk[1024 * 1024];
	static uint8_t zeros[8192];
	static const char twice[] = "kernel=vmunix\nkernel=vmunix\n" TAIL_A;
	static const char fat_nothing[] = NOTHING_A;
	static const char root_nothing[] = "kernel=rootpart:/boot/nothing\n" TAIL_A;
	static const char junk_text[] = "kernel=junk\n" TAIL_A;
	static const char elsewhere[] = "kernel=rootpart:/boot/vmunix\nrootpart=PARTUUID=11111111-2222-3333-4444-555555555555\nmenu.wait=1\nvideo=800x600\n";
	static const char large_video[] = "kernel=vmunix\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=1600x900\n";

	case_name = "no zedbsd.cfg";
	world_reset();
	remove_entry("zedbsd.cfg");
	run(2000);
	check_failed(NO_CONFIGURATION_TEXT, 0);

	case_name = "no zedbsd.cfg, a broken backup";
	world_reset();
	remove_entry("zedbsd.cfg");
	set_text("zedbsd.bak", "junk line\n");
	run(2000);
	check_failed(NO_CONFIGURATION_TEXT, 0);

	/* A one-time configuration counts only beside zedbsd.cfg: nothing is read or deleted. */
	case_name = "no zedbsd.cfg, a one-time configuration";
	world_reset();
	remove_entry("zedbsd.cfg");
	set_text("zedonce.cfg", "kernel=vmunix\n" TAIL_A);
	run(2000);
	check_failed(NO_CONFIGURATION_TEXT, 0);
	check(find_entry("zedonce.cfg") != 0, "the one-time configuration is kept");

	failed_case("two kernel lines", twice, "zedbsd.cfg cannot be used: duplicate-kernel, line 2.", 0);
	failed_case("no kernel line", TAIL_A, "zedbsd.cfg cannot be used: missing-kernel.", 0);

	case_name = "an unreadable zedbsd.cfg";
	world_reset();
	set_unreadable("zedbsd.cfg");
	run(2000);
	check_failed("zedbsd.cfg cannot be read.", 0);

	failed_case("no FAT kernel", fat_nothing, "The kernel /nothing was not found on the EFI partition.", fat_nothing);
	failed_case("no root kernel", root_nothing, "The kernel /boot/nothing was not found on the zedBSD partition.", root_nothing);

	case_name = "not ELF";
	world_reset();
	set_entry("junk", zeros, sizeof(zeros), 1);
	set_text("zedbsd.cfg", junk_text);
	run(2000);
	check_failed("The kernel /junk cannot be used: Validate ELF64.", junk_text);

	case_name = "an unreadable kernel";
	world_reset();
	set_unreadable("vmunix");
	run(2000);
	check_failed("The kernel /vmunix cannot be used: Read ELF header.", USUAL);

	case_name = "no place for the kernel";
	world_reset();
	refuse_places = 1;
	run(2000);
	check_failed("The kernel /vmunix cannot be used: Place kernel.", USUAL);

	failed_case("no such partition", elsewhere, "The zedBSD partition cannot be used: root partition not found.", elsewhere);

	case_name = "two partitions of one PARTUUID";
	world_reset();
	set_disk(3, image_a, image_a_bytes, 0, 4, uuid_a, 1);
	set_text("zedbsd.cfg", ROOT_USUAL);
	run(2000);
	check_failed("The zedBSD partition cannot be used: duplicate PARTUUID.", ROOT_USUAL);

	case_name = "a partition that is not UFS";
	world_reset();
	set_disk(1, junk, sizeof(junk), 0, 2, uuid_a, 1);
	set_text("zedbsd.cfg", ROOT_USUAL);
	run(2000);
	check_failed("The zedBSD partition cannot be used: not UFS.", ROOT_USUAL);

	failed_case("no such video mode", large_video, "This screen has no mode of the size video= names.", large_video);
}

/* A logo that cannot be read is left out, not a failure. */
static void
test_missing_logo(void)
{
	static const char fat[] = "kernel=vmunix\n" TAIL_A "logo=nothing.ppm\n";
	static const char root[] = "kernel=vmunix\nrootpart=PARTUUID=11111111-2222-3333-4444-555555555555\nlogo=rootpart:/boot/logo.ppm\nmenu.wait=1\nvideo=800x600\n";

	case_name = "no logo file";
	world_reset();
	set_text("zedbsd.cfg", fat);
	run(5000);
	check_booted(1, "logo=nothing.ppm");
	check(pictures_allocated == 0, "the menu was not opened");

	case_name = "no partition for the logo";
	world_reset();
	set_text("zedbsd.cfg", root);
	run(5000);
	check_booted(1, "logo=");
	check(pictures_allocated == 0, "the menu was not opened");
}

static void
test_failure_starts(void)
{
	static const char root_nothing[] = "kernel=rootpart:/boot/nothing\n" TAIL_A;
	static const char root_old[] = "kernel=rootpart:/boot/vmunix.old\n" TAIL_A;
	static const char second[] = "kernel=vmunix-2\n" TAIL_A;
	static char parameters[sizeof(boot_parameters)];
	unsigned at;

	case_name = "the kernel before";
	world_reset();
	set_text("zedbsd.cfg", root_old);
	run(5000);
	check_booted(4, "rootpart=PARTUUID=" TEXT_A);
	memcpy(parameters, boot_parameters, sizeof(parameters));
	world_reset();
	set_text("zedbsd.cfg", root_nothing);
	KEY_ENTER(200);
	run(5000);
	check_booted(4, "rootpart=PARTUUID=" TEXT_A);
	check(strcmp(boot_parameters, parameters) == 0, "the parameters of what was tried");
	check_same_as_file();

	case_name = "the settings before, after a failure";
	world_reset();
	set_text("zedbsd.cfg", NOTHING_A);
	set_text("zedbsd.bak", second);
	KEY_DOWN(200);
	KEY_DOWN(210);
	KEY_ENTER(220);
	for (at = 230; at <= 260; at += 10)
		KEY_DOWN(at);
	KEY_ENTER(270);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);
	check_same_as_file();

	case_name = "recovery";
	world_reset();
	set_text("zedbsd.cfg", NOTHING_A);
	KEY_DOWN(200);
	KEY_DOWN(210);
	KEY_ENTER(220);
	KEY_ENTER(230);
	run(5000);
	check_booted(1, "init=/bin/sh");
	check(strstr(boot_parameters, "login=console") != 0, "the text login");
	check(strstr(boot_parameters, "rootfs.img") != 0, "the image is named");

	case_name = "choose, with no zedbsd.cfg";
	world_reset();
	remove_entry("zedbsd.cfg");
	KEY_ENTER(200);
	for (at = 210; at <= 240; at += 10)
		KEY_DOWN(at);
	KEY_ENTER(250);
	run(5000);
	check_booted(3, "rootpart=PARTUUID=" TEXT_A);
	check(pictures_allocated == 2, "the menu was opened once");
}

/* The menu keeps what was chosen across failures, and the same place takes the kernel again. */
static void
test_failures_again(void)
{
	static const char root_nothing[] = "kernel=rootpart:/boot/nothing\n" TAIL_A;
	unsigned round;
	unsigned at;

	case_name = "three failures, then a start";
	world_reset();
	kernel_read_failures = 3;
	for (round = 0; round < 3; round++) {
		KEY_DOWN(200 + round * 200);
		KEY_ENTER(210 + round * 200);
		for (at = 220; at <= 250; at += 10)
			KEY_DOWN(at + round * 200);
		KEY_ENTER(260 + round * 200);
	}
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(pictures_allocated == 6, "the menu was opened three times");
	check(kernel_read_failures == 0, "every read failed once");

	case_name = "the same failure twice, then the kernel before";
	world_reset();
	set_text("zedbsd.cfg", root_nothing);
	KEY_DOWN(200);
	KEY_ENTER(210);
	for (at = 220; at <= 250; at += 10)
		KEY_DOWN(at);
	KEY_ENTER(260);
	KEY_ENTER(460);
	run(5000);
	check_booted(4, "rootpart=PARTUUID=" TEXT_A);
	check(pictures_allocated == 4, "the menu was opened twice");
}

static void
test_failure_screen(void)
{
	static const char old_name[] = "The kernel /vmunix.old was not found on the EFI partition.";

	case_name = "nothing starts by itself";
	world_reset();
	set_text("zedbsd.cfg", NOTHING_A);
	run(30000);
	check_failed("The kernel /nothing was not found on the EFI partition.", NOTHING_A);
	check(stall_calls >= 30000U && resets == 0, "six hundred seconds passed");

	case_name = "leave to the command line";
	world_reset();
	set_text("zedbsd.cfg", NOTHING_A);
	KEY_ESC(200);
	KEY_ESC(210);
	run(2000);
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_CLI, "the command line is up");
	check(pictures_allocated == 4, "the menu was run again");

	case_name = "leave and fail again";
	world_reset();
	set_text("zedbsd.cfg", NOTHING_A);
	KEY_ESC(200);
	KEY_ESC(210);
	KEY_ESC(220);
	KEY_ENTER(230);
	run(2000);
	check_failed("The kernel /nothing was not found on the EFI partition.", NOTHING_A);
	check(pictures_allocated == 6, "the failure screen came back");

	case_name = "leave, then the usual start";
	world_reset();
	kernel_read_failures = 1;
	KEY_ESC(200);
	KEY_ESC(210);
	KEY_ESC(220);
	KEY_ENTER(230);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(pictures_allocated == 4, "the menu was run again once");

	case_name = "leave with no settings";
	world_reset();
	remove_entry("zedbsd.cfg");
	KEY_ESC(200);
	KEY_ESC(210);
	run(2000);
	check_failed(NO_CONFIGURATION_TEXT, 0);
	check(pictures_allocated == 4, "the failure screen came back");

	/* The menu's start takes no boot key: Alt, which failed the first start, does not reach it. */
	case_name = "a boot key, then the command line";
	world_reset();
	modifiers_held = EFI_LEFT_ALT_PRESSED;
	modifiers_until = 100;
	KEY_ESC(200);
	KEY_ESC(210);
	run(2000);
	check(boot_menu.screen == ZBL_MENU_CLI && strcmp(boot_menu.failure, old_name) == 0, "the command line after the failure");
	world_reset();
	modifiers_held = EFI_LEFT_ALT_PRESSED;
	modifiers_until = 100;
	KEY_ESC(200);
	KEY_ESC(210);
	KEY_ESC(220);
	KEY_ENTER(230);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
}

/* The usual settings boot the first FAT kernel and those of one start the second. */
#define ONCE_TEXT "kernel=vmunix-2\n" TAIL_A "panic.wait=7\n"

/* A world whose next start has settings of its own. */
static void
once_world(const char *name, const char *usual, const char *once)
{
	case_name = name;
	world_reset();
	if (usual == 0)
		remove_entry("zedbsd.cfg");
	else
		set_text("zedbsd.cfg", usual);
	set_text("zedonce.cfg", once);
}

/* The file of one start was used up, and the usual one is as it was. */
static void
check_once_taken(const char *usual)
{
	struct fake_entry *entry;

	check(find_entry("zedonce.cfg") == 0, "the settings of one start are used up");
	entry = find_entry("zedbsd.cfg");
	check(entry != 0 && entry->length == strlen(usual) && memcmp(entry->bytes, usual, entry->length) == 0,
	      "zedbsd.cfg is as it was");
}

/* The settings of one start are what an unchanged menu starts; the choices are made from the usual ones. */
static void
test_once(void)
{
	static const char twice[] = "kernel=vmunix\nkernel=vmunix\n" TAIL_A;
	static const char once_nothing[] = "kernel=nothing\n" TAIL_A "panic.wait=7\n";
	static const char notice[] = "zedonce.cfg is used this time. Start zedBSD uses it.";
	struct zbl_menu_page page;
	struct zbl_menu_row row;
	unsigned in_use;
	size_t index;

	once_world("settings of one start, no key", USUAL, ONCE_TEXT);
	run(5000);
	check_booted(2, "panic.wait=7");
	check_once_taken(USUAL);

	once_world("settings of one start, Start zedBSD", USUAL, ONCE_TEXT);
	open_menu(10);
	KEY_ENTER(20);
	run(5000);
	check_booted(2, "panic.wait=7");
	check_once_taken(USUAL);

	once_world("settings of one start, sixty seconds", USUAL, ONCE_TEXT);
	open_command_line(10);
	run(10000);
	check_booted(2, "panic.wait=7");
	check(stall_calls >= 3010U && stall_calls < 3100U, "sixty seconds passed on the command line");
	check_once_taken(USUAL);

	once_world("settings of one start, Esc and the menu again", USUAL, ONCE_TEXT);
	open_menu(10);
	KEY_ESC(20);
	KEY_ESC(30);
	KEY_ENTER(40);
	run(5000);
	check(pictures_allocated == 4, "the menu was run again for the command line");
	check_booted(2, "panic.wait=7");

	once_world("settings of one start, the notice", USUAL, ONCE_TEXT);
	open_menu(10);
	key(20, 'z', 0);
	run(500);
	check(ran == RUN_GAVE_UP, "the menu waits");
	zbl_menu_page(&boot_menu, &page);
	check(strcmp(page.warning, notice) == 0, "the menu says which settings start");

	/* What is chosen and shown is made from the usual settings. */
	once_world("settings of one start, Start once with nothing changed", USUAL, ONCE_TEXT);
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(strstr(boot_parameters, "panic.wait") == 0, "no line of the one start's");
	check(zbl_menu_result(&boot_menu)->size == strlen(USUAL) &&
	      memcmp(zbl_menu_result(&boot_menu)->text, USUAL, strlen(USUAL)) == 0, "the usual text byte for byte");

	once_world("settings of one start, the kernel in use", USUAL, ONCE_TEXT);
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_ENTER(40);
	run(500);
	check(boot_menu.screen == ZBL_MENU_KERNEL && boot_menu.listed, "the kernels are listed");
	zbl_menu_page(&boot_menu, &page);
	in_use = 0;
	for (index = 0; index < page.rows; index++) {
		zbl_menu_row(&boot_menu, index, &row);
		if (strncmp(row.detail, "in use", 6) != 0)
			continue;
		in_use++;
		check(strcmp(row.name, "vmunix") == 0, "the usual kernel is in use");
	}
	check(in_use == 1, "one kernel is in use");

	/* Settings of one start that cannot be used leave the usual ones, and no word on the menu. */
	once_world("broken settings of one start", USUAL, "kernel=vmunix-2\njunk line\n");
	open_menu(30);
	KEY_ENTER(60);
	run(5000);
	check(pictures_allocated == 2, "the menu was opened");
	check(boot_menu.machine->notice == 0, "no notice");
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check_once_taken(USUAL);

	/* A refused zedbsd.cfg keeps neither the row nor the countdown from the settings of one start. */
	once_world("a refused zedbsd.cfg, Start zedBSD", twice, ONCE_TEXT);
	open_menu(10);
	KEY_ENTER(20);
	run(5000);
	check_booted(2, "panic.wait=7");
	check_once_taken(twice);

	once_world("a refused zedbsd.cfg, sixty seconds", twice, ONCE_TEXT);
	open_command_line(10);
	run(10000);
	check_booted(2, "panic.wait=7");

	/* A start that fails tells what was tried, and is not tried again: Start zedBSD and leaving start the usual one. */
	once_world("settings of one start that fail", USUAL, once_nothing);
	key(300, 'z', 0);
	run(2000);
	check_failed("The kernel /nothing was not found on the EFI partition.", once_nothing);
	check_once_taken(USUAL);

	once_world("settings of one start that fail, Start zedBSD", USUAL, once_nothing);
	KEY_ESC(200);
	KEY_ESC(210);
	KEY_ESC(220);
	KEY_ENTER(230);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(strstr(boot_parameters, "panic.wait") == 0, "no line of the one start's");
	check(boot_menu.machine->notice == 0, "no notice after the failure");
	check(pictures_allocated == 4, "the menu was run again for the command line");

	once_world("settings of one start that fail, then boot typed", USUAL, once_nothing);
	KEY_ESC(200);
	KEY_ESC(210);
	key(220, 'b', 0);
	key(230, 'o', 0);
	key(240, 'o', 0);
	key(250, 't', 0);
	KEY_ENTER(260);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(strstr(boot_parameters, "panic.wait") == 0, "no line of the one start's");

	/* The menu opened before the failure gives way to a new one. */
	once_world("Start zedBSD that fails, then Start zedBSD", USUAL, once_nothing);
	open_menu(10);
	KEY_ENTER(20);
	KEY_ESC(200);
	KEY_ESC(210);
	KEY_ESC(220);
	KEY_ENTER(230);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(pictures_allocated == 6, "the menu was run three times");

	/* Another choice that fails leaves the settings of one start to be started. */
	once_world("another choice that fails, then Start zedBSD", USUAL, ONCE_TEXT);
	remove_entry("vmunix");
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	KEY_ESC(300);
	KEY_ESC(310);
	KEY_ESC(320);
	KEY_ENTER(330);
	run(5000);
	check_booted(2, "panic.wait=7");

	/* Without usual settings there is nothing left for Start zedBSD, and leaving comes back. */
	once_world("settings of one start that fail, a refused zedbsd.cfg", twice, once_nothing);
	KEY_ESC(200);
	KEY_ENTER(210);
	KEY_ESC(220);
	run(2000);
	check_failed("The kernel /nothing was not found on the EFI partition.", once_nothing);
	check(pictures_allocated == 4, "the failure screen came back");

	once_world("settings of one start that fail, Start once", USUAL, once_nothing);
	KEY_DOWN(200);
	KEY_ENTER(210);
	for (index = 220; index <= 250; index += 10)
		KEY_DOWN((unsigned)index);
	KEY_ENTER(260);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(strstr(boot_parameters, "panic.wait") == 0, "no line of the one start's");
}

/* Runs the machine again after its restart, as the firmware would, and it starts the usual settings. */
static void
check_restarted(void)
{
	check(ran == RUN_RESET && resets == 1 && reset_type == EfiResetCold, "the machine restarts once");
	check(find_entry("zedonce.cfg") == 0, "the settings of one start are used up");
	check_clean();
	pages_forget();
	memset(&root_partition, 0, sizeof(root_partition));
	memset(&boot_menu, 0, sizeof(boot_menu));
	open_files = 0;
	picture_budget = 1000;
	gop.Blt = fake_blt;
	gop_absent = 0;
	script_count = 0;
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(strstr(boot_parameters, "panic.wait") == 0, "no line of the one start's");
}

/* A failed start of settings of one start restarts an untouched machine, and only that. */
static void
test_once_restart(void)
{
	static const char once_nothing[] = "kernel=nothing\n" TAIL_A "panic.wait=7\n";
	static const char once_video[] = "kernel=vmunix\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=1600x900\n";
	static const char nothing_text[] = "The kernel /nothing was not found on the EFI partition.";
	unsigned way;
	unsigned at;

	once_world("an untouched failure restarts", USUAL, once_nothing);
	run(30000);
	check(stall_calls >= 3000U && stall_calls < 3200U, "sixty seconds passed");
	check(strcmp(reset_words, "Restarting...") == 0 && reset_words_shown, "the screen says so");
	check_restarted();

	once_world("an untouched video mode failure restarts", USUAL, once_video);
	run(30000);
	check_restarted();

	/* The key that opened the menu was before the failure: nobody may be there now. */
	once_world("Start zedBSD that fails restarts", USUAL, once_nothing);
	open_menu(10);
	KEY_ENTER(20);
	run(30000);
	check_restarted();

	once_world("a key ends the countdown", USUAL, once_nothing);
	key(3000, 'z', 0);
	run(30000);
	check_failed(nothing_text, once_nothing);
	check(resets == 0 && boot_menu.note[0] == '\0', "no restart, and no word of one");

	once_world("a chosen start that fails waits", USUAL, once_nothing);
	kernel_read_failures = 1;
	KEY_ESC(200);
	KEY_ESC(210);
	KEY_ESC(220);
	KEY_ENTER(230);
	run(30000);
	check_failed("The kernel /vmunix cannot be used: Read ELF segment.", USUAL);
	check(resets == 0, "no restart");

	once_world("a firmware that does not restart", USUAL, once_nothing);
	reset_returns = 1;
	run(30000);
	check(ran == RUN_GAVE_UP && resets == 1, "one try, then the menu waits");
	check(strcmp(boot_menu.refusal, "The firmware did not do it. Use the power button.") == 0, "the menu says so");

	/* Without a screen for the menu the words are on the console. */
	for (way = 0; way < 4; way++) {
		for (at = 0; at < 2; at++) {
			once_world(at == 0 ? "no menu: a restart" : "no menu: a firmware that does not restart", USUAL, once_nothing);
			reset_returns = (int)at;
			if (way == 0)
				picture_budget = 0;
			else if (way == 1)
				gop.Blt = 0;
			else if (way == 2)
				gop_absent = 1;
			else {
				/* A stop after the kernel was loaded. */
				set_text("zedonce.cfg", ONCE_TEXT);
				system_table.NumberOfTableEntries = 0;
			}
			run(30000);
			system_table.NumberOfTableEntries = 1;
			check(strstr(console_text, way == 3 ? "Locate ACPI RSDP: 0x" : "Open configured kernel: 0x") != 0, "the words of the stop");
			check(strstr(console_text, "loader: restarting with the usual settings in 60 seconds\r\n") != 0, "the words of the restart");
			check(stall_calls >= 60U && stall_calls < 200U, "sixty stalls of a second");
			if (at == 0)
				check_restarted();
			else
				check(ran == RUN_HALTED && resets == 1, "the machine stops when it cannot restart");
		}
	}
}

/* A machine that cannot show the menu stops with the words it stopped with before. */
static void
stopped_case(const char *name, int way, int what, const char *line)
{
	case_name = name;
	world_reset();
	if (way == 0)
		picture_budget = 0;
	else if (way == 1)
		gop.Blt = 0;
	else
		gop_absent = 1;
	if (what == 0)
		remove_entry("zedbsd.cfg");
	else if (what == 1)
		set_text("zedbsd.cfg", "kernel=vmunix\nkernel=vmunix\n" TAIL_A);
	else if (what == 2)
		set_text("zedbsd.cfg", NOTHING_A);
	else
		set_text("zedbsd.cfg", "kernel=vmunix\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=1600x900\n");
	run(5000);
	check(ran == RUN_HALTED && resets == 0, "the machine stops");
	check(strstr(console_text, line) != 0, "the words of the stop");
	if (strstr(console_text, line) == 0)
		printf("  got \"%s\"\n", console_text);
	check(pictures_held() == 0, "no picture is held");
	check_clean();
}

static void
test_no_menu(void)
{
	static const char *const lines[4] = {
		"Discover zedbsd.cfg: 0x800000000000000e\r\n",
		"Load zedbsd.cfg: 0x8000000000000001\r\n",
		"Open configured kernel: 0x800000000000000e\r\n",
		"Select configured video mode: 0x8000000000000003\r\n"
	};
	int way;
	int what;

	/* A screen without memory for the menu, and one the loader cannot draw on. */
	for (way = 0; way < 2; way++) {
		for (what = 0; what < 4; what++)
			stopped_case(way == 0 ? "no memory for the menu" : "a screen that takes no pictures", way, what, lines[what]);
	}

	/* A machine without a screen has no video mode to miss. */
	for (what = 0; what < 3; what++)
		stopped_case("no screen", 2, what, lines[what]);
}

/* The rows of the command line after a key at the first screen: the first screen's, an empty row and the prompt. */
#define ROW_PROMPT	9U
#define BOOT_LINE_A	"Boot device: disk0:1  File and args: /vmunix video=800x600"
#define BOOT_LINE_B	"Boot device: disk0:2  File and args: /boot/nothing video=800x600"

/* The command line from the first screen: its rows, the menu and back, and what it starts. */
static void
test_command_line(void)
{
	unsigned at;

	case_name = "a command, the menu and back";
	world_reset();
	open_command_line(10);
	at = type_line(20, "setenv kmsg console");
	KEY_ESC(at + 20);
	KEY_ESC(at + 30);
	run(200);
	check(ran == RUN_GAVE_UP && zbl_menu_console(&boot_menu), "the command line is up again");
	check(row_shows(ROW_BOOT, FIRST_LINE), "the first screen's rows stay");
	check(row_shows(ROW_BOOT + 1U, ""), "an empty row");
	check(!screen_has(screen, "starts in") && !screen_has(screen, "for the boot menu"), "nothing else is told");
	check(row_shows(ROW_PROMPT, "ok setenv kmsg console"), "the typed line stays");
	check(row_shows(ROW_PROMPT + 1U, "kmsg = console"), "its answer stays");
	check(row_at(screen, ROW_PROMPT + 2U, "ok ", 3, ZBL_TEXT_NO_MARK), "the prompt has the cursor");
	check(pictures_allocated == 4, "the menu was run again for the command line");
	check(storage_allocated == 1, "the storage was taken once");
	check_clean();

	case_name = "boot";
	world_reset();
	open_command_line(10);
	(void)type_line(20, "boot");
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(row_at(closed_screen, ROW_PROMPT, "ok boot", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "the typed boot was shown");
	check(row_at(closed_screen, ROW_PROMPT + 1U, BOOT_LINE_A, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "what starts was shown");
	check(screen_is_black(), "the screen is black after the command line");

	case_name = "setenv, then boot";
	world_reset();
	open_command_line(10);
	at = type_line(20, "setenv kmsg console");
	(void)type_line(at, "boot");
	run(5000);
	check_booted(1, "kmsg=console");
	check_same_as_file();

	case_name = "the kernel of another partition";
	world_reset();
	open_command_line(10);
	(void)type_line(20, "boot disk0:3 /boot/vmunix");
	run(5000);
	check_booted(5, "rootpart=PARTUUID=" TEXT_B);

	case_name = "a kernel that is not there";
	world_reset();
	open_command_line(10);
	(void)type_line(20, "boot /boot/nothing");
	(void)type_line(100, "printenv boot-file");
	run(300);
	check(ran == RUN_GAVE_UP && zbl_menu_console(&boot_menu), "back on the command line");
	check(boot_menu.screen == ZBL_MENU_CLI, "no failure screen");
	check(row_shows(ROW_PROMPT, "ok boot /boot/nothing"), "the typed line");
	check(row_shows(ROW_PROMPT + 1U, BOOT_LINE_B), "what was to start");
	check(row_shows(ROW_PROMPT + 2U, "The kernel /boot/nothing was not found on disk0:2."), "why");
	check(row_shows(ROW_PROMPT + 3U, ""), "an empty row");
	check(row_shows(ROW_PROMPT + 4U, "Can't open boot file"), "what could not be opened");
	check(row_shows(ROW_PROMPT + 5U, ""), "an empty row");
	check(row_shows(ROW_PROMPT + 6U, "ok printenv boot-file"), "the prompt goes on");
	check(row_shows(ROW_PROMPT + 7U, "boot-file = disk0:1,vmunix"), "the settings are as before");
	check(row_at(screen, ROW_PROMPT + 8U, "ok ", 3, ZBL_TEXT_NO_MARK), "the prompt again");
	check_clean();

	case_name = "a kernel that is not there, then boot";
	world_reset();
	open_command_line(10);
	(void)type_line(20, "boot /boot/nothing");
	(void)type_line(100, "boot");
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(strstr(boot_parameters, "nothing") == 0, "no setting of the failed boot");

	case_name = "a root partition that stops answering";
	world_reset();
	open_command_line(10);
	at = type_keys(20, "boot /boot/vmunix");
	KEY_ENTER(at);
	script[script_count - 1U].breaks = 1;
	run(300);
	check(ran == RUN_GAVE_UP && zbl_menu_console(&boot_menu), "back on the command line");
	check(screen_has(screen, "The zedBSD partition cannot be used: "), "why");
	check(screen_has(screen, "Can't open boot device"), "what could not be opened");
	check_clean();

	case_name = "a mode change, then a failed boot";
	world_reset();
	open_command_line(10);
	at = type_line(20, "setenv video 1024x768");
	(void)type_line(at, "boot /boot/nothing");
	run(300);
	check(mode_info.HorizontalResolution == 1024U, "the mode was changed");
	check(ran == RUN_GAVE_UP && zbl_menu_console(&boot_menu), "back on the command line");
	check(row_shows(ROW_BOOT, FIRST_LINE), "the first screen's rows again");
	check(row_shows(ROW_PROMPT, "The kernel /boot/nothing was not found on disk0:2."), "why, on the new screen");
	check(row_shows(ROW_PROMPT + 2U, "Can't open boot file"), "what could not be opened");
	check(row_at(screen, ROW_PROMPT + 4U, "ok ", 3, ZBL_TEXT_NO_MARK), "the prompt");
	check_clean();

	case_name = "reset-all";
	world_reset();
	open_command_line(10);
	(void)type_line(20, "reset-all");
	run(5000);
	check(ran == RUN_RESET && reset_type == EfiResetCold, "it restarts");
	check(reset_words_shown, "the screen is the command line's");
	check(row_shows(ROW_PROMPT + 1U, "Restarting..."), "the words came first");
	check_clean();

	case_name = "power-off";
	world_reset();
	open_command_line(10);
	(void)type_line(20, "power-off");
	run(5000);
	check(ran == RUN_RESET && reset_type == EfiResetShutdown, "it turns off");
	check(row_shows(ROW_PROMPT + 1U, "Turning off..."), "the words came first");
	check_clean();

	case_name = "a firmware that does not restart";
	world_reset();
	reset_returns = 1;
	open_command_line(10);
	(void)type_line(20, "reset-all");
	run(300);
	check(ran == RUN_GAVE_UP && resets == 1, "one try");
	check(row_shows(ROW_PROMPT + 1U, "Restarting..."), "the words came first");
	check(row_shows(ROW_PROMPT + 2U, "The firmware did not do it. Use the power button."), "the refusal");
	check(row_at(screen, ROW_PROMPT + 3U, "ok ", 3, ZBL_TEXT_NO_MARK), "the prompt");
	check_clean();

	case_name = "Escape stops a loop";
	world_reset();
	open_command_line(10);
	at = type_keys(20, "begin 0 until");
	KEY_ENTER(at);
	key_busy(at, 0, 0x17);
	run(200);
	check(ran == RUN_GAVE_UP && zbl_menu_console(&boot_menu), "still on the command line");
	check(row_shows(ROW_PROMPT, "ok begin 0 until"), "the typed line");
	check(row_shows(ROW_PROMPT + 1U, "Stopped."), "stopped");
	check(row_at(screen, ROW_PROMPT + 2U, "ok ", 3, ZBL_TEXT_NO_MARK), "the prompt");
	check_clean();

	case_name = "Control-U";
	world_reset();
	open_command_line(10);
	at = type_keys(20, "abc");
	key(at, 0x15, 0);
	run(100);
	check(row_at(screen, ROW_PROMPT, "ok ", 3, ZBL_TEXT_NO_MARK), "the line is cut");

	case_name = "Control-U and Control-Y";
	world_reset();
	open_command_line(10);
	at = type_keys(20, "abc");
	key(at, 0x15, 0);
	key(at + 1U, 0x19, 0);
	run(100);
	check(row_at(screen, ROW_PROMPT, "ok abc", 6, ZBL_TEXT_NO_MARK), "the line is put back");

	case_name = "Control-A";
	world_reset();
	open_command_line(10);
	at = type_keys(20, "abc");
	key(at, 0x01, 0);
	key(at + 1U, 'x', 0);
	run(100);
	check(row_at(screen, ROW_PROMPT, "ok xabc", 4, ZBL_TEXT_NO_MARK), "typed at the start");

	case_name = "Tab at the first screen";
	world_reset();
	key(10, '\t', 0);
	run(500);
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_CLI, "the command line is up");

	case_name = "Control-I at the first screen";
	world_reset();
	modifiers_held = EFI_LEFT_CONTROL_PRESSED;
	modifiers_until = 100;
	key(10, '\t', 0);
	run(500);
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_CLI, "the command line is up");

	case_name = "the menu's Command line, without a first screen";
	world_reset();
	set_text("zedbsd.cfg", "kernel=vmunix\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=0\nvideo=800x600\n");
	key_later(0, 0x03);
	(void)type_keys(5, "menu\r");
	KEY_DOWN(20);
	KEY_DOWN(30);
	KEY_DOWN(40);
	KEY_ENTER(50);
	run(200);
	check(ran == RUN_GAVE_UP && zbl_menu_console(&boot_menu), "the command line is up");
	check(row_shows(7U, "ok menu"), "the typed line stays under the banner's rows");
	check(row_at(screen, 8U, "ok ", 3, ZBL_TEXT_NO_MARK), "the prompt again");
	check_clean();
}

/* What the menu takes and when: nothing on a usual start, and what happens without it. */
static void
test_command_line_memory(void)
{
	static struct loader_context flusher;

	case_name = "a usual start of a FAT kernel takes what it took";
	world_reset();
	run(5000);
	check(ran == RUN_BOOTED, "started");
	check(page_calls == 3U && page_total == 550U, "the pages");
	check(pool_calls == 7U && pool_total == 162728U, "the pool");
	check(storage_allocated == 0 && menu_storage == 0, "no storage of the menu");

	case_name = "a usual start of a root kernel takes what it took";
	world_reset();
	set_text("zedbsd.cfg", "kernel=rootpart:/boot/vmunix\nrootpart=PARTUUID=" TEXT_A "\nvideo=800x600\n");
	run(5000);
	check(ran == RUN_BOOTED, "started");
	check(page_calls == 3U && page_total == 550U, "the pages");
	check(pool_calls == 9U && pool_total == 164904U, "the pool");
	check(storage_allocated == 0 && menu_storage == 0, "no storage of the menu");

	case_name = "no memory for the menu's storage";
	world_reset();
	storage_budget = 0;
	open_menu(10);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(pictures_allocated == 0, "no picture was taken");
	check(strstr(console_text, "loader: no memory for the menu") != 0, "the reason is on the screen");
	flusher.system = &system_table;
	flusher.boot = &boot_services;
	console_flush(&flusher);

	case_name = "no memory for the command line's rows";
	world_reset();
	strip_budget = 1;
	open_command_line(10);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(strips_held() == 0, "no row of a view is held");
	check(strstr(console_text, "loader: no memory for the menu") != 0, "the reason is on the screen");
	console_flush(&flusher);
	check(strstr(console_text, "loader: no memory for the menu") != 0, "the reason is told");
}

/* The CRC the GPT uses, worked out bit by bit. */
static uint32_t
gpt_crc(const uint8_t *bytes, size_t size)
{
	uint32_t crc;
	size_t at;
	int bit;

	crc = 0xffffffffU;
	for (at = 0; at < size; at++) {
		crc ^= bytes[at];
		for (bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
	}
	return ~crc;
}

/* The unique GUID of the second disk's partition and its text, written by hand. */
static const uint8_t uuid_c[16] = { 0xc3, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
#define TEXT_C "030201c3-0504-0706-0809-0a0b0c0d0e0f"

/* Writes the second disk's primary GPT: one zedBSD UFS partition labelled "stick". */
static void
gpt_write(void)
{
	static const uint8_t ufs_type[16] = { 0xb6, 0x7c, 0x6e, 0x51, 0xcf, 0x6e, 0xd6, 0x11, 0x8f, 0xf8, 0x00, 0x02, 0x2d, 0x09, 0x71, 0x2b };
	uint8_t *header;
	uint8_t *table;
	unsigned at;

	memset(disk1_blocks, 0, sizeof(disk1_blocks));
	table = disk1_blocks + 2U * 512U;
	memcpy(table, ufs_type, 16);
	memcpy(table + 16, uuid_c, 16);
	put_le(table + 32, 2048U, 8);
	put_le(table + 40, 2048U + 32767U, 8);
	for (at = 0; "stick"[at] != '\0'; at++)
		put_le(table + 56 + 2U * at, (uint8_t)"stick"[at], 2);

	header = disk1_blocks + 512U;
	memcpy(header, "EFI PART", 8);
	put_le(header + 8, 0x00010000U, 4);
	put_le(header + 12, 92U, 4);
	put_le(header + 24, 1U, 8);
	put_le(header + 32, sizeof(disk1_blocks) / 512U - 1U, 8);
	put_le(header + 40, 34U, 8);
	put_le(header + 48, sizeof(disk1_blocks) / 512U - 35U, 8);
	put_le(header + 72, 2U, 8);
	put_le(header + 80, 128U, 4);
	put_le(header + 84, 128U, 4);
	put_le(header + 88, gpt_crc(table, 128U * 128U), 4);
	put_le(header + 16, gpt_crc(header, 92U), 4);
}

/* Adds the block devices of the two whole disks and the second disk's partition. */
static void
two_disks(void)
{
	gpt_write();
	set_whole_disk(3, disk0_blocks, sizeof(disk0_blocks), 0);
	set_whole_disk(4, disk1_blocks, sizeof(disk1_blocks), 1);
	set_disk(5, image_b, image_b_bytes, 1, 1, uuid_c, 1);
}

/* Counts the command line's rows that hold the text. */
static unsigned
console_count(const char *text)
{
	struct zbl_text_layout layout;
	struct zbl_ok_view view;
	char row_text[ZBL_TEXT_COLUMNS + 1U];
	unsigned row;
	unsigned count;
	size_t length;

	zbl_text_layout_make(&layout, mode_info.HorizontalResolution, mode_info.VerticalResolution);
	count = 0;
	for (row = 0; row < layout.rows && row < ZBL_OK_ROWS_MAX; row++) {
		zbl_menu_console_row(&boot_menu, row, &view);
		length = view.length;
		if (length > ZBL_TEXT_COLUMNS)
			length = ZBL_TEXT_COLUMNS;
		memcpy(row_text, view.text, length);
		row_text[length] = '\0';
		if (strstr(row_text, text) != 0)
			count++;
	}
	return count;
}

/* Opens the command line from the first screen with two disks and types a line. */
static unsigned
disks_line(const char *line)
{
	world_reset();
	two_disks();
	open_command_line(10);
	return type_line(20, line);
}

/* The disks and partitions of the command line, the directories and a root on another disk. */
static void
test_disks(void)
{
	static char name[16];
	unsigned connects;
	unsigned files;
	unsigned at;
	int index;

	case_name = "partitions reads the disks";
	(void)disks_line("partitions");
	run(300);
	check(ran == RUN_GAVE_UP && zbl_menu_console(&boot_menu), "the command line is up");
	check(looking_seen, "the looking was told while the disks were read");
	check(console_count("disk0:2") == 1U, "the first disk's partitions");
	check(console_count("disk1:1") == 1U, "the second disk's partition");
	check(console_count("zedBSD UFS") == 1U, "the kind from the GPT");
	check(console_count("stick") == 1U, "the label from the GPT");
	check_clean();
	connects = controller_connects;
	files = (unsigned)open_files;

	case_name = "probe-scsi connects every controller again";
	(void)disks_line("probe-scsi");
	run(300);
	check(controller_connects == connects + 6U, "each handle was connected once more");
	check(console_count("  Unit ") == 2U, "the two disks by controller");
	check_clean();

	case_name = "show-devs and devalias only read";
	(void)disks_line("show-devs");
	run(300);
	check(controller_connects == connects, "show-devs connects nothing more");
	(void)disks_line("devalias");
	run(300);
	check(controller_connects == connects, "devalias connects nothing more");
	check(console_count("disk1") != 0U, "the short names are listed");
	check_clean();

	case_name = "a directory of the loader's volume stops at More";
	(void)disks_line("dir disk0:1");
	for (index = 0; index < 40; index++) {
		(void)snprintf(name, sizeof(name), "many-%02d", index);
		set_text(name, "x");
	}
	run(300);
	check(console_count("More [<space>,<cr>,q] ?") == 1U, "a page is full");
	check((unsigned)open_files == files + 1U, "the directory is open while it waits");
	check_clean();

	case_name = "q closes the directory";
	at = disks_line("dir disk0:1");
	for (index = 0; index < 40; index++) {
		(void)snprintf(name, sizeof(name), "many-%02d", index);
		set_text(name, "x");
	}
	key(at + 20U, 'q', 0);
	run(300);
	check(console_count("many-39") == 0U, "the listing stopped before its end");
	check((unsigned)open_files == files, "the directory was closed");
	check_clean();

	case_name = "two listings on one line";
	at = disks_line(": y dir disk0:1 ;");
	(void)type_line(at, "y y");
	run(400);
	check(console_count("zedbsd.cfg") == 2U, "each listing gave the names");
	check(console_count("No files.") == 0U, "no listing was empty");
	check((unsigned)open_files == files, "the directories were closed");
	check_clean();

	case_name = "a directory of the other disk's UFS";
	(void)disks_line("dir disk1:1,/boot");
	run(300);
	check(console_count("vmunix  ") != 0U, "the kernel is listed");
	check((unsigned)open_files == files, "no file of the loader's volume stays open");
	check_clean();

	case_name = "boot the system of the other disk";
	(void)disks_line("boot disk1:1");
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_C);
	check(screen_has(closed_screen, "Boot device: disk1:1  File and args: disk0:1,/vmunix video=800x600"), "the other disk was named");

	case_name = "a pulled disk";
	at = disks_line("partitions");
	key(at, 'd', 0);
	script[script_count - 1U].pulls = 4;
	at = type_line(at + 1U, "ir disk1:1");
	at = type_line(at, "partitions");
	(void)type_line(at, "partitions disk1");
	run(600);
	check(console_count("disk1:1 could not be read.") == 1U, "the read failed");
	check(console_count("disk1: no such device.") == 1U, "the table read again has no disk");
	check_clean();
}

static uint8_t *
read_image(const char *path, uint64_t *bytes)
{
	FILE *stream;
	uint8_t *image;
	long length;

	stream = fopen(path, "rb");
	if (stream == 0) {
		printf("FAIL: %s cannot be read\n", path);
		exit(1);
	}
	(void)fseek(stream, 0, SEEK_END);
	length = ftell(stream);
	(void)fseek(stream, 0, SEEK_SET);
	image = malloc((size_t)length);
	if (image == 0 || fread(image, 1, (size_t)length, stream) != (size_t)length) {
		printf("FAIL: %s is short\n", path);
		exit(1);
	}
	(void)fclose(stream);
	*bytes = (uint64_t)length;
	return image;
}

static void
install_firmware(void)
{
	static const uint8_t boot_sector[] = { 0xeb, 0x3c, 0x90 };
	struct sigaction action;

	/* A FAT16 boot sector of a volume of 32 MiB. */
	memcpy(esp_image, boot_sector, sizeof(boot_sector));
	put_le(esp_image + 11, 512, 2);
	esp_image[13] = 4;
	put_le(esp_image + 14, 1, 2);
	esp_image[16] = 2;
	put_le(esp_image + 17, 512, 2);
	esp_image[21] = 0xf8;
	put_le(esp_image + 22, 64, 2);
	put_le(esp_image + 32, ESP_SECTORS, 4);
	esp_image[38] = 0x29;
	put_le(esp_image + 39, 0x1234abcdU, 4);
	esp_image[510] = 0x55;
	esp_image[511] = 0xaa;

	boot_services.AllocatePages = fake_allocate_pages;
	boot_services.FreePages = fake_free_pages;
	boot_services.GetMemoryMap = fake_get_memory_map;
	boot_services.AllocatePool = fake_allocate_pool;
	boot_services.FreePool = fake_free_pool;
	boot_services.HandleProtocol = fake_handle_protocol;
	boot_services.LocateProtocol = fake_locate_protocol;
	boot_services.LocateHandleBuffer = fake_locate_handle_buffer;
	boot_services.ConnectController = fake_connect_controller;
	boot_services.ExitBootServices = fake_exit_boot_services;
	boot_services.Stall = fake_stall;
	boot_services.SetWatchdogTimer = fake_set_watchdog;
	runtime_services.GetVariable = fake_get_variable;
	runtime_services.SetVariable = fake_set_variable;
	runtime_services.ResetSystem = fake_reset_system;
	text_output.OutputString = fake_output_string;
	input_ex.ReadKeyStrokeEx = fake_read_key_ex;
	input_ex.SetState = fake_set_state;
	input_ex.Reset = fake_input_reset;
	system_table.ConOut = &text_output;
	system_table.ConsoleInHandle = &console_token;
	system_table.BootServices = &boot_services;
	system_table.RuntimeServices = &runtime_services;
	tables[0].VendorGuid = EFI_ACPI_20_TABLE_GUID;
	tables[0].VendorTable = rsdp;
	system_table.ConfigurationTable = tables;
	system_table.NumberOfTableEntries = 1;
	file_system.OpenVolume = fake_open_volume;
	loaded_image.DeviceHandle = &disks[DISK_ESP];
	loaded_image.ImageBase = loader_image;
	loaded_image.ImageSize = sizeof(loader_image);
	gop.QueryMode = fake_query_mode;
	gop.SetMode = fake_set_mode;
	gop.Blt = fake_blt;
	gop.Mode = &gop_mode;

	memset(&action, 0, sizeof(action));
	action.sa_sigaction = fault;
	action.sa_flags = SA_SIGINFO | SA_NODEFER;
	(void)sigaction(SIGSEGV, &action, 0);
}

/* The saving of the boot settings. */

/* The entries of this name, the case of letters aside. */
static unsigned
count_entries(const char *name)
{
	unsigned index;
	unsigned found;

	found = 0;
	for (index = 0; index < entry_count; index++) {
		if (entries[index].present && strcasecmp(entries[index].name, name) == 0)
			found++;
	}
	return found;
}

/* The usual configuration was not written. */
static void
check_usual_unchanged(void)
{
	const struct fake_entry *entry;

	entry = find_entry("zedbsd.cfg");
	check(entry != 0 && entry->length == strlen(USUAL) && memcmp(entry->bytes, USUAL, strlen(USUAL)) == 0,
	      "zedbsd.cfg is unchanged");
}

/* Nothing of a trial stays on the volume or in the variables. */
static void
check_nothing_saved(void)
{
	check(find_entry("zedtry.cfg") == 0, "no trial configuration stays");
	check(find_variable("ZedbsdBootTry") == 0, "no mark stays");
	check(file_writes == 0, "no other file was written");
	check(next_writes == 0, "BootNext was not written");
}

/* The kernel was read whole, then the trial written, the mark set, the volume flushed and closed. */
static void
check_order(void)
{
	const char *written;
	const char *marked;
	const char *flushed;
	const char *closed;
	int good;

	written = strchr(events, 't');
	good = written != 0 && written > events && written[-1] == 'k';
	check(good, "the kernel was read before the trial was written");
	marked = written != 0 ? strchr(written, 'v') : 0;
	flushed = marked != 0 ? strchr(marked, 'f') : 0;
	closed = flushed != 0 ? strchr(flushed, 'c') : 0;
	check(closed != 0, "then the mark was set, the volume flushed and closed");
	check(written != 0 && strchr(written, 'k') == 0, "no kernel was read after the trial");
	if (!good || closed == 0)
		printf("  steps \"%s\"\n", events);
}

/* The trial holds what the menu made and the mark names it. */
static void
check_saved(const char *line)
{
	const struct zbl_config *result;
	const struct fake_entry *entry;
	const struct boot_variable *mark;
	uint64_t marked;
	unsigned at;

	result = zbl_menu_result(&boot_menu);
	entry = find_entry("zedtry.cfg");
	check(result != 0, "the menu has its result");
	check(entry != 0, "the trial configuration is written");
	if (result == 0 || entry == 0)
		return;
	check(entry->length == result->size && memcmp(entry->bytes, result->text, result->size) == 0,
	      "the trial holds what the menu made");
	check(memmem(entry->bytes, (size_t)entry->length, line, strlen(line)) != 0, "the choice is in the trial");
	mark = find_variable("ZedbsdBootTry");
	check(mark != 0 && mark->size == 8U, "the mark is set");
	if (mark == 0 || mark->size != 8U)
		return;
	marked = 0;
	for (at = 0; at < 8U; at++)
		marked |= (uint64_t)mark->data[at] << (8U * at);
	check(marked == zbl_boot_hash(entry->bytes, (size_t)entry->length), "the mark names the trial");
	check(try_attributes == (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS),
	      "the mark is kept in memory only");
	check_usual_unchanged();
	check_order();
	check(file_writes == 0, "no other file was written");
	check(next_writes == 0, "BootNext was not written");
}

/* A kernel was started and the machine is left as a finished run leaves it. */
static void
check_started(unsigned seed)
{
	check(ran == RUN_BOOTED, "the kernel was started");
	check(boot_seed == seed, "the expected kernel was loaded");
	check(pictures_at_kernel == 0, "no picture was held while the kernel was loaded");
	check(pictures_at_exit == 0, "no picture was held at the end");
	check(open_files == 0, "no file was left open");
	check(bad_frees == 0, "nothing was freed twice");
	check(forbidden_calls == 0, "no block, file or device was written or reset");
}

/* The Save screen says why nothing was saved, and holds what it held before. */
static void
check_refused(const char *refusal)
{
	check(ran == RUN_GAVE_UP, "nothing starts");
	check(boot_menu.screen == ZBL_MENU_SAVE, "the Save screen is up");
	check(boot_menu.refused, "a refusal is shown");
	check(strcmp(boot_menu.refusal, refusal) == 0, "it says why");
	if (strcmp(boot_menu.refusal, refusal) != 0)
		printf("  got \"%s\"\n", boot_menu.refusal);
	check(pictures_held() == 2, "the menu holds its pictures");
	check(records_held(page_records) == 3, "no page but the pictures and the menu's storage is held");
	check(records_held(pool_records) == 0, "no pool is held");
	check(open_files == 1, "only the volume's top is open");
	check(bad_frees == 0, "nothing was freed twice");
	check_usual_unchanged();
	check_nothing_saved();
}

/* Opens the menu and goes to the Save screen with the choices as they are. */
static void
keys_to_save_screen(void)
{
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_DOWN(70);
	KEY_DOWN(80);
	KEY_ENTER(90);
}

static void
test_save(void)
{
	static char parameters[sizeof(boot_parameters)];
	unsigned seed;
	unsigned at;

	case_name = "save another kernel";
	world_reset();
	trial_writable = 1;
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_ENTER(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	KEY_DOWN(70);
	KEY_DOWN(80);
	KEY_DOWN(90);
	KEY_DOWN(100);
	KEY_DOWN(110);
	KEY_ENTER(120);
	KEY_ENTER(130);
	run(5000);
	check_started(2);
	check_saved("kernel=vmunix-2\n");

	/* A save starts what Start once starts. */
	case_name = "save starts what Start once starts";
	world_reset();
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_DOWN(40);
	KEY_DOWN(50);
	KEY_DOWN(60);
	KEY_DOWN(70);
	KEY_ENTER(80);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	memcpy(parameters, boot_parameters, sizeof(parameters));
	seed = boot_seed;
	world_reset();
	trial_writable = 1;
	keys_to_save_screen();
	KEY_ENTER(100);
	run(5000);
	check_started(seed);
	check(strcmp(boot_parameters, parameters) == 0, "the same parameters");
	check_saved("kernel=vmunix\n");

	case_name = "save from the command line";
	world_reset();
	trial_writable = 1;
	open_command_line(10);
	at = type_line(20, "setenv kmsg console");
	at = type_line(at, "save");
	KEY_ENTER(at + 10);
	run(5000);
	check_started(1);
	check(strstr(boot_parameters, "kmsg=console") != 0, "the parameters hold the choice");
	check_saved("kmsg=console\n");

	/* A volume of upper case names keeps one file of each name. */
	case_name = "save on upper case names";
	world_reset();
	trial_writable = 1;
	remove_entry("zedbsd.cfg");
	set_text("ZEDBSD.CFG", USUAL);
	set_text("ZEDTRY.CFG", "kernel=vmunix-2\n");
	keys_to_save_screen();
	KEY_ENTER(100);
	run(5000);
	check_started(1);
	check_saved("kernel=vmunix\n");
	check(count_entries("zedtry.cfg") == 1U, "one trial configuration");
	check(count_entries("zedbsd.cfg") == 1U, "one usual configuration");
}

/* A save one of whose steps fails, then what the Save screen can still do. */
static void
save_fault_cases(const char *name, int *fault, const char *refusal)
{
	static char failed_name[96];
	static char once_name[96];
	static char again_name[96];

	(void)snprintf(failed_name, sizeof(failed_name), "%s fails", name);
	case_name = failed_name;
	world_reset();
	trial_writable = 1;
	*fault = 1;
	keys_to_save_screen();
	KEY_ENTER(100);
	run(2000);
	check_refused(refusal);

	(void)snprintf(once_name, sizeof(once_name), "%s fails, then Start once", name);
	case_name = once_name;
	world_reset();
	trial_writable = 1;
	*fault = 1;
	keys_to_save_screen();
	KEY_ENTER(100);
	KEY_ESC(200);
	KEY_UP(210);
	KEY_ENTER(220);
	run(5000);
	check_started(1);
	check_usual_unchanged();
	check_nothing_saved();

	(void)snprintf(again_name, sizeof(again_name), "%s fails, then Save again", name);
	case_name = again_name;
	world_reset();
	trial_writable = 1;
	*fault = 1;
	keys_to_save_screen();
	KEY_ENTER(100);
	KEY_ENTER(200);
	run(5000);
	check_started(1);
	check(find_entry("zedtry.cfg") != 0, "saved the second time");
	check(find_variable("ZedbsdBootTry") != 0, "marked the second time");
	check_usual_unchanged();
}

static void
test_save_faults(void)
{
	unsigned at;

	save_fault_cases("the trial's write", &trial_write_failures, "zedtry.cfg could not be written. The usual settings are unchanged.");
	save_fault_cases("the mark", &try_set_failures, "The firmware did not take the mark of a trial. The usual settings are unchanged.");

	/* A kernel that is not read ends in the failed start's screen, and nothing is saved. */
	case_name = "save, the kernel not read";
	world_reset();
	trial_writable = 1;
	kernel_read_failures = 1;
	keys_to_save_screen();
	KEY_ENTER(100);
	run(2000);
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_FAILED, "the failure screen is up");
	check_usual_unchanged();
	check_nothing_saved();

	case_name = "save, a broken kernel";
	world_reset();
	trial_writable = 1;
	set_entry("vmunix-2", image_bytes_small, sizeof(image_bytes_small), 9);
	open_menu(10);
	KEY_DOWN(20);
	KEY_ENTER(30);
	KEY_ENTER(40);
	KEY_DOWN(50);
	KEY_ENTER(60);
	KEY_DOWN(70);
	KEY_DOWN(80);
	KEY_DOWN(90);
	KEY_DOWN(100);
	KEY_DOWN(110);
	KEY_ENTER(120);
	KEY_ENTER(130);
	run(2000);
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_FAILED, "the failure screen is up");
	check_usual_unchanged();
	check_nothing_saved();

	/*
	 * A save that fails in a menu opened from a failed start's screen leaves
	 * as that screen's menu does: back to the screen, with nothing started.
	 */
	case_name = "save from a failed start fails, then leave";
	world_reset();
	trial_writable = 1;
	trial_write_failures = 1;
	remove_entry("zedbsd.cfg");
	KEY_ENTER(200);
	for (at = 210; at <= 250; at += 10)
		KEY_DOWN(at);
	KEY_ENTER(260);
	KEY_ENTER(270);
	KEY_ESC(300);
	KEY_ESC(310);
	KEY_ESC(320);
	KEY_ESC(330);
	run(2000);
	check(trial_write_failures == 0, "the save was tried");
	check(ran == RUN_GAVE_UP && boot_menu.screen == ZBL_MENU_FAILED, "the failure screen came back");
	check(strcmp(boot_menu.failure, NO_CONFIGURATION_TEXT) == 0, "with its reason");
	check_nothing_saved();

	/* A save that is refused reads no kernel. */
	case_name = "save, the backup unreadable";
	world_reset();
	trial_writable = 1;
	set_text("zedbsd.bak", USUAL);
	set_unreadable("zedbsd.bak");
	keys_to_save_screen();
	KEY_ENTER(100);
	run(2000);
	check_refused("zedbsd.bak cannot be read, so nothing can be saved.");
	check(strchr(events, 'k') == 0, "no kernel was read");
}

/* The settings of a copy: the FAT volume's second kernel on partition A, told apart from the usual ones. */
#define COPY_A "kernel=vmunix-2\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=800x600\n"
#define COPY_B "kernel=vmunix-2\nrootpart=PARTUUID=" TEXT_B "\nmenu.wait=1\nvideo=800x600\n"
#define COPY_UPPER "kernel=vmunix-2\nrootpart=PARTUUID=030201A1-0504-0706-0809-0A0B0C0D0E0F\nmenu.wait=1\nvideo=800x600\n"
#define COPY_ROOT "kernel=rootpart:/boot/vmunix\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=800x600\n"
#define COPY_NEWER "kernel=vmunix\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=800x600\n"

/* What the file or files on the partition of one image are. */
enum copy_kind {
	COPY_FILE,
	COPY_NEW_ONLY,
	COPY_SYMLINK,
	COPY_DIRECTORY,
	COPY_PADDED,
	COPY_LONG
};

/* One image of a root partition: its /boot/zedbsd.cfg, and a second file beside it when newer is set. */
struct copy_image {
	const char *name;
	enum copy_kind kind;
	const char *text;
	const char *newer;
	uint8_t *bytes;
	uint64_t length;
};

static struct copy_image copy_images[] = {
	{ "a", COPY_FILE, COPY_A, 0, 0, 0 },
	{ "a-root", COPY_FILE, COPY_ROOT, 0, 0, 0 },
	{ "a-upper", COPY_FILE, COPY_UPPER, 0, 0, 0 },
	{ "b", COPY_FILE, COPY_B, 0, 0, 0 },
	{ "no-rootpart", COPY_FILE, "kernel=vmunix-2\nmenu.wait=1\nvideo=800x600\n", 0, 0, 0 },
	{ "menu-rootpart", COPY_FILE, "kernel=vmunix-2\nmenu.rootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=800x600\n", 0, 0, 0 },
	/* The shapes a write cut short may leave. */
	{ "zeros", COPY_FILE, "", 0, 0, 0 },
	{ "cut", COPY_FILE, "kernel=vmunix-2\nrootpart=PARTUUID=030201a1-05", 0, 0, 0 },
	{ "cut-kernel", COPY_FILE, "kern", 0, 0, 0 },
	{ "padded", COPY_PADDED, COPY_A, 0, 0, 0 },
	{ "long", COPY_LONG, COPY_A, 0, 0, 0 },
	{ "empty", COPY_FILE, "", 0, 0, 0 },
	{ "older", COPY_FILE, COPY_A, COPY_NEWER, 0, 0 },
	{ "new-only", COPY_NEW_ONLY, COPY_A, 0, 0, 0 },
	{ "symlink", COPY_SYMLINK, COPY_A, 0, 0, 0 },
	{ "directory", COPY_DIRECTORY, COPY_A, 0, 0, 0 }
};

#define COPY_IMAGES (sizeof(copy_images) / sizeof(copy_images[0]))

/* The 64 bytes of zeros a file of nothing written holds. */
#define COPY_ZEROS 64U

static struct copy_image *
copy_image(const char *name)
{
	size_t index;

	for (index = 0; index < COPY_IMAGES; index++) {
		if (strcmp(copy_images[index].name, name) == 0)
			return &copy_images[index];
	}
	printf("FAIL: no image %s\n", name);
	exit(1);
}

static void
write_file(const char *path, const void *bytes, size_t size)
{
	FILE *stream;

	stream = fopen(path, "wb");
	if (stream == 0 || fwrite(bytes, 1, size, stream) != size || fclose(stream) != 0) {
		printf("FAIL: cannot write %s\n", path);
		exit(1);
	}
}

/* Makes the tree of one image's files under directory/name. */
static void
write_copy_tree(const char *directory, const struct copy_image *image)
{
	static uint8_t file[KERNEL_FILE_BYTES];
	static char text[8192];
	char path[1024];
	size_t size;

	(void)snprintf(path, sizeof(path), "%s/%s", directory, image->name);
	(void)mkdir(path, 0755);
	(void)snprintf(path, sizeof(path), "%s/%s/boot", directory, image->name);
	(void)mkdir(path, 0755);
	write_kernel_bytes(file, 3);
	(void)snprintf(path, sizeof(path), "%s/%s/boot/vmunix", directory, image->name);
	write_file(path, file, sizeof(file));

	/* The bytes of the copy. */
	size = strlen(image->text);
	memcpy(text, image->text, size);
	if (strcmp(image->name, "zeros") == 0) {
		size = COPY_ZEROS;
		memset(text, 0, size);
	}
	if (image->kind == COPY_PADDED) {
		memset(text + size, 0, 16);
		size += 16;
	}
	if (image->kind == COPY_LONG) {
		while (size <= ZBL_KERN_CONFIG_FILE_MAX) {
			memcpy(text + size, "menu.option=x=1\n", 16);
			size += 16;
		}
	}

	(void)snprintf(path, sizeof(path), "%s/%s/boot/zedbsd.cfg", directory, image->name);
	if (image->kind == COPY_NEW_ONLY || image->kind == COPY_SYMLINK) {
		(void)snprintf(path, sizeof(path), "%s/%s/boot/zedbsd.cfg.new", directory, image->name);
		write_file(path, text, size);
		if (image->kind == COPY_SYMLINK) {
			(void)snprintf(path, sizeof(path), "%s/%s/boot/zedbsd.cfg", directory, image->name);
			if (symlink("zedbsd.cfg.new", path) != 0) {
				printf("FAIL: cannot link %s\n", path);
				exit(1);
			}
		}
		return;
	}
	if (image->kind == COPY_DIRECTORY) {
		(void)mkdir(path, 0755);
		return;
	}
	write_file(path, text, size);
	if (image->newer != 0) {
		(void)snprintf(path, sizeof(path), "%s/%s/boot/zedbsd.cfg.new", directory, image->name);
		write_file(path, image->newer, strlen(image->newer));
	}
}

/* The two root partitions of the disk hold these images; 0 leaves the plain image. */
static void
copy_disks(const char *first, const char *second)
{
	const struct copy_image *image;

	if (first != 0) {
		image = copy_image(first);
		set_disk(1, image->bytes, image->length, 0, 2, uuid_a, 1);
	}
	if (second != 0) {
		image = copy_image(second);
		set_disk(2, image->bytes, image->length, 0, 3, uuid_b, 1);
	}
}

/* A world whose FAT volume has no settings that can be used. */
static void
copy_world(const char *name, const char *first, const char *second)
{
	case_name = name;
	world_reset();
	remove_entry("zedbsd.cfg");
	copy_disks(first, second);
}

/* A disk on which no single copy counts stops as a volume without settings does. */
static void
copy_refused(const char *name, const char *first, const char *second)
{
	copy_world(name, first, second);
	run(2000);
	check_failed(NO_CONFIGURATION_TEXT, 0);
	check(copy_searches == 1U, "the disk was searched once");
}

/* The copy on the root partition: when it is read, which one counts and what it starts. */
static void
test_root_copy(void)
{
	static const char notice[] = "zedbsd.cfg cannot be used. Its copy on the zedBSD partition is used.";
	static const char once_nothing[] = "kernel=rootpart:/boot/nothing\n" TAIL_A "panic.wait=7\n";
	static const char *const refused[] = {
		"no-rootpart", "menu-rootpart", "zeros", "cut", "cut-kernel", "padded",
		"long", "empty", "new-only", "symlink", "directory"
	};
	const struct fake_entry *entry;
	const struct boot_variable *mark;
	struct zbl_menu_page page;
	uint64_t marked;
	size_t index;
	unsigned at;
	int usual_pools;

	case_name = "a good usual file, copies on the partitions";
	world_reset();
	copy_disks("a", "b");
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(copy_searches == 0U && root_reads == 0U, "no partition was read");
	usual_pools = records_held(pool_records);

	case_name = "a good backup, copies on the partitions";
	world_reset();
	remove_entry("zedbsd.cfg");
	set_text("zedbsd.bak", USUAL);
	copy_disks("a", "b");
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(copy_searches == 0U && root_reads == 0U, "no partition was read");

	copy_world("no file, one copy, the first screen", "a", 0);
	run(10);
	check(ran == RUN_GAVE_UP, "the wait is running");
	check(row_shows(ROW_BOOT, "zedbsd.cfg cannot be used. Its copy on the zedBSD partition is"), "the notice");
	check(row_shows(ROW_BOOT + 1U, "used."), "the notice's end");
	check(row_at(screen, ROW_BOOT + 3U, "Boot device: disk0:1  File and args: /vmunix-2 video=800x600", 60, ZBL_TEXT_NO_MARK),
	      "what is started, the cursor after it");

	copy_world("no file, one copy", "a", 0);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);
	check(stall_calls == 500U, "the notice is shown for ten seconds");
	check(copy_searches == 1U, "the disk was searched once");
	check(records_held(pool_records) == usual_pools, "no more pool is held than a usual start holds");

	case_name = "a broken usual file and a broken backup";
	world_reset();
	set_text("zedbsd.cfg", "junk line\n");
	set_text("zedbsd.bak", "junk line\n");
	copy_disks("a", 0);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);

	case_name = "an unreadable usual file";
	world_reset();
	set_unreadable("zedbsd.cfg");
	copy_disks("a", 0);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);

	copy_world("a kernel on the root", "a-root", 0);
	run(5000);
	check_booted(3, "rootpart=PARTUUID=" TEXT_A);

	copy_world("a PARTUUID in capitals", "a-upper", 0);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=030201A1-0504-0706-0809-0A0B0C0D0E0F");

	/* The one whole copy that names its partition is taken past a broken one. */
	copy_world("a broken copy and a good one", "zeros", "b");
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_B);

	/* The name still holds the copy before, the newer file has not taken it. */
	copy_world("the copy before the rename", "older", 0);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);

	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++)
		copy_refused(refused[index], refused[index], 0);

	copy_refused("a copy naming another partition", "b", 0);
	copy_refused("two copies naming themselves", "a", "b");

	copy_world("two partitions of one PARTUUID", "a", 0);
	set_disk(3, copy_image("a")->bytes, copy_image("a")->length, 0, 4, uuid_a, 1);
	run(2000);
	check_failed(NO_CONFIGURATION_TEXT, 0);

	copy_world("a partition that cannot be read", "a", 0);
	disks[2].broken = 1;
	run(2000);
	check_failed(NO_CONFIGURATION_TEXT, 0);

	/* The menu says why, and Start zedBSD starts the copy. */
	copy_world("the menu says the copy is used", "a", 0);
	open_menu(10);
	key(20, 'z', 0);
	run(500);
	check(ran == RUN_GAVE_UP, "the menu waits");
	zbl_menu_page(&boot_menu, &page);
	check(page.warning != 0 && strcmp(page.warning, notice) == 0, "the menu says the copy is used");

	copy_world("Start zedBSD starts the copy", "a", 0);
	open_menu(10);
	KEY_ENTER(20);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);
	check(copy_searches == 1U, "the disk was searched once");

	/* Saving from the copy writes the trial the confirming program makes zedbsd.cfg. */
	copy_world("save from the copy", "a", 0);
	trial_writable = 1;
	keys_to_save_screen();
	KEY_ENTER(100);
	run(5000);
	check_started(2);
	entry = find_entry("zedtry.cfg");
	check(entry != 0 && entry->length == strlen(COPY_A) && memcmp(entry->bytes, COPY_A, strlen(COPY_A)) == 0,
	      "the trial holds the copy's text");
	mark = find_variable("ZedbsdBootTry");
	check(mark != 0 && mark->size == 8U, "the mark is set");
	if (mark != 0 && mark->size == 8U && entry != 0) {
		marked = 0;
		for (at = 0; at < 8U; at++)
			marked |= (uint64_t)mark->data[at] << (8U * at);
		check(marked == zbl_boot_hash(entry->bytes, (size_t)entry->length), "the mark names the trial");
	}
	check(find_entry("zedbsd.cfg") == 0, "the loader writes no usual file");
	check(file_writes == 0, "no other file was written");

	/* A one-time configuration that fails leaves the root open, and the copy is then searched for. */
	case_name = "a one-time configuration fails, then the copy";
	once_world("a one-time configuration fails, then the copy", "junk line\n", once_nothing);
	copy_disks("a", 0);
	KEY_ESC(200);
	KEY_ESC(210);
	KEY_ESC(220);
	KEY_ENTER(230);
	run(5000);
	check_booted(2, "rootpart=PARTUUID=" TEXT_A);
	check(copy_searches == 1U, "the disk was searched once");
}

/* The settings of a boot that shows the kernel's messages on a screen of 80 columns. */
#define RECORD_TEXT	"kernel=vmunix\nrootpart=PARTUUID=" TEXT_A "\nmenu.wait=1\nvideo=1024x768\n"

/* Reports whether a row of the record starts with the text. */
static int
record_row_starts(unsigned row, const char *text)
{
	return memcmp(kernel_record.text[row], text, strlen(text)) == 0;
}

/* Reports whether the kernel was given no record. */
static int
record_absent(void)
{
	static const struct zbl6_text_screen none;

	return memcmp(&kernel_record, &none, sizeof(none)) == 0;
}

/* Reports whether the screen given to the kernel was black. */
static int
kernel_screen_black(void)
{
	size_t index;

	for (index = 0; index < (size_t)mode_info.HorizontalResolution * mode_info.VerticalResolution; index++) {
		if (kernel_screen[index] != 0)
			return 0;
	}
	return 1;
}

/* The loader's text screen reaches the kernel through the whole of efi_main(). */
static void
test_kernel_record(void)
{
	case_name = "record, first screen";
	world_reset();
	set_text("zedbsd.cfg", RECORD_TEXT);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(kernel_record_taken, "the HAL takes the record");
	check(!kernel_screen_black(), "the text stays on the screen");
	check(kernel_record.rows == 34U && kernel_record.width == 1024U, "the screen of the mode");
	check(record_row_starts(ROW_BOOT, "Boot device: disk0:1  File and args:  "), "what is started");
	check(record_row_starts(ROW_BOOT + 1U, "Evaluating: boot  ") && kernel_record.cursor_row == ROW_BOOT + 2U &&
	      kernel_record.cursor_column == 0U, "the cursor under the line of the start");

	case_name = "record, command line";
	world_reset();
	set_text("zedbsd.cfg", RECORD_TEXT);
	open_command_line(10);
	(void)type_line(20, "boot");
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(kernel_record_taken, "the HAL takes the record");
	check(record_row_starts(ROW_PROMPT, "ok boot"), "the typed boot");
	check(row_at(kernel_screen, ROW_PROMPT, "ok boot", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "it stays on the screen");

	case_name = "no record from the menu's picture";
	world_reset();
	set_text("zedbsd.cfg", RECORD_TEXT);
	open_menu(10);
	KEY_DOWN(20);
	KEY_UP(30);
	KEY_ENTER(40);
	run(5000);
	check_booted(1, "rootpart=PARTUUID=" TEXT_A);
	check(record_absent() && kernel_screen_black(), "the screen is black");

	case_name = "no record on a quiet boot";
	world_reset();
	set_text("zedbsd.cfg", RECORD_TEXT "kmsg=quiet\n");
	run(5000);
	check_booted(1, "kmsg=quiet");
	check(record_absent() && kernel_screen_black(), "the screen is black");

	case_name = "no record on 800x600";
	world_reset();
	run(5000);
	check_booted(1, "video=800x600");
	check(record_absent() && kernel_screen_black(), "the screen is black");
}

int
main(int argc, char **argv)
{
	static uint8_t file[KERNEL_FILE_BYTES];
	char path[1024];
	size_t index;
	FILE *stream;

	if (argc == 4 && strcmp(argv[1], "--write-kernel") == 0) {
		write_kernel_bytes(file, (uint8_t)atoi(argv[3]));
		stream = fopen(argv[2], "wb");
		if (stream == 0 || fwrite(file, 1, sizeof(file), stream) != sizeof(file))
			return 1;
		return fclose(stream) != 0;
	}
	if (argc == 3 && strcmp(argv[1], "--write-copies") == 0) {
		for (index = 0; index < COPY_IMAGES; index++)
			write_copy_tree(argv[2], &copy_images[index]);
		return 0;
	}
	if (argc != 5) {
		printf("usage: %s ROOT-A.img ROOT-B.img NO-BOOT.img DIRECTORY\n", argv[0]);
		return 2;
	}
	(void)setvbuf(stdout, 0, _IONBF, 0);
	image_a = read_image(argv[1], &image_a_bytes);
	image_b = read_image(argv[2], &image_b_bytes);
	image_no_boot = read_image(argv[3], &image_no_boot_bytes);
	for (index = 0; index < COPY_IMAGES; index++) {
		(void)snprintf(path, sizeof(path), "%s/%s.img", argv[4], copy_images[index].name);
		copy_images[index].bytes = read_image(path, &copy_images[index].length);
	}
	write_kernel_bytes(kernels[0], 1);
	write_kernel_bytes(kernels[1], 2);
	install_firmware();

	test_usual();
	test_choices();
	test_time();
	test_leave();
	test_first_screen();
	test_typed_ahead();
	test_firmware_logo();
	test_pictures();
	test_refusals();
	test_other_systems();
	test_sizes();
	test_partitions();
	test_list();
	test_failure_reasons();
	test_missing_logo();
	test_failure_starts();
	test_failures_again();
	test_failure_screen();
	test_once();
	test_once_restart();
	test_no_menu();
	test_command_line();
	test_command_line_memory();
	test_disks();
	test_save();
	test_save_faults();
	test_root_copy();
	test_kernel_record();

	printf("%u checks, %u failed\n", checks_made, checks_failed);
	if (checks_failed != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
