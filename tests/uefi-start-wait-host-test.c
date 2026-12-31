/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the UEFI loader's first screen and its wait for a key, of
 * logo=firmware, which keeps the picture the firmware left on the screen, of
 * the record of the text screen the loader leaves for the kernel, checked
 * with the HAL's own validation and drawing, and of the text kmsg=console
 * writes on that screen and on the serial consoles.
 *
 * It builds bootloader/uefi/bootx64.c into the program and gives it a fake
 * firmware: a screen in memory that Blt and the framebuffer share, a key
 * queue scripted by the number of the read, a Stall that only counts, pool
 * allocations and a console that keeps what is written.
 *
 * The expected times, texts and modes are written by hand.
 */

#define _GNU_SOURCE

#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define efi_main loader_efi_main
#include "bootloader/uefi/bootx64.c"
#include "bootloader/common/gallant-font.h"
#undef efi_main
#include "drivers/generic/text-draw.h"
#include "src/hal/x86_64/bsp-pcat/handoff-validation.h"

/* The transition code the loader copies, which this test never runs. */
unsigned char zbl_transition_start[4];
unsigned char zbl_transition_quiet[4];
unsigned char zbl_transition_end[4];

/* The largest screen of the fake display and its pixels. */
#define SCREEN_PIXELS		(1920U * 1440U)

/* The fake bootstrap block the record is written into. */
#define LOW_TEST_BYTES		(LOW_BLOCK_PAGES * PAGE_SIZE)

/* A configuration whose boot shows the kernel's messages under no logo. */
#define LOUD_TEXT		"kernel=vmunix\nlogin=graphics\n"

/* A cell of the early console's grid: the character in grey on black, which it shows dark on white. */
#define CONSOLE_CELL		0x0700U

/* The rows of the first screen without a notice: what is started, the hint of the keys and the dots. */
#define ROW_BOOT		7U
#define ROW_HINT		9U
#define ROW_DOTS		10U

/* The row of the dots when one notice stands before what is started. */
#define ROW_DOTS_NOTICE		12U

/* The text of the hint of the keys. */
#define KEY_HINT		"Return: start now    Control-C: command line"

/* What the first screen says of the settings of BASE_TEXT, on a volume of no partition number. */
#define BOOT_LINE		"Boot device: disk0  File and args: /vmunix kmsg=quiet login=graphics"

/* The keys a script may hold. */
#define SCRIPT_KEYS		16U

/* The text the console keeps. */
#define CONSOLE_BYTES		65536U

/* The pools the fake firmware follows. */
#define FAKE_POOLS		32U

/* The sizes of the fake modes, by index. */
#define MODE_FULL		0U
#define MODE_VGA		1U
#define MODE_SHORT		2U

struct scripted_key {
	unsigned read;
	CHAR16 character;
	UINT32 shift;
	uint16_t scan;
};

/* One length of a wait on one screen and what it shows at its end. */
struct dot_case {
	unsigned mode;
	unsigned seconds;
	unsigned dots;
	unsigned stalls;
};

static const UINT32 mode_width[] = { 1920U, 640U, 639U };
static const UINT32 mode_height[] = { 1080U, 480U, 480U };

static uint32_t screen[SCREEN_PIXELS] __attribute__((aligned(4096)));
static uint32_t snapshot[SCREEN_PIXELS];
static unsigned snapshot_at;
static int snapshot_taken;
static uint32_t before_screen[SCREEN_PIXELS];
static uint32_t drawn_screen[SCREEN_PIXELS];
static uint8_t low_block[LOW_TEST_BYTES] __attribute__((aligned(4096)));

static EFI_GRAPHICS_OUTPUT_MODE_INFORMATION mode_info;
static EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE gop_mode;
static EFI_GRAPHICS_OUTPUT_PROTOCOL gop;
static unsigned blt_calls;
static int blt_fails;
static unsigned blt_bad;

static struct scripted_key script[SCRIPT_KEYS];
static unsigned script_count;
static unsigned hold_from;
static UINT32 hold_shift;
static unsigned burst_from;
static unsigned burst_count;
static UINT32 burst_shift;
static unsigned key_reads;

static unsigned stall_calls;
static UINT64 stall_microseconds;

static void *pools[FAKE_POOLS];
static int pool_refused;

static unsigned set_mode_calls;
static unsigned file_opens;

/* The monitor's EDID, offered by the fake firmware when monitor_present is 1. */
static uint8_t monitor_bytes[128];
static EFI_EDID_PROTOCOL monitor_edid;
static int monitor_present;

static char console_text[CONSOLE_BYTES];
static size_t console_used;
static unsigned console_calls;

/*
 * The text outputs the firmware lists besides its combined one, by handle:
 * the combined one itself, a screen's, a serial line the combined console
 * writes to, and a serial line it does not.
 */
#define OUTPUT_COUNT		4U
#define OUTPUT_COMBINED		0U
#define OUTPUT_SCREEN		1U
#define OUTPUT_SERIAL		2U
#define OUTPUT_UNUSED		3U

static struct {
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL protocol;
	char text[16384];
	unsigned used;
} outputs[OUTPUT_COUNT];

/* The firmware lists those outputs. */
static int outputs_listed;

/* The times ClearScreen was asked for. */
static unsigned clear_calls;

/* A serial line's path: a UART messaging node and the end node. */
static const uint8_t serial_path[] = { 0x03, 0x0e, 19, 0, 0, 0, 0, 0, 0, 0, 0, 0xc2, 1, 0, 0, 0, 0, 8, 1,
				       0x7f, 0xff, 4, 0 };

/* A screen's path: an ACPI node and the end node. */
static const uint8_t screen_path[] = { 0x02, 0x01, 12, 0, 0xd0, 0x41, 0x03, 0x0a, 0, 0, 0, 0, 0x7f, 0xff, 4, 0 };

static EFI_BOOT_SERVICES boot_services;
static EFI_SYSTEM_TABLE system_table;
static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL text_output;
static EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL input_ex;
static EFI_SIMPLE_TEXT_INPUT_PROTOCOL input_plain;

static struct loader_context loader;
static struct discovered_volume volume;
static struct zbl_uefi_kern_config config;
static struct zbl_uefi_kern_config unchanged;

static unsigned checks_made;
static unsigned checks_failed;

static sigjmp_buf halted;

static void on_halt(int number);

/* Records one check. */
static void
check(
	int condition,
	const char *name,
	const char *what)
{
	checks_made++;
	if (condition)
		return;
	printf("FAIL: %s: %s\n", name, what);
	checks_failed++;
}

static EFI_STATUS EFIAPI
fake_query_mode(
	EFI_GRAPHICS_OUTPUT_PROTOCOL *self,
	UINT32 index,
	UINTN *size,
	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **info)
{
	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *made;
	EFI_STATUS status;

	(void)self;
	if (index >= 3U)
		return EFI_INVALID_PARAMETER;
	status = boot_services.AllocatePool(EfiLoaderData, sizeof(*made), (void **)&made);
	if (status != EFI_SUCCESS)
		return status;
	memset(made, 0, sizeof(*made));
	made->HorizontalResolution = mode_width[index];
	made->VerticalResolution = mode_height[index];
	made->PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
	made->PixelsPerScanLine = mode_width[index];
	*size = sizeof(*made);
	*info = made;
	return EFI_SUCCESS;
}

/* Makes a mode current without clearing the screen. */
static void
choose_mode(
	unsigned index)
{
	memset(&mode_info, 0, sizeof(mode_info));
	mode_info.HorizontalResolution = mode_width[index];
	mode_info.VerticalResolution = mode_height[index];
	mode_info.PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
	mode_info.PixelsPerScanLine = mode_width[index];
	gop_mode.MaxMode = 3U;
	gop_mode.Mode = index;
	gop_mode.Info = &mode_info;
	gop_mode.SizeOfInfo = sizeof(mode_info);
	gop_mode.FrameBufferBase = (EFI_PHYSICAL_ADDRESS)(uintptr_t)screen;
	gop_mode.FrameBufferSize = (UINTN)mode_width[index] * mode_height[index] * 4U;
}

/* SetMode clears the screen, as firmware does. */
static EFI_STATUS EFIAPI
fake_set_mode(
	EFI_GRAPHICS_OUTPUT_PROTOCOL *self,
	UINT32 index)
{
	(void)self;
	set_mode_calls++;
	if (index >= 3U)
		return EFI_UNSUPPORTED;
	choose_mode(index);
	memset(screen, 0, sizeof(screen));
	return EFI_SUCCESS;
}

/* The four operations of Blt on the screen. */
static EFI_STATUS EFIAPI
fake_blt(
	EFI_GRAPHICS_OUTPUT_PROTOCOL *self,
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL *buffer,
	int operation,
	UINTN source_x,
	UINTN source_y,
	UINTN destination_x,
	UINTN destination_y,
	UINTN width,
	UINTN height,
	UINTN delta)
{
	uint32_t *pixels;
	uint32_t screen_width;
	uint32_t screen_height;
	UINTN stride;
	UINTN x;
	UINTN y;

	(void)self;
	blt_calls++;
	if (blt_fails)
		return EFI_DEVICE_ERROR;
	pixels = (uint32_t *)(void *)buffer;
	screen_width = mode_info.HorizontalResolution;
	screen_height = mode_info.VerticalResolution;
	stride = delta / 4U;
	if (stride == 0U)
		stride = width;

	switch (operation) {
	case EfiBltVideoFill:
		if (destination_x + width > screen_width || destination_y + height > screen_height) {
			blt_bad++;
			return EFI_INVALID_PARAMETER;
		}
		for (y = 0; y < height; y++) {
			for (x = 0; x < width; x++)
				screen[(destination_y + y) * screen_width + destination_x + x] = pixels[0];
		}
		break;
	case EfiBltVideoToBltBuffer:
		if (source_x + width > screen_width || source_y + height > screen_height) {
			blt_bad++;
			return EFI_INVALID_PARAMETER;
		}
		for (y = 0; y < height; y++) {
			for (x = 0; x < width; x++)
				pixels[(destination_y + y) * stride + destination_x + x] = screen[(source_y + y) * screen_width + source_x + x];
		}
		break;
	case EfiBltBufferToVideo:
		if (destination_x + width > screen_width || destination_y + height > screen_height) {
			blt_bad++;
			return EFI_INVALID_PARAMETER;
		}
		for (y = 0; y < height; y++) {
			for (x = 0; x < width; x++)
				screen[(destination_y + y) * screen_width + destination_x + x] = pixels[(source_y + y) * stride + source_x + x];
		}
		break;
	default:
		blt_bad++;
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

/* The key the script gives at this read, or 0. */
static int
script_at(
	unsigned read,
	CHAR16 *character,
	UINT32 *shift,
	uint16_t *scan)
{
	unsigned index;

	*scan = 0U;
	for (index = 0; index < script_count; index++) {
		if (script[index].read == read) {
			*character = script[index].character;
			*shift = script[index].shift;
			*scan = script[index].scan;
			return 1;
		}
	}
	if (burst_count != 0U && read >= burst_from && read < burst_from + burst_count) {
		*character = 'b';
		*shift = burst_shift;
		return 1;
	}
	return 0;
}

static EFI_STATUS EFIAPI
fake_read_key_ex(
	EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *self,
	EFI_KEY_DATA *data)
{
	CHAR16 character;
	UINT32 shift;
	uint16_t scan;

	(void)self;
	key_reads++;
	if (script_at(key_reads, &character, &shift, &scan)) {
		data->Key.ScanCode = scan;
		data->Key.UnicodeChar = character;
		data->KeyState.KeyShiftState = EFI_SHIFT_STATE_VALID | shift;
		return EFI_SUCCESS;
	}
	data->KeyState.KeyShiftState = EFI_SHIFT_STATE_VALID;
	if (hold_from != 0U && key_reads >= hold_from)
		data->KeyState.KeyShiftState |= hold_shift;
	return EFI_NOT_READY;
}

static EFI_STATUS EFIAPI
fake_read_key_plain(
	EFI_SIMPLE_TEXT_INPUT_PROTOCOL *self,
	EFI_INPUT_KEY *key)
{
	CHAR16 character;
	UINT32 shift;
	uint16_t scan;

	(void)self;
	key_reads++;
	if (!script_at(key_reads, &character, &shift, &scan))
		return EFI_NOT_READY;
	key->ScanCode = scan;
	key->UnicodeChar = character;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_stall(
	UINTN microseconds)
{
	stall_calls++;
	stall_microseconds += microseconds;
	if (stall_calls == snapshot_at) {
		memcpy(snapshot, screen, sizeof(snapshot));
		snapshot_taken = 1;
	}
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_allocate_pool(
	int type,
	UINTN amount,
	void **pool)
{
	unsigned index;

	(void)type;
	if (pool_refused)
		return EFI_OUT_OF_RESOURCES;
	for (index = 0; index < FAKE_POOLS; index++) {
		if (pools[index] == 0) {
			pools[index] = malloc(amount);
			*pool = pools[index];
			return EFI_SUCCESS;
		}
	}
	return EFI_OUT_OF_RESOURCES;
}

static EFI_STATUS EFIAPI
fake_free_pool(
	void *pool)
{
	unsigned index;

	for (index = 0; index < FAKE_POOLS; index++) {
		if (pools[index] == pool) {
			free(pool);
			pools[index] = 0;
			return EFI_SUCCESS;
		}
	}
	return EFI_INVALID_PARAMETER;
}

static unsigned
pools_held(void)
{
	unsigned index;
	unsigned held;

	held = 0;
	for (index = 0; index < FAKE_POOLS; index++) {
		if (pools[index] != 0)
			held++;
	}
	return held;
}

static EFI_STATUS EFIAPI
fake_clear_screen(
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *self)
{
	(void)self;
	clear_calls++;
	memset(screen, 0, sizeof(screen));
	return EFI_SUCCESS;
}

/* Keeps what one of the listed outputs is given. */
static EFI_STATUS EFIAPI
fake_line_string(
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *self,
	const CHAR16 *string)
{
	unsigned index;

	for (index = 0; index < OUTPUT_COUNT; index++) {
		if (self != &outputs[index].protocol)
			continue;
		while (*string != 0 && outputs[index].used + 1U < sizeof(outputs[index].text)) {
			outputs[index].text[outputs[index].used] = (char)*string;
			outputs[index].used++;
			string++;
		}
		outputs[index].text[outputs[index].used] = 0;
	}
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_output_string(
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *self,
	const CHAR16 *string)
{
	(void)self;
	console_calls++;
	while (*string != 0 && console_used + 1U < CONSOLE_BYTES) {
		console_text[console_used] = (char)*string;
		console_used++;
		string++;
	}
	console_text[console_used] = 0;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_locate_protocol(
	const EFI_GUID *protocol,
	void *registration,
	void **interface)
{
	(void)registration;
	if (memcmp(protocol, &EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, sizeof(*protocol)) == 0 && gop.Blt != 0) {
		*interface = &gop;
		return EFI_SUCCESS;
	}
	return EFI_NOT_FOUND;
}

static EFI_STATUS EFIAPI
fake_handle_protocol(
	EFI_HANDLE handle,
	const EFI_GUID *protocol,
	void **interface)
{
	unsigned index;

	for (index = 0; outputs_listed && index < OUTPUT_COUNT; index++) {
		if (handle != (EFI_HANDLE)&outputs[index])
			continue;
		if (memcmp(protocol, &EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
			*interface = &outputs[index].protocol;
			return EFI_SUCCESS;
		}
		if (memcmp(protocol, &EFI_CONSOLE_OUT_DEVICE_GUID, sizeof(*protocol)) == 0 &&
		    (index == OUTPUT_SCREEN || index == OUTPUT_SERIAL)) {
			*interface = 0;
			return EFI_SUCCESS;
		}
		if (memcmp(protocol, &EFI_DEVICE_PATH_PROTOCOL_GUID, sizeof(*protocol)) == 0 &&
		    index != OUTPUT_COMBINED) {
			*interface = (void *)(uintptr_t)(index == OUTPUT_SCREEN ? screen_path : serial_path);
			return EFI_SUCCESS;
		}
		return EFI_UNSUPPORTED;
	}
	if (monitor_present &&
	    memcmp(protocol, &EFI_EDID_ACTIVE_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
		*interface = &monitor_edid;
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
}

static EFI_STATUS EFIAPI
fake_locate_handle_buffer(
	int search,
	const EFI_GUID *protocol,
	void *key,
	UINTN *count,
	EFI_HANDLE **handles)
{
	EFI_STATUS status;
	unsigned index;

	(void)search;
	(void)key;
	if (outputs_listed &&
	    memcmp(protocol, &EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_GUID, sizeof(*protocol)) == 0) {
		status = boot_services.AllocatePool(EfiLoaderData, OUTPUT_COUNT * sizeof(**handles), (void **)handles);
		if (status != EFI_SUCCESS)
			return status;
		for (index = 0; index < OUTPUT_COUNT; index++)
			(*handles)[index] = (EFI_HANDLE)&outputs[index];
		*count = OUTPUT_COUNT;
		return EFI_SUCCESS;
	}
	if (!monitor_present ||
	    memcmp(protocol, &EFI_EDID_ACTIVE_PROTOCOL_GUID, sizeof(*protocol)) != 0)
		return EFI_NOT_FOUND;
	status = boot_services.AllocatePool(EfiLoaderData, sizeof(**handles), (void **)handles);
	if (status != EFI_SUCCESS)
		return status;
	(*handles)[0] = (EFI_HANDLE)&monitor_edid;
	*count = 1U;
	return EFI_SUCCESS;
}

/* Plugs in a monitor whose EDID names 1920x1080 as its preferred timing. */
static void
plug_monitor(
	void)
{
	static const uint8_t header[8] = { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
	uint8_t *timing;
	unsigned sum;
	unsigned index;

	/* The base block: the fixed header and EDID 1.4. */
	memset(monitor_bytes, 0, sizeof(monitor_bytes));
	memcpy(monitor_bytes, header, sizeof(header));
	monitor_bytes[0x12] = 1U;
	monitor_bytes[0x13] = 4U;

	/* The first descriptor: a 148.5 MHz timing of 1920x1080. */
	timing = monitor_bytes + 0x36;
	timing[0] = 0x02U;
	timing[1] = 0x3aU;
	timing[2] = 0x80U;
	timing[4] = 0x70U;
	timing[5] = 0x38U;
	timing[7] = 0x40U;

	/* The checksum: the block's bytes sum to 0 modulo 256. */
	sum = 0U;
	for (index = 0; index < 127U; index++)
		sum += monitor_bytes[index];
	monitor_bytes[127] = (uint8_t)(256U - (sum & 0xffU));

	monitor_edid.SizeOfEdid = sizeof(monitor_bytes);
	monitor_edid.Edid = monitor_bytes;
	monitor_present = 1;
}

/* The volume of zbl_uefi_settings_read: up to two files by name. */
struct fake_file {
	EFI_FILE_PROTOCOL protocol;
	const char *text;
	UINT64 position;
	int present;
};

static struct fake_file fake_root;
static struct fake_file fake_usual;
static struct fake_file fake_once;
static struct fake_file fake_backup;

static EFI_STATUS EFIAPI
fake_file_close(
	EFI_FILE_PROTOCOL *protocol)
{
	(void)protocol;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_file_delete(
	EFI_FILE_PROTOCOL *protocol)
{
	struct fake_file *file;

	file = (struct fake_file *)protocol;
	file->present = 0;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_file_read(
	EFI_FILE_PROTOCOL *protocol,
	UINTN *amount,
	void *buffer)
{
	struct fake_file *file;
	UINT64 length;

	file = (struct fake_file *)protocol;
	length = strlen(file->text);
	if (file->position > length)
		return EFI_DEVICE_ERROR;
	if (*amount > length - file->position)
		*amount = (UINTN)(length - file->position);
	memcpy(buffer, file->text + file->position, *amount);
	file->position += *amount;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_file_position(
	EFI_FILE_PROTOCOL *protocol,
	UINT64 position)
{
	struct fake_file *file;

	file = (struct fake_file *)protocol;
	file->position = position;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_file_info(
	EFI_FILE_PROTOCOL *protocol,
	const EFI_GUID *type,
	UINTN *amount,
	void *buffer)
{
	struct fake_file *file;
	EFI_FILE_INFO *info;

	(void)type;
	file = (struct fake_file *)protocol;
	info = buffer;
	memset(info, 0, sizeof(*info));
	info->FileSize = strlen(file->text);
	*amount = sizeof(*info);
	return EFI_SUCCESS;
}

static void
open_fake(
	struct fake_file *file)
{
	memset(&file->protocol, 0, sizeof(file->protocol));
	file->protocol.Close = fake_file_close;
	file->protocol.Delete = fake_file_delete;
	file->protocol.Read = fake_file_read;
	file->protocol.SetPosition = fake_file_position;
	file->protocol.GetInfo = fake_file_info;
	file->position = 0;
}

static EFI_STATUS EFIAPI
fake_file_open(
	EFI_FILE_PROTOCOL *directory,
	EFI_FILE_PROTOCOL **file,
	const CHAR16 *path,
	UINT64 mode,
	UINT64 attributes)
{
	char name[64];
	unsigned index;
	struct fake_file *found;

	(void)directory;
	(void)mode;
	(void)attributes;
	file_opens++;
	for (index = 0; index + 1U < sizeof(name) && path[index] != 0; index++)
		name[index] = (char)path[index];
	name[index] = 0;
	found = 0;
	if (strcasecmp(name, "\\zedbsd.cfg") == 0)
		found = &fake_usual;
	if (strcasecmp(name, "\\zedonce.cfg") == 0)
		found = &fake_once;
	if (strcasecmp(name, "\\zedbsd.bak") == 0)
		found = &fake_backup;
	if (found == 0 || !found->present)
		return EFI_NOT_FOUND;
	open_fake(found);
	*file = &found->protocol;
	return EFI_SUCCESS;
}

/* Starts a case: a fresh screen of the mode, no keys, a silent console. */
static void
reset(
	unsigned mode)
{
	unsigned index;

	zbl_uefi_text_view_forget();

	for (index = 0; index < FAKE_POOLS; index++) {
		free(pools[index]);
		pools[index] = 0;
	}
	choose_mode(mode);
	memset(screen, 0, sizeof(screen));
	memset(&gop, 0, sizeof(gop));
	gop.QueryMode = fake_query_mode;
	gop.SetMode = fake_set_mode;
	gop.Blt = fake_blt;
	gop.Mode = &gop_mode;
	blt_calls = 0;
	blt_fails = 0;
	blt_bad = 0;
	script_count = 0;
	hold_from = 0;
	hold_shift = 0;
	burst_from = 0;
	burst_count = 0;
	burst_shift = 0;
	key_reads = 0;
	stall_calls = 0;
	stall_microseconds = 0;
	snapshot_at = 0;
	snapshot_taken = 0;
	pool_refused = 0;
	set_mode_calls = 0;
	monitor_present = 0;
	file_opens = 0;
	console_used = 0;
	console_calls = 0;
	console_text[0] = 0;
	outputs_listed = 0;
	clear_calls = 0;
	text_output.ClearScreen = fake_clear_screen;
	system_table.ConsoleOutHandle = (EFI_HANDLE)&outputs[OUTPUT_COMBINED];
	for (index = 0; index < OUTPUT_COUNT; index++) {
		memset(&outputs[index], 0, sizeof(outputs[index]));
		outputs[index].protocol.OutputString = fake_line_string;
	}
	held_start = 0;
	held_length = 0;
	fake_usual.present = 0;
	fake_once.present = 0;
	fake_backup.present = 0;
	memset(&volume, 0, sizeof(volume));
	root_partition.mounted = 0;

	memset(&loader, 0, sizeof(loader));
	loader.system = &system_table;
	loader.boot = &boot_services;
	loader.quiet_console = 1;
	loader.keys.input = &input_ex;
	loader.wait_seconds = 1;
	zbl_uefi_menu_keys_open(&loader.menu_keys, &loader.keys, &system_table);
}

/* A key of a character, with the modifiers of its event. */
static void
add_character(
	unsigned read,
	CHAR16 character,
	UINT32 shift)
{
	script[script_count].read = read;
	script[script_count].character = character;
	script[script_count].shift = shift;
	script[script_count].scan = 0U;
	script_count++;
}

/* A key of a scan code, which sends no character. */
static void
add_scan(
	unsigned read,
	uint16_t scan)
{
	add_character(read, 0U, 0U);
	script[script_count - 1U].scan = scan;
}

static void
add_key(
	unsigned read,
	UINT32 shift)
{
	add_character(read, 'a', shift);
}

static void
add_return(
	unsigned read)
{
	add_character(read, '\r', 0U);
}

/* Control-C as the control character a firmware without modifiers sends. */
static void
add_control_c(
	unsigned read)
{
	add_character(read, 0x03U, 0U);
}

/* A screen that is neither black nor one colour. */
static void
paint_picture(void)
{
	size_t index;
	size_t pixels;

	pixels = (size_t)mode_info.HorizontalResolution * mode_info.VerticalResolution;
	for (index = 0; index < pixels; index++)
		screen[index] = 0x00c0d0e0U ^ (uint32_t)(index % 251U);
	memcpy(before_screen, screen, sizeof(screen));
}

static int
screen_is_black(void)
{
	size_t index;
	size_t pixels;

	pixels = (size_t)mode_info.HorizontalResolution * mode_info.VerticalResolution;
	for (index = 0; index < pixels; index++) {
		if (screen[index] != 0)
			return 0;
	}
	return 1;
}

/* Runs one start wait with the fake menu keys on a view, or none; reports how it ended. */
static enum zbl_uefi_start_end
run_wait(
	struct zbl_uefi_text_view *view,
	unsigned row,
	unsigned seconds)
{
	struct zbl_uefi_wait wait;

	zbl_uefi_wait_open(&wait, &boot_services, &loader.menu_keys);
	return zbl_uefi_start_wait(&wait, view, row, seconds);
}

/*
 * Reports whether a row of the pixels shows exactly the text, with the cursor
 * at a column or none, and the part of the mark of mark_row.
 */
static int
row_shows(
	const uint32_t *pixels,
	unsigned row,
	const char *text,
	int cursor,
	int mark_row)
{
	static uint32_t picture[ZBL_TEXT_COLUMNS * ZBL_GALLANT_WIDTH * 2U * ZBL_GALLANT_HEIGHT * 2U];
	struct zbl_text_layout layout;
	struct zbl_canvas canvas;
	unsigned width;
	unsigned height;
	unsigned y;
	size_t at;

	zbl_text_layout_make(&layout, mode_info.HorizontalResolution, mode_info.VerticalResolution);
	width = layout.columns * ZBL_GALLANT_WIDTH * layout.scale;
	height = ZBL_GALLANT_HEIGHT * layout.scale;
	zbl_canvas_init(&canvas, picture, width, height, width);
	zbl_text_row_draw(&canvas, &layout, text, strlen(text), cursor, mark_row);
	for (y = 0; y < height; y++) {
		at = ((size_t)layout.top + row * height + y) * mode_info.HorizontalResolution + (size_t)layout.left;
		if (memcmp(pixels + at, picture + (size_t)y * width, width * 4U) != 0)
			return 0;
	}
	return 1;
}

/* Reports whether a row shows that many dots followed by the cursor and nothing else. */
static int
dots_shown(
	const uint32_t *pixels,
	unsigned row,
	unsigned dots)
{
	char text[ZBL_TEXT_COLUMNS + 1U];

	memset(text, '.', dots);
	text[dots] = '\0';
	return row_shows(pixels, row, text, (int)dots, ZBL_TEXT_NO_MARK);
}

/* (a) The wait's length and what ends it. */
static void
test_wait(void)
{
	static const struct {
		CHAR16 character;
		uint16_t scan;
		const char *name;
	} nothing[] = {
		{ 'a', 0U, "a letter" },
		{ 'c', 0U, "c alone" },
		{ 0x1bU, 0U, "Escape as a character" },
		{ 0U, 0x17U, "Escape" },
		{ 0U, 0x01U, "up" },
		{ 0U, 0x02U, "down" }
	};
	static const struct {
		CHAR16 character;
		UINT32 shift;
		const char *name;
	} interrupts[] = {
		{ 0x03U, 0U, "0x03 alone" },
		{ 'c', EFI_LEFT_CONTROL_PRESSED, "c with Control" },
		{ 'c', EFI_RIGHT_CONTROL_PRESSED, "c with the right Control" },
		{ 'C', EFI_LEFT_CONTROL_PRESSED | EFI_LEFT_SHIFT_PRESSED, "C with Control and Shift" },
		{ 'c', EFI_LEFT_CONTROL_PRESSED | EFI_LEFT_ALT_PRESSED, "c with Control and Alt" },
		{ 0x03U, EFI_LEFT_SHIFT_PRESSED, "0x03 with Shift" }
	};
	static const UINT32 returns[] = { 0U, EFI_LEFT_SHIFT_PRESSED, EFI_LEFT_CONTROL_PRESSED, EFI_LEFT_ALT_PRESSED };
	enum zbl_uefi_start_end ended;
	unsigned reads[] = { 1U, 25U, 50U };
	unsigned index;
	unsigned at;

	reset(MODE_FULL);
	ended = run_wait(0, 0U, 1U);
	check(ended == ZBL_UEFI_START_TIME && stall_calls == 50U && stall_microseconds == 1000000U, "wait 1 s", "50 stalls of 20 ms");

	reset(MODE_FULL);
	ended = run_wait(0, 0U, 5U);
	check(ended == ZBL_UEFI_START_TIME && stall_calls == 250U && stall_microseconds == 5000000U, "wait 5 s", "250 stalls");

	reset(MODE_FULL);
	ended = run_wait(0, 0U, 0U);
	check(ended == ZBL_UEFI_START_TIME && stall_calls == 0U, "wait 0 s", "no stall");

	/* Every other key is read and the wait is as long. */
	for (index = 0; index < sizeof(nothing) / sizeof(nothing[0]); index++) {
		for (at = 0; at < 3U; at++) {
			reset(MODE_FULL);
			if (nothing[index].scan != 0U)
				add_scan(reads[at], nothing[index].scan);
			else
				add_character(reads[at], nothing[index].character, 0U);
			ended = run_wait(0, 0U, 1U);
			check(ended == ZBL_UEFI_START_TIME && stall_calls == 50U, nothing[index].name, "waits to the end");
		}
	}

	/* Return ends the wait at its read, with or without a modifier. */
	for (index = 0; index < 4U; index++) {
		reset(MODE_FULL);
		add_character(25U, '\r', returns[index]);
		ended = run_wait(0, 0U, 1U);
		check(ended == ZBL_UEFI_START_NOW && stall_calls == 24U, "Return", "starts at once");
	}

	/* Control-C ends the wait for the command line, however it came. */
	for (index = 0; index < sizeof(interrupts) / sizeof(interrupts[0]); index++) {
		reset(MODE_FULL);
		add_character(25U, interrupts[index].character, interrupts[index].shift);
		ended = run_wait(0, 0U, 1U);
		check(ended == ZBL_UEFI_START_COMMAND_LINE && stall_calls == 24U, interrupts[index].name, "the command line");
	}

	reset(MODE_FULL);
	hold_from = 1U;
	hold_shift = EFI_LEFT_SHIFT_PRESSED;
	ended = run_wait(0, 0U, 1U);
	check(ended == ZBL_UEFI_START_TIME && stall_calls == 50U, "modifier alone", "waits to the end");

	/* A modifier seen earlier: a later letter counts for nothing, a Return starts. */
	reset(MODE_FULL);
	hold_from = 5U;
	hold_shift = EFI_LEFT_CONTROL_PRESSED;
	add_key(10U, 0U);
	ended = run_wait(0, 0U, 1U);
	check(ended == ZBL_UEFI_START_TIME && stall_calls == 50U, "modifier then key", "waits to the end");

	reset(MODE_FULL);
	hold_from = 5U;
	hold_shift = EFI_LEFT_CONTROL_PRESSED;
	add_return(10U);
	ended = run_wait(0, 0U, 1U);
	check(ended == ZBL_UEFI_START_NOW && stall_calls == 9U, "modifier then Return", "starts at once");

	/* Many keys at once are eaten without lengthening the wait. */
	reset(MODE_FULL);
	burst_from = 1U;
	burst_count = 100U;
	burst_shift = EFI_LEFT_ALT_PRESSED;
	ended = run_wait(0, 0U, 1U);
	check(ended == ZBL_UEFI_START_TIME && stall_calls == 50U && key_reads >= 100U, "burst", "waits one second");

	reset(MODE_FULL);
	burst_from = 3U;
	burst_count = 100U;
	ended = run_wait(0, 0U, 1U);
	check(ended == ZBL_UEFI_START_TIME && stall_calls == 50U, "plain burst", "waits one second");

	/* A firmware without the extended input. */
	reset(MODE_FULL);
	loader.keys.input = 0;
	system_table.ConIn = &input_plain;
	zbl_uefi_menu_keys_open(&loader.menu_keys, &loader.keys, &system_table);
	add_control_c(25U);
	ended = run_wait(0, 0U, 1U);
	check(ended == ZBL_UEFI_START_COMMAND_LINE && stall_calls == 24U, "plain input, Control-C", "the command line");

	reset(MODE_FULL);
	loader.keys.input = 0;
	system_table.ConIn = &input_plain;
	zbl_uefi_menu_keys_open(&loader.menu_keys, &loader.keys, &system_table);
	add_return(25U);
	ended = run_wait(0, 0U, 1U);
	check(ended == ZBL_UEFI_START_NOW && stall_calls == 24U, "plain input, Return", "starts at once");

	reset(MODE_FULL);
	loader.keys.input = 0;
	system_table.ConIn = &input_plain;
	zbl_uefi_menu_keys_open(&loader.menu_keys, &loader.keys, &system_table);
	add_key(25U, 0U);
	ended = run_wait(0, 0U, 1U);
	check(ended == ZBL_UEFI_START_TIME && stall_calls == 50U, "plain input, a letter", "waits to the end");
	system_table.ConIn = 0;
}

/* (b) A dot appears every 0.2 seconds, up to one column short of the row. */
static void
test_dots(void)
{
	static const struct dot_case cases[] = {
		{ MODE_FULL, 1U, 5U, 50U },
		{ MODE_FULL, 5U, 25U, 250U },
		{ MODE_FULL, 30U, 79U, 1500U },
		{ MODE_VGA, 30U, 52U, 1500U }
	};
	struct zbl_uefi_text_view view;
	enum zbl_uefi_start_end ended;
	unsigned index;
	int opened;

	for (index = 0; index < 4U; index++) {
		reset(cases[index].mode);
		opened = zbl_uefi_text_view_open(&view, &boot_services, &gop);
		check(opened == 1, "dots", "the view opens");
		blt_calls = 0;
		ended = run_wait(&view, ROW_DOTS, cases[index].seconds);
		check(ended == ZBL_UEFI_START_TIME && stall_calls == cases[index].stalls, "dots", "the whole wait");
		check(dots_shown(screen, ROW_DOTS, cases[index].dots), "dots", "their number and the cursor");
		check(blt_calls == cases[index].dots, "dots", "a row is drawn only when a dot is added");
		zbl_uefi_text_view_close(&view);
		check(pools_held() == 0U && blt_bad == 0U, "dots", "nothing is left");
	}

	/* The first dot stands at once and the second after ten turns. */
	reset(MODE_FULL);
	(void)zbl_uefi_text_view_open(&view, &boot_services, &gop);
	snapshot_at = 10U;
	(void)run_wait(&view, ROW_DOTS, 1U);
	check(snapshot_taken && dots_shown(snapshot, ROW_DOTS, 1U), "first dot", "one dot before 0.2 s");
	zbl_uefi_text_view_close(&view);

	reset(MODE_FULL);
	(void)zbl_uefi_text_view_open(&view, &boot_services, &gop);
	snapshot_at = 11U;
	(void)run_wait(&view, ROW_DOTS, 1U);
	check(snapshot_taken && dots_shown(snapshot, ROW_DOTS, 2U), "second dot", "two dots after 0.2 s");
	zbl_uefi_text_view_close(&view);

	/* Return ends the wait with the dots left on the screen. */
	reset(MODE_FULL);
	(void)zbl_uefi_text_view_open(&view, &boot_services, &gop);
	add_return(25U);
	ended = run_wait(&view, ROW_DOTS, 1U);
	check(ended == ZBL_UEFI_START_NOW && dots_shown(screen, ROW_DOTS, 3U), "dots and Return", "the dots stay");
	zbl_uefi_text_view_close(&view);
}

/* Parses a configuration into config and keeps a copy. */
static void
take_configuration(
	const char *text)
{
	enum zbl_uefi_kern_config_result result;

	result = zbl_uefi_kern_config_parse(&config, text, strlen(text), "1234-ABCD", 10U, 0);
	check(result == ZBL_UEFI_KERN_CONFIG_OK, "configuration", "parses");
}

/* Shows the first screen over the configuration as it is now, as usual_start() does. */
static unsigned
show_first_screen(
	struct zbl6_framebuffer *framebuffer,
	struct zbl_uefi_framebuffer_mapping *mapping,
	EFI_GRAPHICS_OUTPUT_PROTOCOL *output,
	unsigned held,
	int typed)
{
	byte_copy(&unchanged, &config, sizeof(config));
	return first_screen(&loader, &volume, &config, &unchanged, output, framebuffer, mapping, held, typed);
}

/* What efi_main() does from the keys to the logo of a start that no key stops. */
static unsigned
run_start(
	const char *text,
	struct zbl6_framebuffer *framebuffer)
{
	struct zbl_uefi_framebuffer_mapping mapping;
	unsigned held;
	int typed;
	int usable;

	take_configuration(text);
	console_ascii(&loader, "loader: starting the UEFI loader\n");
	usable = framebuffer_from_gop(&gop, framebuffer, &mapping);
	check(usable == 1, "framebuffer", "usable");
	typed = read_typed_keys(&loader, 0) == ZBL_UEFI_START_COMMAND_LINE;
	held = loader.keys.held;
	if (typed)
		held &= ~(unsigned)ZBL_BOOT_OVERRIDE_KMSG;
	byte_copy(&unchanged, &config, sizeof(config));
	check(apply_boot_keys(&loader, &config, held) == EFI_SUCCESS, "keys", "apply");
	prepare_screen(&loader, &volume, &config, &gop, framebuffer, &mapping);
	held = first_screen(&loader, &volume, &config, &unchanged, &gop, framebuffer, &mapping, held, typed);
	if (loader.asked != ZBL_UEFI_START_COMMAND_LINE)
		show_chosen(&loader, &volume, &config, &gop, framebuffer, 1);
	notice_boot_keys(&loader, &config, held);
	return held;
}

static unsigned
occurrences(
	const char *text,
	const char *word)
{
	unsigned count;

	count = 0;
	for (;;) {
		text = strstr(text, word);
		if (text == 0)
			return count;
		count++;
		text++;
	}
}

#define BASE_TEXT "kernel=vmunix\nkmsg=quiet\nlogin=graphics\n"

/* The rows of the loader's text screen that hold a word; none when the display is not the screen's. */
static unsigned
rows_holding(
	const char *word)
{
	const struct zbl_uefi_text_screen *screen_text;
	char line[ZBL_TEXT_COLUMNS + 1U];
	unsigned row;
	unsigned count;

	screen_text = zbl_uefi_text_view_screen();
	if (screen_text == 0)
		return 0;
	count = 0;
	for (row = 0; row < screen_text->layout.rows; row++) {
		memcpy(line, screen_text->text[row], screen_text->layout.columns);
		line[screen_text->layout.columns] = 0;
		if (strstr(line, word) != 0)
			count++;
	}
	return count;
}

/* (c) Modifiers seen before and during the wait give the same boot. */
static void
test_modifiers(void)
{
	static const UINT32 shifts[7] = {
		EFI_LEFT_CONTROL_PRESSED,
		EFI_LEFT_SHIFT_PRESSED,
		EFI_LEFT_ALT_PRESSED,
		EFI_LEFT_CONTROL_PRESSED | EFI_LEFT_SHIFT_PRESSED,
		EFI_LEFT_CONTROL_PRESSED | EFI_LEFT_ALT_PRESSED,
		EFI_LEFT_SHIFT_PRESSED | EFI_LEFT_ALT_PRESSED,
		EFI_LEFT_CONTROL_PRESSED | EFI_LEFT_SHIFT_PRESSED | EFI_LEFT_ALT_PRESSED
	};
	struct zbl6_framebuffer framebuffer;
	char first_text[1024];
	char first_path[ZBL_KERN_CONFIG_KERNEL_PATH_STORAGE_SIZE];
	unsigned index;
	unsigned late;
	int control;
	int shift;
	int alt;
	const char *text;

	for (index = 0; index < 7U; index++) {
		control = (shifts[index] & EFI_LEFT_CONTROL_PRESSED) != 0U;
		shift = (shifts[index] & EFI_LEFT_SHIFT_PRESSED) != 0U;
		alt = (shifts[index] & EFI_LEFT_ALT_PRESSED) != 0U;

		for (late = 0; late < 2U; late++) {
			reset(MODE_FULL);
			hold_from = late ? 10U : 1U;
			hold_shift = shifts[index];
			(void)run_start(BASE_TEXT, &framebuffer);
			text = config.parameter_record.text;
			check((strstr(text, "kmsg=console") != 0) == control, "modifiers", "kmsg");
			check((strstr(text, "kmsg=quiet") == 0) == control, "modifiers", "quiet");
			check(occurrences(text, "kmsg=console") <= 1U, "modifiers", "kmsg once");
			check((strstr(text, "login=console") != 0) == shift, "modifiers", "login");
			check(strcmp(config.kernel_path, alt ? "vmunix.old" : "vmunix") == 0, "modifiers", "kernel");
			check(mode_info.HorizontalResolution == 1920U && set_mode_calls == 0U, "modifiers", "the mode stays");
			check(framebuffer.width == mode_info.HorizontalResolution, "modifiers", "framebuffer follows the mode");
			check(stall_calls == 50U, "modifiers", "the wait is one second");
			check(screen_is_black() == !control, "modifiers", "the text screen stays with Ctrl only");
			check(rows_holding("Boot: kernel messages (Ctrl)") == (control ? 1U : 0U), "modifiers", "the notice once");
			check(console_calls == 0U, "modifiers", "the firmware's console draws nothing");

			if (late == 0U) {
				snprintf(first_text, sizeof(first_text), "%s", text);
				snprintf(first_path, sizeof(first_path), "%s", config.kernel_path);
				continue;
			}
			check(strcmp(first_text, text) == 0, "modifiers", "same parameters before and during");
			check(strcmp(first_path, config.kernel_path) == 0, "modifiers", "same kernel");
		}
	}

	/*
	 * A modifier first seen after the last turn of the wait: read 1 is the
	 * look before it, read 2 the look just before the screen is drawn, read 3
	 * the look once it is drawn, reads 4 to 53 its fifty turns, read 54 the
	 * look after.
	 */
	reset(MODE_FULL);
	hold_from = 54U;
	hold_shift = EFI_LEFT_SHIFT_PRESSED;
	(void)run_start(BASE_TEXT, &framebuffer);
	check(strstr(config.parameter_record.text, "login=console") != 0, "modifier at the end", "counts");
	check(stall_calls == 50U, "modifier at the end", "after the whole wait");

	/* Ctrl appearing on a screen clears it though the mode stays. */
	reset(MODE_VGA);
	hold_from = 10U;
	hold_shift = EFI_LEFT_CONTROL_PRESSED;
	(void)run_start(BASE_TEXT, &framebuffer);
	check(screen_is_black(), "Ctrl on 640x480", "the first screen is cleared");
	check(set_mode_calls == 0U && mode_info.HorizontalResolution == 640U, "Ctrl on 640x480", "no other mode");

	/*
	 * Ctrl chooses the mode as any boot does: a 640x480 screen with a
	 * 1920x1080 monitor goes to the monitor's size.
	 */
	reset(MODE_VGA);
	plug_monitor();
	hold_from = 1U;
	hold_shift = EFI_LEFT_CONTROL_PRESSED;
	(void)run_start(BASE_TEXT, &framebuffer);
	check(strstr(config.parameter_record.text, "kmsg=console") != 0, "Ctrl with a monitor", "kmsg");
	check(mode_info.HorizontalResolution == 1920U && framebuffer.width == 1920U, "Ctrl with a monitor", "the monitor's size");
	check(set_mode_calls == 1U, "Ctrl with a monitor", "set once");

	/* Control-C takes the Ctrl back, and the mode is not set again. */
	reset(MODE_VGA);
	plug_monitor();
	hold_from = 1U;
	hold_shift = EFI_LEFT_CONTROL_PRESSED;
	add_character(10U, 'c', EFI_LEFT_CONTROL_PRESSED);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_COMMAND_LINE, "Ctrl then Control-C with a monitor", "the command line");
	check(set_mode_calls == 1U && mode_info.HorizontalResolution == 1920U, "Ctrl then Control-C with a monitor", "set once");
}

/* The first screen of a usual boot: the banner, what is started and the keys. */
static void
test_first_screen(void)
{
	struct zbl6_framebuffer framebuffer;
	struct zbl_uefi_framebuffer_mapping mapping;

	/* A usual boot: the screen drawn, nothing on the console, black after one second. */
	reset(MODE_FULL);
	paint_picture();
	snapshot_at = 25U;
	(void)run_start(BASE_TEXT, &framebuffer);
	check(console_calls == 0U, "usual boot", "no console call");
	check(snapshot_taken && row_shows(snapshot, 0U, "", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "usual boot", "white at the top");
	check(row_shows(snapshot, 1U, "", ZBL_TEXT_NO_CURSOR, -1), "usual boot", "the mark's top");
	check(row_shows(snapshot, 2U, "        zedBSD Boot", ZBL_TEXT_NO_CURSOR, 0) ||
	      row_shows(snapshot, 3U, "        zedBSD Boot", ZBL_TEXT_NO_CURSOR, 1), "usual boot", "the loader's line");
	check(row_shows(snapshot, ROW_BOOT, BOOT_LINE, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "usual boot", "what is started");
	check(row_shows(snapshot, ROW_HINT, KEY_HINT, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "usual boot", "the keys");
	check(dots_shown(snapshot, ROW_DOTS, 3U), "usual boot", "three dots after 0.48 s");
	check(screen_is_black() && stall_calls == 50U && pools_held() == 0U, "usual boot", "black after one second");

	/* The device is the partition the kernel is on. */
	reset(MODE_FULL);
	volume.path.partition_number = 3U;
	take_configuration(BASE_TEXT);
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(row_shows(screen, ROW_BOOT, "Boot device: disk0:3  File and args: /vmunix kmsg=quiet login=graphics",
			ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "partition number", "shown");

	/* A root that cannot be opened is named by its PARTUUID, and the line goes on in a second row. */
	reset(MODE_FULL);
	strcpy(volume.uuid, "1234-ABCD");
	{
		static const char root_text[] = "kernel=rootpart:/boot/vmunix\nrootpart=PARTUUID=030201a1-0504-0706-0809-0a0b0c0d0e0f\n";
		unsigned hold;

		check(parse_configuration(&loader, &volume, ZBL_UEFI_CONFIG_FILE_ZEDBSD, (const uint8_t *)root_text,
					  sizeof(root_text) - 1U, &config, &hold) == EFI_SUCCESS, "root", "parses");
	}
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(row_shows(screen, ROW_BOOT, "Boot device: PARTUUID=030201a1-0504-0706-0809-0a0b0c0d0e0f  File and args: /boot",
			ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "root", "its PARTUUID");
	check(row_shows(screen, ROW_BOOT + 1U, "/vmunix", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "root", "the second row");
	check(dots_shown(screen, ROW_DOTS + 1U, 5U) && loader.asked == ZBL_UEFI_START_TIME && stall_calls == 50U, "root", "waits");

	/* A letter typed before the screen changes nothing. */
	reset(MODE_FULL);
	add_key(1U, 0U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_TIME && stall_calls == 50U, "key before", "waits");

	/* Control-C typed before the screen: no screen, no wait. */
	reset(MODE_FULL);
	add_control_c(1U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_COMMAND_LINE && stall_calls == 0U && blt_calls == 0U, "Control-C before", "no screen");

	/* A Return typed before the screen is dropped. */
	reset(MODE_FULL);
	add_return(1U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_TIME && stall_calls == 50U, "Return before", "dropped");

	/* The same of a Return and Control-C typed while the mode was set, just before the drawing. */
	reset(MODE_FULL);
	add_return(2U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_TIME && stall_calls == 50U, "Return just before", "dropped");

	reset(MODE_FULL);
	add_control_c(2U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_COMMAND_LINE && stall_calls == 0U && blt_calls == 0U, "Control-C just before", "no screen");

	/* A Return or Control-C typed while the screen is drawn needs no wait. */
	reset(MODE_FULL);
	add_key(3U, 0U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_TIME && stall_calls == 50U, "key while drawing", "waits");

	reset(MODE_FULL);
	add_return(3U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_NOW && stall_calls == 0U && blt_calls != 0U, "Return while drawing", "no wait");
	check(screen_is_black(), "Return while drawing", "the boot goes on");

	reset(MODE_FULL);
	add_control_c(3U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_COMMAND_LINE && stall_calls == 0U && blt_calls != 0U, "Control-C while drawing", "no wait");
	check(row_shows(screen, ROW_HINT, KEY_HINT, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK) && !screen_is_black(),
	      "Control-C while drawing", "the screen stays");

	/* Of both, Control-C counts. */
	reset(MODE_FULL);
	add_return(3U);
	add_control_c(4U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_COMMAND_LINE && stall_calls == 0U, "Return, then Control-C", "Control-C");

	reset(MODE_FULL);
	add_control_c(3U);
	add_return(4U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_COMMAND_LINE && stall_calls == 0U, "Control-C, then Return", "Control-C");

	/* A Control-C queued behind the Return that ended the wait still counts. */
	reset(MODE_FULL);
	add_return(13U);
	add_control_c(14U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_COMMAND_LINE && stall_calls == 9U, "Return in the wait, then Control-C", "Control-C");

	/* A key typed after the last turn of the wait still counts. */
	reset(MODE_FULL);
	add_return(54U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_NOW && stall_calls == 50U, "Return at the end", "counts");

	reset(MODE_FULL);
	add_control_c(54U);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_COMMAND_LINE && stall_calls == 50U, "Control-C at the end", "counts");

	/* A Return with a modifier starts at once, and the modifier keeps its effect. */
	reset(MODE_FULL);
	add_return(3U);
	hold_from = 4U;
	hold_shift = EFI_LEFT_SHIFT_PRESSED;
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_NOW && stall_calls == 0U, "Return and Shift", "starts at once");
	check(strstr(config.parameter_record.text, "login=console") != 0, "Return and Shift", "the console login");

	reset(MODE_FULL);
	add_character(13U, '\r', EFI_LEFT_CONTROL_PRESSED);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_NOW && stall_calls == 9U, "Return and Ctrl", "starts at once");
	check(strstr(config.parameter_record.text, "kmsg=console") != 0 && mode_info.HorizontalResolution == 1920U,
	      "Return and Ctrl", "the kernel messages");

	/* A letter and a modifier before the screen change nothing but what the modifier does. */
	reset(MODE_FULL);
	add_key(1U, 0U);
	hold_from = 2U;
	hold_shift = EFI_LEFT_SHIFT_PRESSED;
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_TIME && stall_calls == 50U, "key and modifier before", "waits");

	/*
	 * Ctrl seen before the screen chose kmsg=console; Control-C takes it
	 * back and keeps the other modifiers.
	 */
	reset(MODE_FULL);
	hold_from = 1U;
	hold_shift = EFI_LEFT_CONTROL_PRESSED;
	add_character(10U, 'c', EFI_LEFT_CONTROL_PRESSED);
	{
		unsigned held;

		held = run_start(BASE_TEXT, &framebuffer);
		check(loader.asked == ZBL_UEFI_START_COMMAND_LINE && held == 0U, "Ctrl then Control-C", "no boot key");
	}
	check(strstr(config.parameter_record.text, "kmsg=console") == 0 &&
	      strstr(config.parameter_record.text, "kmsg=quiet") != 0, "Ctrl then Control-C", "the parameters as they were");
	check(mode_info.HorizontalResolution == 1920U && framebuffer.width == 1920U, "Ctrl then Control-C", "the mode as it was");
	check(strstr(first_rows.lines[ROW_BOOT], "kmsg=quiet") != 0 &&
	      strstr(first_rows.lines[ROW_BOOT], "kmsg=console") == 0, "Ctrl then Control-C", "the rows are worded again");
	/* Six turns were waited before the key: one dot. */
	check(strcmp(first_rows.lines[first_rows.count - 1U], ".") == 0, "Ctrl then Control-C", "the dots are kept");

	reset(MODE_FULL);
	hold_from = 1U;
	hold_shift = EFI_LEFT_CONTROL_PRESSED | EFI_LEFT_SHIFT_PRESSED;
	add_character(10U, 'C', EFI_LEFT_CONTROL_PRESSED | EFI_LEFT_SHIFT_PRESSED);
	{
		unsigned held;

		held = run_start(BASE_TEXT, &framebuffer);
		check(held == ZBL_BOOT_OVERRIDE_LOGIN, "Ctrl, Shift and Control-C", "Shift stays");
	}
	check(strstr(config.parameter_record.text, "login=console") != 0 &&
	      strstr(config.parameter_record.text, "kmsg=console") == 0, "Ctrl, Shift and Control-C", "only Shift");

	/* Control-C read before anything chose the mode: it never changes. */
	reset(MODE_FULL);
	hold_from = 1U;
	hold_shift = EFI_LEFT_CONTROL_PRESSED;
	add_character(1U, 'c', EFI_LEFT_CONTROL_PRESSED);
	(void)run_start(BASE_TEXT, &framebuffer);
	check(loader.asked == ZBL_UEFI_START_COMMAND_LINE && set_mode_calls == 0U &&
	      strstr(config.parameter_record.text, "kmsg=console") == 0, "Control-C at the start", "no mode, no kmsg");

	reset(MODE_FULL);
	loader.wait_seconds = 0U;
	take_configuration(BASE_TEXT);
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(loader.asked == ZBL_UEFI_START_TIME && stall_calls == 0U && blt_calls == 0U && loader.screen_used == 0,
	      "menu.wait=0", "no screen, no wait");

	/* Control-C typed with menu.wait=0 opens the command line without the first screen. */
	reset(MODE_FULL);
	loader.wait_seconds = 0U;
	add_control_c(1U);
	take_configuration(BASE_TEXT);
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(loader.asked == ZBL_UEFI_START_COMMAND_LINE && stall_calls == 0U && blt_calls == 0U, "menu.wait=0, Control-C", "the command line");

	/* Without a screen no Return counts, whenever it comes. */
	reset(MODE_FULL);
	loader.wait_seconds = 0U;
	add_return(1U);
	take_configuration(BASE_TEXT);
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(loader.asked == ZBL_UEFI_START_TIME && stall_calls == 0U, "menu.wait=0, Return", "dropped");

	/* A screen too small for the pictures. */
	reset(MODE_SHORT);
	take_configuration(BASE_TEXT);
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(stall_calls == 0U && blt_calls == 0U, "639x480", "no wait");

	/* No GOP: nothing of the screen. */
	reset(MODE_FULL);
	loader.quiet_console = 0;
	take_configuration(BASE_TEXT);
	(void)show_first_screen(&framebuffer, &mapping, 0, 0U, 0);
	check(stall_calls == 0U && blt_calls == 0U, "no GOP", "no wait");

	/* A screen that cannot be used holds a notice for its time. */
	reset(MODE_SHORT);
	take_configuration(BASE_TEXT);
	loader.notices[1] = "a notice";
	loader.notice_seconds = 10U;
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(stall_calls == 10U && stall_microseconds == 10000000U && loader.asked == ZBL_UEFI_START_TIME,
	      "notice on a small screen", "held for 10 s");

	/* No pool for a row, or no Blt: the wait without the screen. */
	reset(MODE_FULL);
	paint_picture();
	pool_refused = 1;
	take_configuration(BASE_TEXT);
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(stall_calls == 50U && memcmp(screen, before_screen, sizeof(screen)) == 0, "no pool", "waits without the screen");

	reset(MODE_FULL);
	blt_fails = 1;
	take_configuration(BASE_TEXT);
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(stall_calls == 50U && pools_held() == 0U, "no Blt", "waits without the screen");

	/* kmsg=console: the screen first, then the text kept back. */
	reset(MODE_FULL);
	snapshot_at = 25U;
	take_configuration("kernel=vmunix\nkmsg=console\n");
	console_ascii(&loader, "loader: kept\n");
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(console_calls == 0U && snapshot_taken && row_shows(snapshot, ROW_HINT, KEY_HINT, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK),
	      "kmsg=console", "the screen, no text");
	show_chosen(&loader, &volume, &config, &gop, &framebuffer, 1);
	check(console_calls == 0U && !screen_is_black() &&
	      row_shows(screen, ROW_HINT, KEY_HINT, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK) &&
	      row_shows(screen, ROW_DOTS + 1U, "loader: kept", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK),
	      "kmsg=console", "the kept text under the first screen");

	/* A notice stands before what is started and lengthens the wait to ten seconds. */
	reset(MODE_FULL);
	take_configuration(BASE_TEXT);
	loader.notices[0] = "zedonce.cfg rejected: invalid-character (line 2)";
	loader.notice_seconds = 10U;
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(stall_calls == 500U, "notice", "ten seconds");
	check(row_shows(screen, ROW_BOOT, "zedonce.cfg rejected: invalid-character (line 2)", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK),
	      "notice", "shown");
	check(row_shows(screen, ROW_BOOT + 2U, BOOT_LINE, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "notice", "before what is started");
	check(dots_shown(screen, ROW_DOTS_NOTICE, 50U), "notice", "fifty dots");

	reset(MODE_FULL);
	loader.wait_seconds = 0U;
	take_configuration(BASE_TEXT);
	loader.notices[1] = "a notice";
	loader.notice_seconds = 10U;
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(stall_calls == 500U && row_shows(screen, ROW_BOOT, "a notice", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK),
	      "notice with menu.wait=0", "shown for ten seconds");

	/* Return ends the wait of a notice too. */
	reset(MODE_FULL);
	take_configuration(BASE_TEXT);
	loader.notices[1] = "a notice";
	loader.notice_seconds = 10U;
	add_return(10U);
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(loader.asked == ZBL_UEFI_START_NOW && stall_calls == 7U, "notice and Return", "starts at once");

	/* A notice without a time of its own does not lengthen the wait, and the two stand in their order. */
	reset(MODE_FULL);
	take_configuration(BASE_TEXT);
	loader.notices[0] = "first";
	loader.notices[1] = "second";
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	check(stall_calls == 50U, "notice without a time", "the usual wait");
	check(row_shows(screen, ROW_BOOT, "first", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK) &&
	      row_shows(screen, ROW_BOOT + 1U, "second", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK) &&
	      row_shows(screen, ROW_BOOT + 3U, BOOT_LINE, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK),
	      "notices", "in their order");
}

/* Puts the volume's configurations up and reads them, as efi_main() does. */
static EFI_STATUS
load_volume(void)
{
	open_fake(&fake_usual);
	open_fake(&fake_once);
	open_fake(&fake_backup);
	fake_root.protocol.Open = fake_file_open;
	volume.root = &fake_root.protocol;
	volume.config = &fake_usual.protocol;
	strcpy(volume.uuid, "1234-ABCD");
	return load_selected_configuration(&loader, &volume, &config);
}

/* The wait and the notices come from the configurations that are read. */
static void
test_loaded(void)
{
	reset(MODE_FULL);
	fake_usual.text = "kernel=vmunix\nmenu.wait=2\n";
	fake_usual.present = 1;
	check(load_volume() == EFI_SUCCESS, "menu.wait", "loads");
	check(loader.wait_seconds == 2U && loader.notices[0] == 0 && loader.notices[1] == 0 && loader.notice_seconds == 0U,
	      "menu.wait", "from zedbsd.cfg");

	reset(MODE_FULL);
	fake_usual.text = "kernel=vmunix\nmenu.wait=2\n";
	fake_usual.present = 1;
	fake_once.text = "kernel=vmunix\nmenu.wait=3\n";
	fake_once.present = 1;
	check(load_volume() == EFI_SUCCESS, "menu.wait once", "loads");
	check(loader.wait_seconds == 3U && fake_once.present == 0 && loader.once_used == 1, "menu.wait once", "from zedonce.cfg");
	check(loader.notices[0] == 0 && loader.notices[1] == 0 && stall_calls == 0U, "menu.wait once", "no notice");

	/* A rejected zedonce.cfg: its first line on the first screen for ten seconds, both on the console. */
	reset(MODE_FULL);
	fake_usual.text = "kernel=vmunix\n";
	fake_usual.present = 1;
	fake_once.text = "kernel=vmunix\nx=a b\n";
	fake_once.present = 1;
	check(load_volume() == EFI_SUCCESS, "rejected once", "loads");
	check(stall_calls == 0U && loader.notice_seconds == 10U && loader.once_used == 0, "rejected once", "no hold yet");
	check(loader.notices[0] != 0 &&
	      strcmp(loader.notices[0], "zedonce.cfg rejected: invalid-character (line 2)") == 0, "rejected once", "the notice");
	check(loader.wait_seconds == 5U, "no menu.wait", "five seconds");
	console_flush(&loader);
	check(strstr(console_text, "zedonce.cfg: one parameter per line") != 0, "rejected once", "both lines on the console");

	/* The settings before stand in for a zedbsd.cfg that cannot be used. */
	reset(MODE_FULL);
	fake_usual.text = "junk line\n";
	fake_usual.present = 1;
	fake_backup.text = "kernel=vmunix\n";
	fake_backup.present = 1;
	check(load_volume() == EFI_SUCCESS, "backup", "loads");
	check(stall_calls == 0U && loader.notice_seconds == 10U, "backup", "no hold yet");
	check(loader.notices[0] == 0 && loader.notices[1] != 0 &&
	      strcmp(loader.notices[1], "zedbsd.cfg cannot be used. The settings before it are used.") == 0, "backup", "the notice");
}

/* What efi_main() does from the configuration to the logo; returns what show_logo() said. */
static int
draw_logo(
	const char *text,
	struct zbl6_framebuffer *framebuffer)
{
	struct zbl_uefi_framebuffer_mapping mapping;
	int usable;

	take_configuration(text);
	byte_copy(&unchanged, &config, sizeof(config));
	usable = framebuffer_from_gop(&gop, framebuffer, &mapping);
	check(usable == 1, "framebuffer", "usable");
	paint_picture();
	check(prepare_screen(&loader, &volume, &config, &gop, framebuffer, &mapping) == EFI_SUCCESS, "screen", "set");
	return show_logo(&loader, &volume, &config, framebuffer);
}

/* (e) logo=firmware keeps the firmware's picture: no file, no text, no mode change. */
static void
test_firmware_logo(void)
{
	struct zbl6_framebuffer framebuffer;
	struct zbl_uefi_framebuffer_mapping mapping;
	int shown;
	UINTN kept;

	/* A 640x480 screen without an EDID: the picture stays and nothing is asked for. */
	reset(MODE_VGA);
	fake_root.protocol.Open = fake_file_open;
	volume.root = &fake_root.protocol;
	kept = held_length;
	shown = draw_logo("kernel=vmunix\nkmsg=quiet\nlogo=firmware\n", &framebuffer);
	check(shown == 1, "firmware logo", "is the logo");
	check(file_opens == 0U, "firmware logo", "no file is opened");
	check(set_mode_calls == 0U && mode_info.HorizontalResolution == 640U, "firmware logo", "the mode stays");
	check(console_calls == 0U && held_length == kept, "firmware logo", "no text");
	check(memcmp(screen, before_screen, sizeof(screen)) == 0, "firmware logo", "the picture stays");

	/* With no wait the picture is left as it is. */
	loader.wait_seconds = 0U;
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	show_chosen(&loader, &volume, &config, &gop, &framebuffer, 1);
	check(memcmp(screen, before_screen, sizeof(screen)) == 0 && stall_calls == 0U, "firmware logo", "left with menu.wait=0");

	/* The first screen covers it, and the screen under the boot is black. */
	loader.wait_seconds = 1U;
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	show_chosen(&loader, &volume, &config, &gop, &framebuffer, 1);
	check(screen_is_black() && stall_calls == 50U, "firmware logo", "black after the first screen");

	/* A 1920x1080 screen of the splash's size is left alone too. */
	reset(MODE_FULL);
	shown = draw_logo("kernel=vmunix\nlogo=firmware\n", &framebuffer);
	check(shown == 1 && set_mode_calls == 0U && file_opens == 0U, "firmware logo 1080p", "no mode, no file");

	/* Text written over it: the screen under the boot is black. */
	reset(MODE_FULL);
	console_ascii(&loader, "warning\n");
	hold_screen(&loader, 1U);
	shown = draw_logo("kernel=vmunix\nkmsg=quiet\nlogo=firmware\n", &framebuffer);
	check(shown == 0 && file_opens == 0U, "text before", "no logo and no file");
	show_chosen(&loader, &volume, &config, &gop, &framebuffer, 1);
	check(screen_is_black(), "text before", "black");

	/* A file of another name is still opened and still asks for the splash's size. */
	reset(MODE_VGA);
	fake_root.protocol.Open = fake_file_open;
	volume.root = &fake_root.protocol;
	shown = draw_logo("kernel=vmunix\nlogo=logo.ppm\n", &framebuffer);
	check(shown == 0 && file_opens != 0U, "logo file", "is opened");
	check(set_mode_calls == 1U && mode_info.HorizontalResolution == 1920U, "logo file", "asks for 1920x1080");
}

/* Makes a screen of a size the three modes do not have current, without clearing it. */
static void
choose_size(
	uint32_t width,
	uint32_t height)
{
	mode_info.HorizontalResolution = width;
	mode_info.VerticalResolution = height;
	mode_info.PixelsPerScanLine = width;
	gop_mode.FrameBufferSize = (UINTN)width * height * 4U;
}

/* The record in the fake bootstrap block. */
static const struct zbl6_text_screen *
record_place(void)
{
	return (const struct zbl6_text_screen *)(const void *)(low_block + ZBL6_TEXT_SCREEN_OFFSET);
}

/* Writes the record into a cleared block, as efi_main() does before ExitBootServices. */
static void
write_record(
	const struct zbl6_framebuffer *framebuffer)
{
	memset(low_block, 0, sizeof(low_block));
	loader.text_record = 0;
	text_screen_record(&loader, (uint64_t)(uintptr_t)low_block, framebuffer);
}

/* Reports whether the block holds nothing, so that the HAL starts a screen of its own. */
static int
no_record(void)
{
	size_t index;

	for (index = 0; index < sizeof(low_block); index++) {
		if (low_block[index] != 0U)
			return 0;
	}
	return loader.text_record == 0;
}

/* Reports whether the HAL's early console takes the record on this framebuffer. */
static int
record_taken(
	const struct zbl6_framebuffer *framebuffer)
{
	struct drv_text_layout layout;
	struct zbl6_text_grid grid;

	if (!drv_text_layout_make(&layout, framebuffer->width, framebuffer->height) || !layout.gallant)
		return 0;
	grid.scale = layout.scale;
	grid.columns = layout.columns;
	grid.rows = layout.rows;
	grid.left = layout.left;
	grid.top = layout.top;
	return zbl6_text_screen_valid(record_place(), framebuffer, &grid);
}

/*
 * Reports whether the screen is white with every character of the record drawn
 * as the kernel draws it, but for the cells under the mark's picture, which
 * stay as they are.
 */
static int
record_drawn_is_screen(
	const struct zbl6_framebuffer *framebuffer)
{
	const struct zbl6_text_screen *record = record_place();
	struct drv_text_surface surface;
	struct drv_text_layout layout;
	uint16_t cell;
	size_t pixels;
	size_t at;
	unsigned row;
	unsigned column;
	unsigned x;
	unsigned y;

	(void)drv_text_layout_make(&layout, framebuffer->width, framebuffer->height);
	pixels = (size_t)framebuffer->stride * framebuffer->height;
	for (at = 0; at < pixels; at++)
		drawn_screen[at] = 0xffffffU;
	surface.pixels = drawn_screen;
	surface.width = framebuffer->width;
	surface.height = framebuffer->height;
	surface.stride = framebuffer->stride;
	surface.count = pixels;
	surface.rgbx = framebuffer->format == ZBL6_FRAMEBUFFER_RGBX8888;

	for (row = 0; row < record->rows; row++) {
		for (column = 0; column < record->columns; column++) {
			cell = record->text[row][column];
			if (cell != 0U) {
				cell |= CONSOLE_CELL;
				drv_text_draw(&surface, &layout, row, column, &cell, 1U, 0);
				continue;
			}
			for (y = 0; y < layout.cell_height; y++) {
				at = (size_t)(layout.top + row * layout.cell_height + y) * framebuffer->stride +
				     layout.left + column * layout.cell_width;
				for (x = 0; x < layout.cell_width; x++)
					drawn_screen[at + x] = screen[at + x];
			}
		}
	}
	return memcmp(drawn_screen, screen, pixels * 4U) == 0;
}

/* Reports whether a row of the record holds the text from its first column on, spaces after it. */
static int
record_row_is(
	unsigned row,
	unsigned first,
	const char *text)
{
	const struct zbl6_text_screen *record = record_place();
	size_t length = strlen(text);
	unsigned column;

	for (column = first; column < ZBL6_TEXT_SCREEN_COLUMNS; column++) {
		if (record->text[row][column] != (column - first < length ? (uint8_t)text[column - first] : ' '))
			return 0;
	}
	return 1;
}

/* Reports whether the columns of the row are cells under the mark. */
static int
record_row_under_mark(
	unsigned row)
{
	const struct zbl6_text_screen *record = record_place();
	unsigned column;

	/* The 76 pixel mark covers seven columns of 12 pixels, at either size. */
	for (column = 0; column < 7U; column++) {
		if (record->text[row][column] != 0U)
			return 0;
	}
	return record->text[row][7] != 0U;
}

/* A loud start on a screen of the current size, and the record its boot would carry. */
static void
record_start(
	const char *text,
	struct zbl6_framebuffer *framebuffer)
{
	(void)run_start(text, framebuffer);
	write_record(framebuffer);
}

/* (f) A loud boot under no logo leaves its text screen for the kernel. */
static void
test_record_written(void)
{
	struct zbl6_framebuffer framebuffer;
	const struct zbl6_text_screen *record = record_place();

	/* 1920x1080: the grid at (1920 - 960) / 2 and (1080 - 748) / 2. */
	reset(MODE_FULL);
	record_start(LOUD_TEXT, &framebuffer);
	check(loader.text_kept == 1 && !screen_is_black(), "record", "the screen stays");
	check(loader.text_record == record && record_taken(&framebuffer), "record", "the HAL takes it");
	check(record_drawn_is_screen(&framebuffer), "record", "the kernel draws the same screen");
	check(record->scale == 1U && record->columns == 80U && record->rows == 34U &&
	      record->left == 480U && record->top == 166U, "record", "its grid");
	check(record->framebuffer_base == (uint64_t)(uintptr_t)screen && record->width == 1920U &&
	      record->height == 1080U && record->stride == 1920U &&
	      record->format == ZBL6_FRAMEBUFFER_BGRX8888, "record", "its framebuffer");
	check(record->cursor_row == ROW_DOTS + 1U && record->cursor_column == 0U, "record", "the cursor under the dots");
	check(row_shows(screen, ROW_DOTS, ".....", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK), "record", "no cursor on the screen");
	check(record_row_is(ROW_DOTS, 0U, "....."), "record", "the dots");
	check(record_row_is(ROW_HINT, 0U, KEY_HINT), "record", "the keys");
	check(record_row_is(ROW_BOOT, 0U, "Boot device: disk0  File and args: /vmunix login=graphics"), "record", "what is started");
	check(record_row_under_mark(1U) && record_row_under_mark(2U) && record_row_under_mark(5U), "record", "the cells under the mark");
	check(record_row_is(0U, 0U, "") && record_row_is(6U, 0U, ""), "record", "spaces above and below the mark");

	/* 1920x1440: the characters at twice their size. */
	reset(MODE_FULL);
	choose_size(1920U, 1440U);
	record_start(LOUD_TEXT, &framebuffer);
	check(loader.text_kept == 1 && record_taken(&framebuffer), "record at 2x", "the HAL takes it");
	check(record->scale == 2U && record->rows == 32U && record->left == 0U && record->top == 16U, "record at 2x", "its grid");
	check(record_drawn_is_screen(&framebuffer), "record at 2x", "the kernel draws the same screen");
	check(record_row_under_mark(5U), "record at 2x", "the cells under the mark");

	/* A boot that stops after the record is written takes it back. */
	reset(MODE_FULL);
	record_start(LOUD_TEXT, &framebuffer);
	{
		struct sigaction action;
		struct sigaction previous;

		memset(&action, 0, sizeof(action));
		action.sa_handler = on_halt;
		action.sa_flags = SA_NODEFER;
		sigaction(SIGSEGV, &action, &previous);
		if (sigsetjmp(halted, 1) == 0)
			fail_boot_allocations(&loader, "ExitBootServices", EFI_DEVICE_ERROR, 0, 0, 0, 0, 0, 0, 0);
		sigaction(SIGSEGV, &previous, 0);
	}
	check(no_record(), "stopped boot", "no record is left");
}

/* A case whose boot keeps the old behaviour: the screen is not kept and no record is written. */
static void
check_no_record(
	const struct zbl6_framebuffer *framebuffer,
	const char *name)
{
	write_record(framebuffer);
	check(loader.text_kept == 0, name, "the screen is not kept");
	check(no_record(), name, "no record");
}

/* (g) Every boot that does not show the kernel's messages over the loader's text starts as before. */
static void
test_record_not_written(void)
{
	struct zbl6_framebuffer framebuffer;
	struct zbl_uefi_framebuffer_mapping mapping;

	reset(MODE_FULL);
	(void)run_start(BASE_TEXT, &framebuffer);
	check_no_record(&framebuffer, "kmsg=quiet");
	check(screen_is_black(), "kmsg=quiet", "black");

	reset(MODE_FULL);
	(void)run_start("kernel=vmunix\nlogo=firmware\n", &framebuffer);
	check_no_record(&framebuffer, "logo=firmware");
	check(screen_is_black(), "logo=firmware", "black");

	reset(MODE_FULL);
	fake_root.protocol.Open = fake_file_open;
	volume.root = &fake_root.protocol;
	(void)run_start("kernel=vmunix\nlogo=logo.ppm\n", &framebuffer);
	check_no_record(&framebuffer, "logo file");
	check(screen_is_black(), "logo file", "black");

	/* kmsg=console where the screen is not kept writes on the firmware's console. */
	reset(MODE_VGA);
	(void)run_start("kernel=vmunix\nkmsg=console\n", &framebuffer);
	check_no_record(&framebuffer, "kmsg=console on 640x480");
	check(console_calls != 0U && screen_is_black(), "kmsg=console on 640x480", "black, then the text");

	reset(MODE_FULL);
	loader.wait_seconds = 0U;
	(void)run_start("kernel=vmunix\nkmsg=console\n", &framebuffer);
	check_no_record(&framebuffer, "kmsg=console without a first screen");
	check(console_calls != 0U, "kmsg=console without a first screen", "the text is written");

	reset(MODE_FULL);
	(void)run_start("kernel=vmunix\nkmsg=console\nlogo=firmware\n", &framebuffer);
	check_no_record(&framebuffer, "kmsg=console and a logo");

	/* No wait, no first screen, no text on the display. */
	reset(MODE_FULL);
	loader.wait_seconds = 0U;
	paint_picture();
	(void)run_start(LOUD_TEXT, &framebuffer);
	check_no_record(&framebuffer, "no screen");
	check(screen_is_black(), "no screen", "black");

	/* 640x480 and 1024x500 take less than 80 columns and 24 rows. */
	reset(MODE_VGA);
	(void)run_start(LOUD_TEXT, &framebuffer);
	check_no_record(&framebuffer, "640x480");
	check(screen_is_black(), "640x480", "black");

	reset(MODE_FULL);
	choose_size(1024U, 500U);
	(void)run_start(LOUD_TEXT, &framebuffer);
	check_no_record(&framebuffer, "1024x500");
	check(screen_is_black(), "1024x500", "black");

	/* No framebuffer for the kernel. */
	reset(MODE_FULL);
	take_configuration(LOUD_TEXT);
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	show_chosen(&loader, &volume, &config, &gop, &framebuffer, 0);
	check_no_record(&framebuffer, "no framebuffer");

	/* A mode set after the first screen cleared it. */
	reset(MODE_FULL);
	take_configuration(LOUD_TEXT);
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	take_configuration("kernel=vmunix\nvideo=640x480\n");
	check(prepare_screen(&loader, &volume, &config, &gop, &framebuffer, &mapping) == EFI_SUCCESS &&
	      set_mode_calls == 1U, "mode set", "set");
	check(zbl_uefi_text_view_screen() == 0, "mode set", "the text is gone");

	/* Text of the loader's own written over a kept screen. */
	reset(MODE_FULL);
	(void)run_start(LOUD_TEXT, &framebuffer);
	console_flush(&loader);
	console_ascii(&loader, "warning\n");
	write_record(&framebuffer);
	check(no_record(), "text written after", "no record");
}

/* Starts kmsg=console on 1920x1080 with the listed outputs, as efi_main() does. */
static void
kmsg_start(
	struct zbl6_framebuffer *framebuffer)
{
	reset(MODE_FULL);
	outputs_listed = 1;
	(void)run_start("kernel=vmunix\nkmsg=console\n", framebuffer);
}

/* Calls fail_status(), which stops the machine, and comes back. */
static void
stop_with_failure(void)
{
	struct sigaction action;
	struct sigaction previous;

	memset(&action, 0, sizeof(action));
	action.sa_handler = on_halt;
	action.sa_flags = SA_NODEFER;
	sigaction(SIGSEGV, &action, &previous);
	if (sigsetjmp(halted, 1) == 0)
		fail_status(&loader, "the step", EFI_DEVICE_ERROR);
	sigaction(SIGSEGV, &previous, 0);
}

/*
 * (h) kmsg=console writes the loader's text under its first screen and the
 * kernel goes on under it; the serial console the firmware writes to gets the
 * same words once.
 */
static void
test_console_screen(void)
{
	struct zbl6_framebuffer framebuffer;
	struct zbl_uefi_framebuffer_mapping mapping;
	const struct zbl6_text_screen *record = record_place();
	char text[128];
	const char *earlier;
	const char *reason;
	unsigned index;
	unsigned used;

	/* The text kept back, under the row of the dots. */
	kmsg_start(&framebuffer);
	check(loader.text_kept == 1 && loader.console_screen == 1 && console_calls == 0U, "console", "on the screen");
	check(row_shows(screen, ROW_DOTS, ".....", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK) &&
	      row_shows(screen, ROW_DOTS + 1U, "loader: starting the UEFI loader", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK),
	      "console", "under the first screen");
	check(strcmp(outputs[OUTPUT_SERIAL].text, "loader: starting the UEFI loader\r\n") == 0, "console", "the serial line once");
	check(outputs[OUTPUT_COMBINED].used == 0U && outputs[OUTPUT_SCREEN].used == 0U && outputs[OUTPUT_UNUSED].used == 0U,
	      "console", "no other output");
	check(pools_held() == 1U, "console", "one row's storage");
	write_record(&framebuffer);
	check(record_taken(&framebuffer) && record_drawn_is_screen(&framebuffer), "console", "the kernel draws the same screen");
	check(record_row_is(ROW_DOTS + 1U, 0U, "loader: starting the UEFI loader"), "console", "the record's text");
	check(record->cursor_row == ROW_DOTS + 2U && record->cursor_column == 0U, "console", "the record's cursor");

	/* A line longer than 80 columns goes on in the next row. */
	memset(text, 'a', 80U);
	memset(text + 80, 'b', 20U);
	strcpy(text + 100, "\n");
	console_ascii(&loader, text);
	text[80] = 0;
	check(row_shows(screen, ROW_DOTS + 2U, text, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK) &&
	      row_shows(screen, ROW_DOTS + 3U, "bbbbbbbbbbbbbbbbbbbb", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK),
	      "console", "wrapped");

	/*
	 * Forty more lines from row 12 on, after the kept one in row 11: the last
	 * belongs 51 rows down, 18 below the bottom row, 33, so the screen moved
	 * up 18 rows and its top row is what stood in row 18, the seventh line.
	 */
	kmsg_start(&framebuffer);
	for (index = 0; index < 40U; index++) {
		snprintf(text, sizeof(text), "line %02u\n", index);
		console_ascii(&loader, text);
	}
	check(row_shows(screen, 0U, "line 06", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK) &&
	      row_shows(screen, 1U, "line 07", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK) &&
	      row_shows(screen, 33U, "line 39", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK),
	      "console", "scrolled, without the mark");
	/* The record is made of a screen with its bottom row free for the kernel. */
	write_record(&framebuffer);
	check(row_shows(screen, 0U, "line 07", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK) &&
	      row_shows(screen, 32U, "line 39", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK) &&
	      row_shows(screen, 33U, "", ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK),
	      "console scrolled", "a free row for the kernel");
	check(record_taken(&framebuffer) && record_drawn_is_screen(&framebuffer), "console scrolled", "the kernel draws the same screen");
	check(record->cursor_row == 33U && record->cursor_column == 0U, "console scrolled", "the record's cursor");

	/* A failure clears the screen and writes its rows again on the firmware's console, before the reason. */
	kmsg_start(&framebuffer);
	used = outputs[OUTPUT_SERIAL].used;
	stop_with_failure();
	earlier = strstr(console_text, "loader: starting the UEFI loader\r\n");
	reason = strstr(console_text, "the step: 0x8000000000000007");
	check(clear_calls == 1U && loader.console_screen == 0 && pools_held() == 0U, "console failure", "cleared");
	check(strstr(console_text, ".....\r\n") != 0 && earlier != 0 && reason != 0 && earlier < reason,
	      "console failure", "the rows, then the reason");
	check(outputs[OUTPUT_SERIAL].used == used, "console failure", "the serial line has it from the combined console");

	/* A firmware that cannot clear gets the reason on the screen. */
	kmsg_start(&framebuffer);
	text_output.ClearScreen = 0;
	stop_with_failure();
	check(console_calls == 0U && rows_holding("the step: 0x8000000000000007") == 1U, "failure without ClearScreen", "on the screen");
	check(strstr(outputs[OUTPUT_SERIAL].text, "the step: 0x8000000000000007") != 0, "failure without ClearScreen", "and the serial line");

	/* A screen that stops taking rows: the firmware's console takes over. */
	kmsg_start(&framebuffer);
	blt_fails = 1;
	console_ascii(&loader, "later\n");
	check(strcmp(console_text, "later\r\n") == 0 && loader.console_screen == 0 && pools_held() == 0U,
	      "console without Blt", "the firmware's console");
	write_record(&framebuffer);
	check(no_record(), "console without Blt", "no record");

	/* No storage for a row: as before kmsg=console went on the screen. */
	reset(MODE_FULL);
	take_configuration("kernel=vmunix\nkmsg=console\n");
	console_ascii(&loader, "loader: kept\n");
	(void)framebuffer_from_gop(&gop, &framebuffer, &mapping);
	(void)show_first_screen(&framebuffer, &mapping, &gop, 0U, 0);
	pool_refused = 1;
	show_chosen(&loader, &volume, &config, &gop, &framebuffer, 1);
	check(loader.text_kept == 0 && loader.console_screen == 0 && screen_is_black() &&
	      strcmp(console_text, "loader: kept\r\n") == 0, "no storage", "black, then the firmware's console");
}

static void
on_halt(
	int number)
{
	(void)number;
	siglongjmp(halted, 1);
}

/* (d) Text is kept until something needs it shown. */
static void
test_text(void)
{
	static char long_text[10001];
	struct sigaction action;
	struct sigaction previous;
	unsigned index;
	const char *first;
	const char *second;

	memset(&action, 0, sizeof(action));
	action.sa_handler = on_halt;
	action.sa_flags = SA_NODEFER;
	sigaction(SIGSEGV, &action, &previous);

	reset(MODE_FULL);
	console_ascii(&loader, "one\n");
	console_ascii(&loader, "two\n");
	check(console_calls == 0U, "kept", "nothing is written");
	console_flush(&loader);
	check(strcmp(console_text, "one\r\ntwo\r\n") == 0, "kept", "written in order");
	console_ascii(&loader, "three\n");
	check(strcmp(console_text, "one\r\ntwo\r\nthree\r\n") == 0, "kept", "then it flows");

	/* The oldest text goes first when the room runs out. */
	reset(MODE_FULL);
	for (index = 0; index < 10000U; index++)
		long_text[index] = (char)('A' + index % 23U);
	long_text[10000] = 0;
	console_ascii(&loader, long_text);
	console_flush(&loader);
	check(console_used == 8192U && memcmp(console_text, long_text + (10000U - 8192U), 8192U) == 0, "overflow", "the newest 8192 bytes");

	/* Held screens show the text, then keep again. */
	reset(MODE_FULL);
	console_ascii(&loader, "why\n");
	hold_screen(&loader, 2U);
	check(strcmp(console_text, "why\r\n") == 0 && stall_calls == 2U && stall_microseconds == 2000000U, "hold", "shown, then held");
	console_ascii(&loader, "after\n");
	check(strcmp(console_text, "why\r\n") == 0, "hold", "kept again");

	reset(MODE_FULL);
	loader.quiet_console = 0;
	hold_screen(&loader, 1U);
	console_ascii(&loader, "x");
	check(strcmp(console_text, "x") == 0, "hold while flowing", "still flows");

	/* A stopping failure shows the kept text first. */
	reset(MODE_FULL);
	console_ascii(&loader, "earlier\n");
	if (sigsetjmp(halted, 1) == 0)
		fail_status(&loader, "the step", EFI_DEVICE_ERROR);
	first = strstr(console_text, "earlier\r\n");
	second = strstr(console_text, "the step: 0x8000000000000007");
	check(first != 0 && second != 0 && first < second, "failure", "kept text, then the reason");

	/* A boot without a GOP writes as it goes. */
	reset(MODE_FULL);
	gop.Blt = 0;
	system_table.ConsoleInHandle = 0;
	if (sigsetjmp(halted, 1) == 0)
		(void)loader_efi_main((EFI_HANDLE)&volume, &system_table);
	first = strstr(console_text, "loader: starting the UEFI loader");
	second = strstr(console_text, "no GOP");
	check(first != 0 && second != 0, "no GOP boot", "text is shown");

	sigaction(SIGSEGV, &previous, 0);
}

int
main(void)
{
	(void)setvbuf(stdout, 0, _IONBF, 0);

	boot_services.AllocatePool = fake_allocate_pool;
	boot_services.FreePool = fake_free_pool;
	boot_services.Stall = fake_stall;
	boot_services.LocateProtocol = fake_locate_protocol;
	boot_services.LocateHandleBuffer = fake_locate_handle_buffer;
	boot_services.HandleProtocol = fake_handle_protocol;
	text_output.OutputString = fake_output_string;
	text_output.ClearScreen = fake_clear_screen;
	system_table.ConOut = &text_output;
	system_table.BootServices = &boot_services;
	input_ex.ReadKeyStrokeEx = fake_read_key_ex;
	input_plain.ReadKeyStroke = fake_read_key_plain;

	test_wait();
	test_dots();
	test_modifiers();
	test_first_screen();
	test_loaded();
	test_firmware_logo();
	test_text();
	test_record_written();
	test_record_not_written();
	test_console_screen();

	printf("%u checks, %u failed\n", checks_made, checks_failed);
	if (checks_failed != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
