/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the UEFI loader's choice of the configuration to boot.
 *
 * It builds bootloader/uefi/bootx64.c into the program and gives it a fake
 * firmware: two FAT volumes on the boot disk and one on another disk, each
 * with the configuration files the case puts on it.  Every open file, write,
 * deletion, wait and variable call is counted.
 *
 * The expected choices, console lines and statuses are written by hand.
 */

#define _GNU_SOURCE

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define efi_main loader_efi_main
#include "bootloader/uefi/bootx64.c"
#undef efi_main

#include "bootloader/uefi/boot-settings.h"

/* The transition code the loader copies, which this test never runs. */
unsigned char zbl_transition_start[4];
unsigned char zbl_transition_quiet[4];
unsigned char zbl_transition_end[4];

/* The volumes the fake firmware shows, and the files each may hold. */
#define VOLUME_OWN		0U
#define VOLUME_OTHER		1U
#define VOLUME_FOREIGN		2U
#define VOLUME_COUNT		3U

#define FILE_USUAL		0
#define FILE_BACKUP		1
#define FILE_TRIAL		2
#define FILE_MARK		3
#define FILE_ONCE		4
#define FILE_COUNT		5

/* The bytes one file of a volume may hold. */
#define CONTENT_BYTES		8192U

/* The bytes of one made device path: four nodes and the end. */
#define DEVICE_PATH_BYTES	128U

/* The sectors of the FAT16 volume each boot sector describes. */
#define VOLUME_SECTORS		32768U

/* The console text one case may print. */
#define CONSOLE_BYTES		16384U

/* The mark that names the trial's text, and one that names another. */
#define MARK_OF_TRIAL		"<mark of the trial>"
#define MARK_OF_OTHER		"<mark of another>"

/* The configurations the cases put on a volume. */
#define USUAL_TEXT		"kernel=vmunix\ninit=/usual\n"
#define BACKUP_TEXT		"kernel=vmunix\ninit=/backup\n"
#define TRIAL_TEXT		"kernel=vmunix\ninit=/trial\n"
#define ONCE_TEXT		"kernel=vmunix\ninit=/once\n"
#define BROKEN_TEXT		"kernel=vmunix\nbroken\n"

/* The uuid of the loader's own volume, from the serial in its boot sector. */
#define OWN_UUID		"1234-ABCD"
#define OTHER_UUID		"5678-9ABC"

/* What one file of a volume is. */
struct fake_content {
	uint8_t bytes[CONTENT_BYTES];
	size_t length;
	int present;
	int unreadable;
	int delete_fails;
};

/* One volume, with the partition path the firmware names it by. */
struct fake_volume {
	EFI_BLOCK_IO_PROTOCOL block;
	EFI_BLOCK_IO_MEDIA media;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL filesystem;
	uint8_t device_path[DEVICE_PATH_BYTES];
	uint32_t serial;
	int present;
	struct fake_content files[FILE_COUNT];
};

/* One open file, or a volume's root (index -1). */
struct fake_file {
	EFI_FILE_PROTOCOL protocol;
	struct fake_volume *volume;
	int index;
	UINT64 position;
};

/* The names of the files, in the order of the FILE_ numbers. */
static const char *const file_names[FILE_COUNT] = {
	"zedbsd.cfg", "zedbsd.bak", "zedtry.cfg", "zedtry.ok", "zedonce.cfg"
};

/* The volumes. */
static struct fake_volume volumes[VOLUME_COUNT];

/* What the fake firmware counted. */
static int open_files;
static unsigned read_count;
static unsigned failing_read;
static int failed_read_file;
static unsigned write_count;
static unsigned write_opens;
static unsigned deletes[FILE_COUNT];
static unsigned stall_calls;
static unsigned variable_sets;
static UINTN variable_size;

/* Where efi_main() is left once it has gone past the start. */
static jmp_buf past_start;

/* What the loader has printed since the case began. */
static char console_text[CONSOLE_BYTES];
static size_t console_used;

/* The firmware's tables. */
static EFI_BOOT_SERVICES boot_services;
static EFI_RUNTIME_SERVICES runtime_services;
static EFI_SYSTEM_TABLE system_table;
static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL text_output;
static EFI_LOADED_IMAGE_PROTOCOL loaded_image;

/* The loader's state for one case. */
static struct loader_context loader;
static struct discovered_volume volume;
static struct zbl_uefi_kern_config config;

/* The room of the reading under test. */
static struct zbl_uefi_settings settings;
static struct zbl_config_workspace workspace;

/* What one run came to. */
static EFI_STATUS run_status;
static int run_discovered;
static size_t discovery_length;
static char selected_uuid[ZBL_UEFI_FAT_UUID_SIZE];

/* How many cases and checks failed. */
static unsigned cases_run;
static unsigned checks_failed;

static void check(int condition, const char *name, const char *what);
static EFI_STATUS EFIAPI fake_close(EFI_FILE_PROTOCOL *protocol);
static EFI_STATUS EFIAPI fake_read(EFI_FILE_PROTOCOL *protocol, UINTN *amount, void *buffer);
static EFI_STATUS EFIAPI fake_write(EFI_FILE_PROTOCOL *protocol, UINTN *amount, void *buffer);
static EFI_STATUS EFIAPI fake_delete(EFI_FILE_PROTOCOL *protocol);
static EFI_STATUS EFIAPI fake_flush(EFI_FILE_PROTOCOL *protocol);
static EFI_STATUS EFIAPI fake_set_position(EFI_FILE_PROTOCOL *protocol, UINT64 position);
static EFI_STATUS EFIAPI fake_get_info(EFI_FILE_PROTOCOL *protocol, const EFI_GUID *type, UINTN *amount, void *buffer);
static EFI_STATUS EFIAPI fake_open(EFI_FILE_PROTOCOL *directory, EFI_FILE_PROTOCOL **file, const CHAR16 *path, UINT64 mode, UINT64 attributes);
static struct fake_file *make_file(struct fake_volume *fat, int index);

/* Checks one condition, telling which case failed it. */
static void
check(
	int condition,
	const char *name,
	const char *what)
{
	if (condition)
		return;

	printf("FAIL: %s: %s\n", name, what);
	checks_failed++;
}

/* Keeps the loader's console text. */
static EFI_STATUS EFIAPI
fake_output_string(
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *output,
	const CHAR16 *string)
{
	(void)output;

	while (*string != 0 && console_used + 1U < sizeof(console_text)) {
		console_text[console_used] = (char)*string;
		console_used++;
		string++;
	}

	console_text[console_used] = '\0';
	return EFI_SUCCESS;
}

/* Counts the seconds the screen is held. */
static EFI_STATUS EFIAPI
fake_stall(
	UINTN microseconds)
{
	(void)microseconds;
	stall_calls++;
	return EFI_SUCCESS;
}

/* Gives pool storage. */
static EFI_STATUS EFIAPI
fake_allocate_pool(
	int memory_type,
	UINTN amount,
	void **pool)
{
	(void)memory_type;
	*pool = malloc(amount);
	return *pool == 0 ? EFI_OUT_OF_RESOURCES : EFI_SUCCESS;
}

/* Takes pool storage back. */
static EFI_STATUS EFIAPI
fake_free_pool(
	void *pool)
{
	free(pool);
	return EFI_SUCCESS;
}

/* Lists the volumes the firmware has, the loader's own not first. */
static EFI_STATUS EFIAPI
fake_locate_handle_buffer(
	int search,
	const EFI_GUID *protocol,
	void *key,
	UINTN *count,
	EFI_HANDLE **handles)
{
	static const unsigned order[VOLUME_COUNT] = { VOLUME_OTHER, VOLUME_FOREIGN, VOLUME_OWN };
	EFI_HANDLE *list;
	UINTN used;
	unsigned index;

	(void)search;
	(void)protocol;
	(void)key;

	list = malloc(VOLUME_COUNT * sizeof(*list));
	if (list == 0)
		return EFI_OUT_OF_RESOURCES;

	used = 0;
	for (index = 0; index < VOLUME_COUNT; index++) {
		if (volumes[order[index]].present)
			list[used++] = &volumes[order[index]];
	}

	*count = used;
	*handles = list;
	return EFI_SUCCESS;
}

/* Leaves efi_main() at the first GOP request; no keyboard is offered. */
static EFI_STATUS EFIAPI
fake_locate_protocol(
	const EFI_GUID *protocol,
	void *registration,
	void **interface)
{
	int is_gop;

	(void)registration;
	(void)interface;

	is_gop = memcmp(protocol, &EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, sizeof(*protocol)) == 0;
	if (is_gop)
		longjmp(past_start, 1);

	return EFI_NOT_FOUND;
}

/* Reads the boot sector of a volume: a FAT16 one with its serial. */
static EFI_STATUS EFIAPI
fake_read_blocks(
	EFI_BLOCK_IO_PROTOCOL *block,
	UINT32 media_id,
	UINT64 lba,
	UINTN amount,
	void *buffer)
{
	struct fake_volume *fat;
	uint8_t *sector;

	(void)media_id;

	if (lba != 0U || amount != 512U)
		return EFI_DEVICE_ERROR;

	fat = (struct fake_volume *)block;
	sector = buffer;
	memset(sector, 0, 512);
	sector[0] = 0xeb;
	sector[2] = 0x90;
	sector[12] = 0x02;	/* 512 bytes a sector */
	sector[13] = 1;		/* one sector a cluster */
	sector[14] = 1;		/* reserved */
	sector[16] = 1;		/* one FAT */
	sector[18] = 0x02;	/* 512 root entries */
	sector[20] = 0x80;	/* 32768 sectors */
	sector[21] = 0xf8;
	sector[22] = 128;	/* FAT sectors */
	sector[38] = 0x29;
	sector[39] = (uint8_t)fat->serial;
	sector[40] = (uint8_t)(fat->serial >> 8);
	sector[41] = (uint8_t)(fat->serial >> 16);
	sector[42] = (uint8_t)(fat->serial >> 24);
	sector[510] = 0x55;
	sector[511] = 0xaa;
	return EFI_SUCCESS;
}

/* Opens a volume's root. */
static EFI_STATUS EFIAPI
fake_open_volume(
	void *protocol,
	EFI_FILE_PROTOCOL **root)
{
	struct fake_volume *fat;

	fat = (struct fake_volume *)((uint8_t *)protocol - offsetof(struct fake_volume, filesystem));
	*root = &make_file(fat, -1)->protocol;
	return EFI_SUCCESS;
}

/* Gives a volume's protocols. */
static EFI_STATUS EFIAPI
fake_handle_protocol(
	EFI_HANDLE handle,
	const EFI_GUID *protocol,
	void **interface)
{
	struct fake_volume *fat;

	fat = handle;
	if (memcmp(protocol, &EFI_DEVICE_PATH_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
		*interface = fat->device_path;
		return EFI_SUCCESS;
	}

	if (memcmp(protocol, &EFI_BLOCK_IO_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
		*interface = &fat->block;
		return EFI_SUCCESS;
	}

	if (memcmp(protocol, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
		*interface = &fat->filesystem;
		return EFI_SUCCESS;
	}

	return EFI_UNSUPPORTED;
}

/* Connects nothing: every volume is connected already. */
static EFI_STATUS EFIAPI
fake_connect_controller(
	EFI_HANDLE controller,
	EFI_HANDLE *driver,
	void *remaining,
	BOOLEAN recursive)
{
	(void)controller;
	(void)driver;
	(void)remaining;
	(void)recursive;
	return EFI_SUCCESS;
}

/* Counts a variable call; the loader only clears one. */
static EFI_STATUS EFIAPI
fake_set_variable(
	CHAR16 *name,
	const EFI_GUID *space,
	UINT32 attributes,
	UINTN size,
	const void *data)
{
	(void)name;
	(void)space;
	(void)attributes;
	(void)data;
	variable_sets++;
	variable_size = size;
	return EFI_SUCCESS;
}

/* Reads no variable. */
static EFI_STATUS EFIAPI
fake_get_variable(
	CHAR16 *name,
	const EFI_GUID *space,
	UINT32 *attributes,
	UINTN *size,
	void *data)
{
	(void)name;
	(void)space;
	(void)attributes;
	(void)size;
	(void)data;
	return EFI_NOT_FOUND;
}

/* Closes a file or a root. */
static EFI_STATUS EFIAPI
fake_close(
	EFI_FILE_PROTOCOL *protocol)
{
	open_files--;
	free(protocol);
	return EFI_SUCCESS;
}

/* Reads a file from its position. */
static EFI_STATUS EFIAPI
fake_read(
	EFI_FILE_PROTOCOL *protocol,
	UINTN *amount,
	void *buffer)
{
	struct fake_file *file;
	const struct fake_content *content;
	size_t left;

	file = (struct fake_file *)protocol;
	if (file->index < 0)
		return EFI_UNSUPPORTED;
	content = &file->volume->files[file->index];

	read_count++;
	if (read_count == failing_read) {
		failed_read_file = file->index;
		return EFI_DEVICE_ERROR;
	}

	if (content->unreadable)
		return EFI_DEVICE_ERROR;

	left = 0;
	if (file->position < content->length)
		left = content->length - (size_t)file->position;
	if (*amount > left)
		*amount = left;

	memcpy(buffer, content->bytes + file->position, *amount);
	file->position += *amount;
	return EFI_SUCCESS;
}

/* A write is never expected. */
static EFI_STATUS EFIAPI
fake_write(
	EFI_FILE_PROTOCOL *protocol,
	UINTN *amount,
	void *buffer)
{
	(void)protocol;
	(void)amount;
	(void)buffer;
	write_count++;
	return EFI_ACCESS_DENIED;
}

/* Deletes a file, which closes it. */
static EFI_STATUS EFIAPI
fake_delete(
	EFI_FILE_PROTOCOL *protocol)
{
	struct fake_file *file;
	struct fake_content *content;
	int refused;

	file = (struct fake_file *)protocol;
	content = &file->volume->files[file->index];
	refused = content->delete_fails;
	deletes[file->index]++;
	if (!refused)
		content->present = 0;

	open_files--;
	free(file);

	/* The warning that the file could not be deleted. */
	return refused ? (EFI_STATUS)2 : EFI_SUCCESS;
}

/* Flushes nothing. */
static EFI_STATUS EFIAPI
fake_flush(
	EFI_FILE_PROTOCOL *protocol)
{
	(void)protocol;
	return EFI_SUCCESS;
}

/* Moves a file's position. */
static EFI_STATUS EFIAPI
fake_set_position(
	EFI_FILE_PROTOCOL *protocol,
	UINT64 position)
{
	((struct fake_file *)protocol)->position = position;
	return EFI_SUCCESS;
}

/* Reports a file's size. */
static EFI_STATUS EFIAPI
fake_get_info(
	EFI_FILE_PROTOCOL *protocol,
	const EFI_GUID *type,
	UINTN *amount,
	void *buffer)
{
	struct fake_file *file;
	EFI_FILE_INFO *info;
	UINTN required;

	(void)type;

	file = (struct fake_file *)protocol;
	required = __builtin_offsetof(EFI_FILE_INFO, FileName) + sizeof(CHAR16);
	if (buffer == 0 || *amount < required) {
		*amount = required;
		return EFI_BUFFER_TOO_SMALL;
	}

	info = buffer;
	memset(info, 0, required);
	info->Size = required;
	info->FileSize = file->volume->files[file->index].length;
	*amount = required;
	return EFI_SUCCESS;
}

/* Makes one open file or root. */
static struct fake_file *
make_file(
	struct fake_volume *fat,
	int index)
{
	struct fake_file *file;

	file = calloc(1, sizeof(*file));
	if (file == 0) {
		printf("FAIL: no memory\n");
		exit(1);
	}

	file->protocol.Open = fake_open;
	file->protocol.Close = fake_close;
	file->protocol.Delete = fake_delete;
	file->protocol.Read = fake_read;
	file->protocol.Write = fake_write;
	file->protocol.SetPosition = fake_set_position;
	file->protocol.GetInfo = fake_get_info;
	file->protocol.Flush = fake_flush;
	file->volume = fat;
	file->index = index;
	open_files++;
	return file;
}

/* Opens a file of a volume by its name, in either case. */
static EFI_STATUS EFIAPI
fake_open(
	EFI_FILE_PROTOCOL *directory,
	EFI_FILE_PROTOCOL **file,
	const CHAR16 *path,
	UINT64 mode,
	UINT64 attributes)
{
	struct fake_volume *fat;
	char name[64];
	size_t used;
	int index;

	(void)attributes;

	fat = ((struct fake_file *)directory)->volume;
	if (*path == '\\')
		path++;
	for (used = 0; path[used] != 0 && used + 1U < sizeof(name); used++)
		name[used] = (char)path[used];
	name[used] = '\0';

	if ((mode & EFI_FILE_MODE_CREATE) != 0U) {
		write_count++;
		return EFI_ACCESS_DENIED;
	}

	for (index = 0; index < FILE_COUNT; index++) {
		if (strcasecmp(file_names[index], name) != 0 || !fat->files[index].present)
			continue;

		/* Only the one-time file is ever opened to be changed. */
		if ((mode & EFI_FILE_MODE_WRITE) != 0U && index != FILE_ONCE)
			write_opens++;
		*file = &make_file(fat, index)->protocol;
		return EFI_SUCCESS;
	}

	return EFI_NOT_FOUND;
}

/* Puts bytes into a file of a volume. */
static void
put_bytes(
	unsigned which,
	int index,
	const void *bytes,
	size_t length)
{
	struct fake_content *content;

	content = &volumes[which].files[index];
	memcpy(content->bytes, bytes, length);
	content->length = length;
	content->present = 1;
}

/* Puts a text into a file of a volume; a mark is made from the trial's text. */
static void
put(
	unsigned which,
	int index,
	const char *text)
{
	const struct fake_content *trial;
	char mark[ZBL_BOOT_MARK_LENGTH];
	uint64_t hash;

	if (text == 0)
		return;

	if (strcmp(text, MARK_OF_TRIAL) == 0 || strcmp(text, MARK_OF_OTHER) == 0) {
		trial = &volumes[which].files[FILE_TRIAL];
		hash = zbl_boot_hash(trial->bytes, trial->length);
		if (strcmp(text, MARK_OF_OTHER) == 0)
			hash ^= 1U;
		zbl_boot_mark_text(hash, mark);
		put_bytes(which, index, mark, sizeof(mark));
		return;
	}

	put_bytes(which, index, text, strlen(text));
}

/* Clears the firmware: empty volumes, the foreign one and the second present. */
static void
reset_world(
	void)
{
	static const uint32_t serials[VOLUME_COUNT] = { 0x1234abcdU, 0x56789abcU, 0x0badf00dU };
	static const uint8_t signatures[VOLUME_COUNT][16] = { { 0xa1 }, { 0xb2 }, { 0xc3 } };
	struct fake_volume *fat;
	uint8_t *node;
	unsigned which;
	unsigned disk;
	unsigned partition;

	memset(volumes, 0, sizeof(volumes));
	for (which = 0; which < VOLUME_COUNT; which++) {
		fat = &volumes[which];
		disk = which == VOLUME_FOREIGN ? 1U : 0U;
		partition = which + 1U;
		fat->present = 1;
		fat->serial = serials[which];
		fat->media.MediaId = 7U;
		fat->media.MediaPresent = 1;
		fat->media.LogicalPartition = 1;
		fat->media.BlockSize = 512U;
		fat->media.LastBlock = VOLUME_SECTORS - 1U;
		fat->block.Media = &fat->media;
		fat->block.ReadBlocks = fake_read_blocks;
		fat->filesystem.OpenVolume = fake_open_volume;

		/* The path: ACPI, PCI, SATA disk, HD(), end. */
		node = fat->device_path;
		node[0] = 2; node[1] = 1; node[2] = 12; node += 12;
		node[0] = 1; node[1] = 1; node[2] = 6; node += 6;
		node[0] = 3; node[1] = 18; node[2] = 10; node[4] = (uint8_t)disk; node += 10;
		node[0] = 4; node[1] = 1; node[2] = 42;
		node[4] = (uint8_t)partition;
		node[9] = (uint8_t)(partition * 8U);
		node[16] = 0x00; node[17] = 0x80;
		memcpy(node + 24, signatures[which], 16);
		node[40] = 2; node[41] = 2; node += 42;
		node[0] = 0x7f; node[1] = 0xff; node[2] = 4;
	}

	open_files = 0;
	read_count = 0;
	failing_read = 0;
	failed_read_file = -1;
	write_count = 0;
	write_opens = 0;
	memset(deletes, 0, sizeof(deletes));
	stall_calls = 0;
	variable_sets = 0;
	variable_size = 1234;
	console_used = 0;
	console_text[0] = '\0';
}

/* Requires that nothing was written, removed or left open. */
static void
check_untouched(
	const char *name)
{
	check(open_files == 0, name, "files left open");
	check(write_count == 0, name, "a write to the volume");
	check(write_opens == 0, name, "a configuration opened for writing");
	check(deletes[FILE_USUAL] == 0 && deletes[FILE_BACKUP] == 0 &&
	      deletes[FILE_TRIAL] == 0 && deletes[FILE_MARK] == 0,
	      name, "a configuration deleted");
}

/* Boots the discovered volume as efi_main() does up to the kernel. */
static void
run_boot(
	void)
{
	run_discovered = 0;
	discovery_length = 0;
	memset(&volume, 0, sizeof(volume));
	memset(&config, 0, sizeof(config));
	memset(selected_uuid, 0, sizeof(selected_uuid));
	loader.notices[0] = 0;
	loader.notices[1] = 0;
	loader.notice_seconds = 0U;
	run_status = discover_config_volume(&loader, &loaded_image, &volume);
	discovery_length = console_used;
	if (EFI_ERROR(run_status))
		return;

	run_discovered = 1;
	memcpy(selected_uuid, volume.uuid, sizeof(selected_uuid));
	run_status = load_selected_configuration(&loader, &volume, &config);
	(void)close_discovered_volume(&volume);
}

/* What the console says after the volume was found. */
static const char *
load_console(
	void)
{
	return console_text + discovery_length;
}

/* Requires a boot with these parameters and these lines after the discovery. */
static void
expect_boot(
	const char *name,
	const char *parameters,
	const char *console,
	unsigned seconds)
{
	cases_run++;
	check(run_status == EFI_SUCCESS, name, "the boot succeeds");
	check(strcmp(config.kernel_path, "vmunix") == 0, name, "the kernel path");
	check(strcmp(config.parameter_record.text, parameters) == 0, name, "the parameters");
	if (strcmp(config.parameter_record.text, parameters) != 0)
		printf("  got \"%s\"\n", config.parameter_record.text);
	check(strcmp(load_console(), console) == 0, name, "the console");
	if (strcmp(load_console(), console) != 0)
		printf("  got \"%s\"\n", load_console());
	/* The first screen holds a notice; reading the configurations waits for nothing. */
	check(stall_calls == 0U && loader.notice_seconds == seconds, name, "the seconds the screen is held");
	check_untouched(name);
}

/* Requires the boot to stop with this status after these lines. */
static void
expect_stop(
	const char *name,
	EFI_STATUS status,
	const char *console)
{
	cases_run++;
	check(run_discovered == 1, name, "the volume is found");
	check(run_status == status, name, "the status");
	check(strcmp(load_console(), console) == 0, name, "the console");
	if (strcmp(load_console(), console) != 0)
		printf("  got \"%s\"\n", load_console());
	check_untouched(name);
}

/* The files of one case of the reading, and what the loader decides. */
struct read_case {
	const char *name;
	const char *usual;
	const char *backup;
	const char *trial;
	const char *mark;
	int usual_unreadable;
	int trial_unreadable;
	int mark_unreadable;
	enum zbl_boot_source source;
	int refused;
	int unused;
};

/* Reads the settings of the own volume through its root. */
static void
read_own_settings(
	void)
{
	struct fake_file *root;

	root = make_file(&volumes[VOLUME_OWN], -1);
	memset(&settings, 0x5a, sizeof(settings));
	zbl_uefi_settings_read(&root->protocol, OWN_UUID, &workspace, &settings);
	(void)fake_close(&root->protocol);
}

/* The loader's choice for every way the files can stand. */
static void
test_read_table(
	void)
{
	static const struct read_case cases[] = {
		{ "confirmed, the usual file half written", BROKEN_TEXT, BACKUP_TEXT, TRIAL_TEXT, MARK_OF_TRIAL, 0, 0, 0, ZBL_BOOT_SOURCE_TRIAL, 1, 0 },
		{ "confirmed, the usual file old", USUAL_TEXT, BACKUP_TEXT, TRIAL_TEXT, MARK_OF_TRIAL, 0, 0, 0, ZBL_BOOT_SOURCE_TRIAL, 1, 0 },
		{ "confirmed, the copy finished", TRIAL_TEXT, BACKUP_TEXT, TRIAL_TEXT, MARK_OF_TRIAL, 0, 0, 0, ZBL_BOOT_SOURCE_TRIAL, 1, 0 },
		{ "mark, the trial unreadable", USUAL_TEXT, BACKUP_TEXT, TRIAL_TEXT, MARK_OF_TRIAL, 0, 1, 0, ZBL_BOOT_SOURCE_BACKUP, 1, 0 },
		{ "mark, the trial unreadable, no backup", USUAL_TEXT, 0, TRIAL_TEXT, MARK_OF_TRIAL, 0, 1, 0, ZBL_BOOT_SOURCE_ZEDBSD, 1, 0 },
		{ "mark, the trial unreadable, backup broken", USUAL_TEXT, BROKEN_TEXT, TRIAL_TEXT, MARK_OF_TRIAL, 0, 1, 0, ZBL_BOOT_SOURCE_ZEDBSD, 1, 0 },
		{ "mark unreadable, the trial differs", USUAL_TEXT, BACKUP_TEXT, TRIAL_TEXT, MARK_OF_TRIAL, 0, 0, 1, ZBL_BOOT_SOURCE_BACKUP, 1, 1 },
		{ "mark unreadable, the trial is the usual", TRIAL_TEXT, BACKUP_TEXT, TRIAL_TEXT, MARK_OF_TRIAL, 0, 0, 1, ZBL_BOOT_SOURCE_ZEDBSD, 1, 0 },
		{ "mark and trial unreadable", USUAL_TEXT, BACKUP_TEXT, TRIAL_TEXT, MARK_OF_TRIAL, 0, 1, 1, ZBL_BOOT_SOURCE_BACKUP, 1, 0 },
		{ "mark unreadable, no trial", USUAL_TEXT, BACKUP_TEXT, 0, "x", 0, 0, 1, ZBL_BOOT_SOURCE_ZEDBSD, 1, 0 },
		{ "the usual file alone", USUAL_TEXT, 0, 0, 0, 0, 0, 0, ZBL_BOOT_SOURCE_ZEDBSD, 0, 0 },
		{ "a trial never confirmed", USUAL_TEXT, BACKUP_TEXT, TRIAL_TEXT, 0, 0, 0, 0, ZBL_BOOT_SOURCE_ZEDBSD, 0, 1 },
		{ "a mark for another trial", USUAL_TEXT, BACKUP_TEXT, TRIAL_TEXT, MARK_OF_OTHER, 0, 0, 0, ZBL_BOOT_SOURCE_ZEDBSD, 0, 1 },
		{ "a torn mark", USUAL_TEXT, BACKUP_TEXT, TRIAL_TEXT, "0123456789", 0, 0, 0, ZBL_BOOT_SOURCE_ZEDBSD, 0, 1 },
		{ "a mark without a trial", USUAL_TEXT, 0, 0, "0123456789abcdef\n", 0, 0, 0, ZBL_BOOT_SOURCE_ZEDBSD, 0, 0 },
		{ "a mark for a broken trial", USUAL_TEXT, BACKUP_TEXT, BROKEN_TEXT, MARK_OF_TRIAL, 0, 0, 0, ZBL_BOOT_SOURCE_ZEDBSD, 0, 0 },
		{ "the usual file broken", BROKEN_TEXT, BACKUP_TEXT, 0, 0, 0, 0, 0, ZBL_BOOT_SOURCE_BACKUP, 0, 0 },
		{ "the usual file missing", 0, BACKUP_TEXT, 0, 0, 0, 0, 0, ZBL_BOOT_SOURCE_BACKUP, 0, 0 },
		{ "the usual file unreadable", USUAL_TEXT, BACKUP_TEXT, 0, 0, 1, 0, 0, ZBL_BOOT_SOURCE_BACKUP, 0, 0 },
		{ "both broken", BROKEN_TEXT, BROKEN_TEXT, 0, 0, 0, 0, 0, ZBL_BOOT_SOURCE_NONE, 0, 0 },
		{ "nothing", 0, 0, 0, 0, 0, 0, 0, ZBL_BOOT_SOURCE_NONE, 0, 0 },
		{ "a trial alone", 0, 0, TRIAL_TEXT, 0, 0, 0, 0, ZBL_BOOT_SOURCE_NONE, 0, 1 },
		{ "a trial with a broken usual file", BROKEN_TEXT, 0, TRIAL_TEXT, 0, 0, 0, 0, ZBL_BOOT_SOURCE_NONE, 0, 1 }
	};
	const struct read_case *entry;
	const struct zbl_config *chosen;
	const char *expected;
	unsigned index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		entry = &cases[index];
		cases_run++;
		reset_world();
		put(VOLUME_OWN, FILE_USUAL, entry->usual);
		put(VOLUME_OWN, FILE_BACKUP, entry->backup);
		put(VOLUME_OWN, FILE_TRIAL, entry->trial);
		put(VOLUME_OWN, FILE_MARK, entry->mark);
		volumes[VOLUME_OWN].files[FILE_USUAL].unreadable = entry->usual_unreadable;
		volumes[VOLUME_OWN].files[FILE_TRIAL].unreadable = entry->trial_unreadable;
		volumes[VOLUME_OWN].files[FILE_MARK].unreadable = entry->mark_unreadable;
		read_own_settings();

		check(settings.choice.source == entry->source, entry->name, "the chosen file");
		check(settings.choice.save_refused == entry->refused, entry->name, "a save refused");
		check(settings.choice.trial_unused == entry->unused, entry->name, "a trial unused");

		/* The chosen text is that file's, whole. */
		chosen = zbl_uefi_settings_chosen(&settings);
		expected = 0;
		if (entry->source == ZBL_BOOT_SOURCE_ZEDBSD)
			expected = entry->usual;
		if (entry->source == ZBL_BOOT_SOURCE_BACKUP)
			expected = entry->backup;
		if (entry->source == ZBL_BOOT_SOURCE_TRIAL)
			expected = entry->trial;
		if (expected == 0) {
			check(chosen == 0, entry->name, "no text");
		} else {
			check(chosen != 0 && chosen->size == strlen(expected) &&
			      memcmp(chosen->text, expected, chosen->size) == 0,
			      entry->name, "the chosen text");
		}

		check_untouched(entry->name);
	}
}

/* Why a usual file is refused, as the console will say it. */
static void
test_read_report(
	void)
{
	static uint8_t longer[CONTENT_BYTES];

	/* A line without '=' is the second line. */
	reset_world();
	cases_run++;
	put(VOLUME_OWN, FILE_USUAL, BROKEN_TEXT);
	read_own_settings();
	check(settings.files.zedbsd == ZBL_BOOT_FILE_REJECTED, "report", "rejected");
	check(strcmp(settings.zedbsd_report.reason, "malformed-line") == 0, "report", "the reason");
	check(settings.zedbsd_report.line == 2, "report", "the line");

	/* The menu. lines are not the kernel's, and count in the line number. */
	reset_world();
	cases_run++;
	put(VOLUME_OWN, FILE_USUAL, "menu.wait=3\nkernel=vmunix\nbroken\n");
	read_own_settings();
	check(settings.files.zedbsd == ZBL_BOOT_FILE_REJECTED, "report menu", "rejected");
	check(settings.zedbsd_report.line == 3, "report menu", "the line in the whole file");

	reset_world();
	cases_run++;
	put(VOLUME_OWN, FILE_USUAL, "menu.wait=3\nkernel=vmunix\nmenu.option=a=b\n");
	read_own_settings();
	check(settings.files.zedbsd == ZBL_BOOT_FILE_GOOD, "report menu good", "good");

	/* A file of 4097 bytes is too long, with no line to blame. */
	reset_world();
	cases_run++;
	memset(longer, 'a', sizeof(longer));
	put_bytes(VOLUME_OWN, FILE_USUAL, longer, 4097);
	read_own_settings();
	check(settings.files.zedbsd == ZBL_BOOT_FILE_REJECTED, "report long", "rejected");
	check(strcmp(settings.zedbsd_report.reason, "file-too-long") == 0, "report long", "the reason");
	check(settings.zedbsd_report.line == 0, "report long", "no line");
	check_untouched("report");
}

/* Every read of the files failing in turn. */
static void
test_read_faults(
	void)
{
	unsigned reads;
	unsigned scenario;
	unsigned number;
	enum zbl_boot_source expected;
	int refused;

	for (scenario = 0; scenario < 2; scenario++) {
		/* The reads of the case with no fault. */
		reset_world();
		put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
		put(VOLUME_OWN, FILE_BACKUP, BACKUP_TEXT);
		if (scenario == 0) {
			put(VOLUME_OWN, FILE_TRIAL, TRIAL_TEXT);
			put(VOLUME_OWN, FILE_MARK, MARK_OF_TRIAL);
		}

		read_own_settings();
		reads = read_count;
		check(reads >= 2, "read faults", "the files are read");

		for (number = 1; number <= reads; number++) {
			reset_world();
			put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
			put(VOLUME_OWN, FILE_BACKUP, BACKUP_TEXT);
			if (scenario == 0) {
				put(VOLUME_OWN, FILE_TRIAL, TRIAL_TEXT);
				put(VOLUME_OWN, FILE_MARK, MARK_OF_TRIAL);
			}

			failing_read = number;
			read_own_settings();
			cases_run++;

			if (scenario == 0) {
				/* A confirmed trial survives a usual or backup it cannot read. */
				refused = 1;
				expected = ZBL_BOOT_SOURCE_TRIAL;
				if (failed_read_file == FILE_TRIAL || failed_read_file == FILE_MARK)
					expected = ZBL_BOOT_SOURCE_BACKUP;
			} else {
				refused = 0;
				expected = ZBL_BOOT_SOURCE_ZEDBSD;
				if (failed_read_file == FILE_USUAL)
					expected = ZBL_BOOT_SOURCE_BACKUP;
			}

			check(failed_read_file >= 0, "read faults", "a read failed");
			check(settings.choice.source == expected, "read faults", "the chosen file");
			check(settings.choice.save_refused == refused, "read faults", "a save refused");
			check_untouched("read faults");
		}
	}
}

/* A disk with zedbsd.cfg alone boots and reports line for line. */
static void
test_usual_only(
	void)
{
	static const char found[] =
		"loader: config matches 0x0000000000000000\r\n"
		"loader: config is missing 0x0000000000000001\r\n"
		"loader: config on another disk 0x0000000000000002\r\n"
		"loader: config selected 0x0000000000000000\r\n"
		"loader: config UUID 1234-ABCD\r\n";

	reset_world();
	put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
	run_boot();
	check(strncmp(console_text, found, discovery_length) == 0 && discovery_length == strlen(found), "usual only", "the discovery");
	if (discovery_length != strlen(found) || strncmp(console_text, found, discovery_length) != 0)
		printf("  got \"%.*s\"\n", (int)discovery_length, console_text);
	expect_boot("usual only",
		    "boot0=UUID=1234-ABCD init=/usual",
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/usual\r\n",
		    0);

	/* A line the parser refuses stops the boot. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, BROKEN_TEXT);
	run_boot();
	expect_stop("usual only broken", EFI_LOAD_ERROR, "zedbsd.cfg rejected: malformed-line (line 2)\r\n");

	/* A rootpart: kernel without its rootpart= line. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, "kernel=rootpart:/vmunix\n");
	run_boot();
	expect_stop("usual only no rootpart", EFI_LOAD_ERROR, "zedbsd.cfg rejected: rootpart: without rootpart=\r\n");

	/* No volume with the configuration at all. */
	reset_world();
	run_boot();
	cases_run++;
	check(run_discovered == 0 && run_status == EFI_NOT_FOUND, "no configuration", "the status");
	check(strstr(console_text, "zedbsd.cfg was not found on the boot disk\r\n") != 0, "no configuration", "the line");
	check_untouched("no configuration");

	/* A read that fails after the volume was chosen. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
	failing_read = 2;
	run_boot();
	expect_stop("usual only read error", EFI_DEVICE_ERROR, "");
}

/* What each way of the files makes the loader say and boot. */
static void
test_load_choices(
	void)
{
	/* The mark confirms the trial: the copy was cut. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, BROKEN_TEXT);
	put(VOLUME_OWN, FILE_BACKUP, BACKUP_TEXT);
	put(VOLUME_OWN, FILE_TRIAL, TRIAL_TEXT);
	put(VOLUME_OWN, FILE_MARK, MARK_OF_TRIAL);
	run_boot();
	expect_boot("confirmed trial",
		    "boot0=UUID=1234-ABCD init=/trial",
		    "loader: zedtry.cfg is booted; it is becoming zedbsd.cfg\r\n"
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/trial\r\n",
		    0);

	/* A rejected usual file and the backup. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, BROKEN_TEXT);
	put(VOLUME_OWN, FILE_BACKUP, BACKUP_TEXT);
	run_boot();
	expect_boot("backup for a rejected usual",
		    "boot0=UUID=1234-ABCD init=/backup",
		    "zedbsd.cfg rejected: malformed-line (line 2)\r\nloader: zedbsd.bak is booted\r\n"
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/backup\r\n",
		    10);

	/* A missing usual file: the volume is found by its backup. */
	reset_world();
	put(VOLUME_OWN, FILE_BACKUP, BACKUP_TEXT);
	run_boot();
	expect_boot("backup for a missing usual",
		    "boot0=UUID=1234-ABCD init=/backup",
		    "loader: zedbsd.cfg is missing\r\nloader: zedbsd.bak is booted\r\n"
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/backup\r\n",
		    10);

	/* A usual file that cannot be read. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
	put(VOLUME_OWN, FILE_BACKUP, BACKUP_TEXT);
	volumes[VOLUME_OWN].files[FILE_USUAL].unreadable = 1;
	run_boot();
	expect_boot("backup for an unreadable usual",
		    "boot0=UUID=1234-ABCD init=/backup",
		    "loader: zedbsd.cfg cannot be read\r\nloader: zedbsd.bak is booted\r\n"
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/backup\r\n",
		    10);

	/* A trial that never reached the login. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
	put(VOLUME_OWN, FILE_TRIAL, TRIAL_TEXT);
	run_boot();
	expect_boot("unconfirmed trial",
		    "boot0=UUID=1234-ABCD init=/usual",
		    "loader: the settings saved before did not reach the login; zedbsd.cfg is booted\r\n"
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/usual\r\n",
		    0);

	/* A mark that names a trial that cannot be read: the usual file is doubtful. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
	put(VOLUME_OWN, FILE_BACKUP, BACKUP_TEXT);
	put(VOLUME_OWN, FILE_TRIAL, TRIAL_TEXT);
	put(VOLUME_OWN, FILE_MARK, MARK_OF_TRIAL);
	volumes[VOLUME_OWN].files[FILE_TRIAL].unreadable = 1;
	run_boot();
	expect_boot("doubtful usual",
		    "boot0=UUID=1234-ABCD init=/backup",
		    "loader: zedbsd.bak is booted\r\n"
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/backup\r\n",
		    10);

	/* Nothing good: the usual file's reason, and the boot stops. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, BROKEN_TEXT);
	put(VOLUME_OWN, FILE_BACKUP, BROKEN_TEXT);
	run_boot();
	expect_stop("nothing good", EFI_LOAD_ERROR, "zedbsd.cfg rejected: malformed-line (line 2)\r\n");

	/* Only a backup, and a broken one. */
	reset_world();
	put(VOLUME_OWN, FILE_BACKUP, BROKEN_TEXT);
	run_boot();
	expect_stop("nothing but a broken backup", EFI_NOT_FOUND, "loader: zedbsd.cfg is missing\r\n");
}

/* The menu. lines never reach the kernel. */
static void
test_menu_lines(
	void)
{
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, "menu.wait=3\nkernel=vmunix\nmenu.option=a=b\ninit=/usual\nmenu.kernel=old\n");
	run_boot();
	expect_boot("menu lines",
		    "boot0=UUID=1234-ABCD init=/usual",
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/usual\r\n",
		    0);

	reset_world();
	put(VOLUME_OWN, FILE_USUAL, "menu.wait=3\nmenu.option=a=b\nkernel=vmunix\nbroken\n");
	run_boot();
	expect_stop("menu lines rejected", EFI_LOAD_ERROR, "zedbsd.cfg rejected: malformed-line (line 4)\r\n");

	reset_world();
	put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
	put(VOLUME_OWN, FILE_ONCE, "menu.wait=3\nkernel=vmunix\ninit=/once\n");
	run_boot();
	check(deletes[FILE_ONCE] == 1, "menu lines once", "the one-time file is deleted");
	expect_boot("menu lines once",
		    "boot0=UUID=1234-ABCD init=/once",
		    "loader: zedonce.cfg is booted this time\r\n"
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/once\r\n",
		    0);
}

/* The one-time configuration comes first, and leaves the trial alone. */
static void
test_once(
	void)
{
	static const char rejected[] =
		"zedonce.cfg rejected: malformed-line (line 2)\r\n"
		"zedonce.cfg: one parameter per line; no blank, tab, # ; quote or backslash\r\n";
	char expected[1024];

	/* Read, deleted and booted; the confirmed trial stays for the next boot. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
	put(VOLUME_OWN, FILE_TRIAL, TRIAL_TEXT);
	put(VOLUME_OWN, FILE_MARK, MARK_OF_TRIAL);
	put(VOLUME_OWN, FILE_ONCE, ONCE_TEXT);
	run_boot();
	check(deletes[FILE_ONCE] == 1, "once", "the one-time file is deleted");
	check(volumes[VOLUME_OWN].files[FILE_TRIAL].present && volumes[VOLUME_OWN].files[FILE_MARK].present, "once", "the trial and the mark stay");
	expect_boot("once",
		    "boot0=UUID=1234-ABCD init=/once",
		    "loader: zedonce.cfg is booted this time\r\n"
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/once\r\n",
		    0);

	/* A file that cannot be deleted is not used. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
	put(VOLUME_OWN, FILE_ONCE, ONCE_TEXT);
	volumes[VOLUME_OWN].files[FILE_ONCE].delete_fails = 1;
	run_boot();
	expect_boot("once not deletable",
		    "boot0=UUID=1234-ABCD init=/usual",
		    "loader: one-time config delete: 0x0000000000000002\r\n"
		    "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/usual\r\n",
		    0);

	/* A rejected one, with the usual file. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, USUAL_TEXT);
	put(VOLUME_OWN, FILE_TRIAL, TRIAL_TEXT);
	put(VOLUME_OWN, FILE_ONCE, BROKEN_TEXT);
	run_boot();
	check(volumes[VOLUME_OWN].files[FILE_TRIAL].present, "once rejected", "the trial stays");
	snprintf(expected, sizeof(expected),
		 "%sloader: the one-time config is rejected; zedbsd.cfg is booted\r\n"
		 "loader: the settings saved before did not reach the login; zedbsd.cfg is booted\r\n"
		 "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/usual\r\n",
		 rejected);
	expect_boot("once rejected", "boot0=UUID=1234-ABCD init=/usual", expected, 10);

	/* A rejected one, with the usual file broken and the backup. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, BROKEN_TEXT);
	put(VOLUME_OWN, FILE_BACKUP, BACKUP_TEXT);
	put(VOLUME_OWN, FILE_ONCE, BROKEN_TEXT);
	run_boot();
	snprintf(expected, sizeof(expected),
		 "%sloader: the one-time config is rejected\r\n"
		 "zedbsd.cfg rejected: malformed-line (line 2)\r\nloader: zedbsd.bak is booted\r\n"
		 "loader: kernel path vmunix\r\nloader: parameters boot0=UUID=1234-ABCD init=/backup\r\n",
		 rejected);
	expect_boot("once rejected, backup", "boot0=UUID=1234-ABCD init=/backup", expected, 10);

	/* A rejected one and nothing else good. */
	reset_world();
	put(VOLUME_OWN, FILE_USUAL, BROKEN_TEXT);
	put(VOLUME_OWN, FILE_ONCE, BROKEN_TEXT);
	run_boot();
	snprintf(expected, sizeof(expected),
		 "%sloader: the one-time config is rejected; zedbsd.cfg is booted\r\n"
		 "zedbsd.cfg rejected: malformed-line (line 2)\r\n",
		 rejected);
	expect_stop("once rejected, nothing", EFI_LOAD_ERROR, expected);
}

/* Which volume of the disk is booted from. */
static void
test_volumes(
	void)
{
	/* An old backup on the loader's volume loses to another's configuration. */
	reset_world();
	put(VOLUME_OWN, FILE_BACKUP, BACKUP_TEXT);
	put(VOLUME_OTHER, FILE_USUAL, USUAL_TEXT);
	run_boot();
	cases_run++;
	check(strcmp(selected_uuid, OTHER_UUID) == 0, "backup and usual", "the other volume");
	check(run_status == EFI_SUCCESS && strcmp(config.parameter_record.text, "boot0=UUID=5678-9ABC init=/usual") == 0, "backup and usual", "its configuration");
	check_untouched("backup and usual");

	/* A confirmed trial marks the loader's volume. */
	reset_world();
	put(VOLUME_OWN, FILE_TRIAL, TRIAL_TEXT);
	put(VOLUME_OWN, FILE_MARK, MARK_OF_TRIAL);
	put(VOLUME_OTHER, FILE_USUAL, USUAL_TEXT);
	run_boot();
	cases_run++;
	check(strcmp(selected_uuid, OWN_UUID) == 0, "trial marks", "the own volume");
	check(run_status == EFI_SUCCESS && strcmp(config.parameter_record.text, "boot0=UUID=1234-ABCD init=/trial") == 0, "trial marks", "its trial");
	check_untouched("trial marks");

	/* A trial without its mark marks nothing. */
	reset_world();
	put(VOLUME_OWN, FILE_TRIAL, TRIAL_TEXT);
	put(VOLUME_OTHER, FILE_USUAL, USUAL_TEXT);
	run_boot();
	cases_run++;
	check(strcmp(selected_uuid, OTHER_UUID) == 0, "trial alone", "the other volume");
	check_untouched("trial alone");

	reset_world();
	put(VOLUME_OWN, FILE_TRIAL, TRIAL_TEXT);
	run_boot();
	cases_run++;
	check(run_discovered == 0 && run_status == EFI_NOT_FOUND, "trial alone only", "not found");
	check_untouched("trial alone only");

	/* A mark without its trial marks nothing either. */
	reset_world();
	put(VOLUME_OWN, FILE_MARK, "0123456789abcdef\n");
	put(VOLUME_OTHER, FILE_USUAL, USUAL_TEXT);
	run_boot();
	cases_run++;
	check(strcmp(selected_uuid, OTHER_UUID) == 0, "mark alone", "the other volume");
	check_untouched("mark alone");

	/* Two backups and no configuration: the first, with the warning. */
	reset_world();
	put(VOLUME_OWN, FILE_BACKUP, BACKUP_TEXT);
	put(VOLUME_OTHER, FILE_BACKUP, BACKUP_TEXT);
	run_boot();
	cases_run++;
	check(strcmp(selected_uuid, OWN_UUID) == 0, "two backups", "the first");
	check(strstr(console_text, "WARNING: multiple zedbsd.cfg files on the boot disk; using the first\r\n") != 0, "two backups", "the warning");
	check(run_status == EFI_SUCCESS && volume.match_count == 2U, "two backups", "both counted");
	check_untouched("two backups");

	/* Another disk's volume is never taken. */
	reset_world();
	put(VOLUME_FOREIGN, FILE_USUAL, USUAL_TEXT);
	put(VOLUME_FOREIGN, FILE_BACKUP, BACKUP_TEXT);
	run_boot();
	cases_run++;
	check(run_discovered == 0 && run_status == EFI_NOT_FOUND, "another disk", "not found");
	check_untouched("another disk");
}

/* The mark of a trial boot is cleared at the start of every boot. */
static void
test_variable(
	void)
{
	int left;

	reset_world();
	cases_run++;
	left = setjmp(past_start);
	if (left == 0) {
		(void)loader_efi_main(&volumes[VOLUME_OWN], &system_table);
		check(0, "variable", "efi_main went on to the GOP");
	}

	check(variable_sets == 1, "variable", "one variable call");
	check(variable_size == 0, "variable", "it clears");

	/* A firmware without the runtime table starts all the same. */
	reset_world();
	cases_run++;
	system_table.RuntimeServices = 0;
	left = setjmp(past_start);
	if (left == 0) {
		(void)loader_efi_main(&volumes[VOLUME_OWN], &system_table);
		check(0, "variable without runtime", "efi_main went on to the GOP");
	}

	check(variable_sets == 0, "variable without runtime", "no variable call");
	system_table.RuntimeServices = &runtime_services;
}

int
main(
	void)
{
	(void)setvbuf(stdout, 0, _IONBF, 0);

	boot_services.AllocatePool = fake_allocate_pool;
	boot_services.FreePool = fake_free_pool;
	boot_services.LocateHandleBuffer = fake_locate_handle_buffer;
	boot_services.LocateProtocol = fake_locate_protocol;
	boot_services.HandleProtocol = fake_handle_protocol;
	boot_services.ConnectController = fake_connect_controller;
	boot_services.Stall = fake_stall;
	runtime_services.GetVariable = fake_get_variable;
	runtime_services.SetVariable = fake_set_variable;
	text_output.OutputString = fake_output_string;
	system_table.ConOut = &text_output;
	system_table.BootServices = &boot_services;
	system_table.RuntimeServices = &runtime_services;
	loader.system = &system_table;
	loader.boot = &boot_services;
	loaded_image.DeviceHandle = &volumes[VOLUME_OWN];

	test_read_table();
	test_read_report();
	test_read_faults();
	test_usual_only();
	test_load_choices();
	test_menu_lines();
	test_once();
	test_volumes();
	test_variable();

	printf("checked %u cases\n", cases_run);
	if (checks_failed != 0) {
		printf("FAIL (%u checks)\n", checks_failed);
		return 1;
	}

	printf("PASS\n");
	return 0;
}
