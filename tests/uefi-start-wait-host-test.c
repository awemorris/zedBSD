/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the UEFI loader's start hint and wait, and of logo=firmware,
 * which keeps the picture the firmware left on the screen.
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
#undef efi_main

/* The transition code the loader copies, which this test never runs. */
unsigned char zbl_transition_start[4];
unsigned char zbl_transition_quiet[4];
unsigned char zbl_transition_end[4];

/* The largest screen of the fake display and its pixels. */
#define SCREEN_PIXELS		(1920U * 1080U)

/* The colour of the hint's filled bar over black, and over a picture. */
#define HINT_FILL_BLACK		0x7fb2eaU
#define HINT_FILL_PICTURE	0x2f6fb7U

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
};

static const UINT32 mode_width[] = { 1920U, 640U, 639U };
static const UINT32 mode_height[] = { 1080U, 480U, 480U };

static uint32_t screen[SCREEN_PIXELS] __attribute__((aligned(4096)));
static uint32_t snapshot[SCREEN_PIXELS];
static unsigned snapshot_at;
static int snapshot_taken;
static uint32_t before_screen[SCREEN_PIXELS];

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

static char console_text[CONSOLE_BYTES];
static size_t console_used;
static unsigned console_calls;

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
	UINT32 *shift)
{
	unsigned index;

	for (index = 0; index < script_count; index++) {
		if (script[index].read == read) {
			*character = script[index].character;
			*shift = script[index].shift;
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

	(void)self;
	key_reads++;
	if (script_at(key_reads, &character, &shift)) {
		data->Key.ScanCode = 0U;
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

	(void)self;
	key_reads++;
	if (!script_at(key_reads, &character, &shift))
		return EFI_NOT_READY;
	key->ScanCode = 0U;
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
	(void)handle;
	(void)protocol;
	(void)interface;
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
	(void)search;
	(void)protocol;
	(void)key;
	(void)count;
	(void)handles;
	return EFI_NOT_FOUND;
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
	file_opens = 0;
	console_used = 0;
	console_calls = 0;
	console_text[0] = 0;
	held_start = 0;
	held_length = 0;

	memset(&loader, 0, sizeof(loader));
	loader.system = &system_table;
	loader.boot = &boot_services;
	loader.quiet_console = 1;
	loader.keys.input = &input_ex;
	loader.wait_seconds = 1;
	zbl_uefi_menu_keys_open(&loader.menu_keys, &loader.keys, &system_table);
}

static void
add_key(
	unsigned read,
	UINT32 shift)
{
	script[script_count].read = read;
	script[script_count].character = 'a';
	script[script_count].shift = shift;
	script_count++;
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

static size_t
count_colour(
	const uint32_t *pixels,
	uint32_t colour)
{
	size_t index;
	size_t count;

	count = 0;
	for (index = 0; index < SCREEN_PIXELS; index++) {
		if (pixels[index] == colour)
			count++;
	}
	return count;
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

/* Runs one start wait with the fake menu keys; reports what it returned. */
static int
run_wait(
	unsigned seconds,
	int shown,
	int on_picture)
{
	struct zbl_uefi_wait wait;

	zbl_uefi_wait_open(&wait, &boot_services, &loader.menu_keys);
	return zbl_uefi_start_wait(&wait, &gop, seconds, shown, on_picture);
}

/* (a) The wait's length and what ends it. */
static void
test_wait(void)
{
	int typed;
	unsigned reads[] = { 1U, 25U, 50U };
	unsigned index;

	reset(MODE_FULL);
	typed = run_wait(1U, 0, 0);
	check(typed == 0 && stall_calls == 50U && stall_microseconds == 1000000U, "wait 1 s", "50 stalls of 20 ms");

	reset(MODE_FULL);
	typed = run_wait(3U, 0, 0);
	check(typed == 0 && stall_calls == 150U && stall_microseconds == 3000000U, "wait 3 s", "150 stalls");

	reset(MODE_FULL);
	typed = run_wait(0U, 0, 0);
	check(typed == 0 && stall_calls == 0U, "wait 0 s", "no stall");

	for (index = 0; index < 3U; index++) {
		reset(MODE_FULL);
		add_key(reads[index], 0U);
		typed = run_wait(1U, 0, 0);
		check(typed == 1 && stall_calls == reads[index] - 1U, "plain key", "ends the wait at its read");
	}

	reset(MODE_FULL);
	hold_from = 1U;
	hold_shift = EFI_LEFT_SHIFT_PRESSED;
	typed = run_wait(1U, 0, 0);
	check(typed == 0 && stall_calls == 50U, "modifier alone", "waits to the end");

	/* A modifier seen earlier: a later plain key counts for nothing. */
	reset(MODE_FULL);
	hold_from = 5U;
	hold_shift = EFI_LEFT_CONTROL_PRESSED;
	add_key(10U, 0U);
	typed = run_wait(1U, 0, 0);
	check(typed == 0 && stall_calls == 50U, "modifier then key", "waits to the end");

	reset(MODE_FULL);
	add_key(10U, EFI_LEFT_SHIFT_PRESSED);
	typed = run_wait(1U, 0, 0);
	check(typed == 0 && stall_calls == 50U, "key with modifier", "waits to the end");

	/* Many keys at once: the modified ones are eaten without lengthening the wait. */
	reset(MODE_FULL);
	burst_from = 1U;
	burst_count = 100U;
	burst_shift = EFI_LEFT_ALT_PRESSED;
	typed = run_wait(1U, 0, 0);
	check(typed == 0 && stall_calls == 50U && key_reads >= 100U, "burst", "waits one second");

	reset(MODE_FULL);
	burst_from = 3U;
	burst_count = 100U;
	typed = run_wait(1U, 0, 0);
	check(typed == 1 && stall_calls == 2U, "plain burst", "the first ends the wait");

	/* A firmware without the extended input. */
	reset(MODE_FULL);
	loader.keys.input = 0;
	system_table.ConIn = &input_plain;
	zbl_uefi_menu_keys_open(&loader.menu_keys, &loader.keys, &system_table);
	add_key(25U, 0U);
	typed = run_wait(1U, 0, 0);
	check(typed == 1 && stall_calls == 24U, "plain input", "its key ends the wait");

	reset(MODE_FULL);
	loader.keys.input = 0;
	system_table.ConIn = &input_plain;
	zbl_uefi_menu_keys_open(&loader.menu_keys, &loader.keys, &system_table);
	typed = run_wait(1U, 0, 0);
	check(typed == 0 && stall_calls == 50U, "plain input, no key", "waits to the end");
	system_table.ConIn = 0;
}

/* (b) The hint is drawn while waiting and taken away after. */
static void
test_hint(void)
{
	size_t early;
	size_t late;

	/* Over black. */
	reset(MODE_FULL);
	memcpy(before_screen, screen, sizeof(screen));
	snapshot_at = 25U;
	(void)run_wait(1U, 1, 0);
	check(snapshot_taken && memcmp(snapshot, before_screen, sizeof(screen)) != 0, "hint on black", "something is shown");
	check(count_colour(snapshot, HINT_FILL_BLACK) > 0U, "hint on black", "the bar fills");
	check(memcmp(screen, before_screen, sizeof(screen)) == 0, "hint on black", "the screen is as before");
	check(pools_held() == 0U && blt_bad == 0U && stall_calls == 50U, "hint on black", "nothing is left");

	/* The bar grows. */
	reset(MODE_FULL);
	snapshot_at = 10U;
	(void)run_wait(1U, 1, 0);
	early = count_colour(snapshot, HINT_FILL_BLACK);
	reset(MODE_FULL);
	snapshot_at = 40U;
	(void)run_wait(1U, 1, 0);
	late = count_colour(snapshot, HINT_FILL_BLACK);
	check(late > early && early > 0U, "bar", "grows");

	/* Over a picture. */
	reset(MODE_FULL);
	paint_picture();
	snapshot_at = 25U;
	(void)run_wait(1U, 1, 1);
	check(snapshot_taken && memcmp(snapshot, before_screen, sizeof(screen)) != 0, "hint on picture", "something is shown");
	check(count_colour(snapshot, HINT_FILL_PICTURE) > 0U, "hint on picture", "the picture's colours");
	check(memcmp(screen, before_screen, sizeof(screen)) == 0, "hint on picture", "the screen is as before");

	/* The smallest screen. */
	reset(MODE_VGA);
	paint_picture();
	(void)run_wait(1U, 1, 0);
	check(memcmp(screen, before_screen, sizeof(screen)) == 0 && blt_bad == 0U, "hint on 640x480", "stays on the screen");

	/* A key ends the wait with the hint taken away. */
	reset(MODE_FULL);
	paint_picture();
	add_key(25U, 0U);
	(void)run_wait(1U, 1, 0);
	check(memcmp(screen, before_screen, sizeof(screen)) == 0 && pools_held() == 0U, "hint and key", "the screen is as before");

	/* Failures of the pool and of Blt only take the hint away. */
	reset(MODE_FULL);
	paint_picture();
	pool_refused = 1;
	(void)run_wait(1U, 1, 0);
	check(stall_calls == 50U && memcmp(screen, before_screen, sizeof(screen)) == 0, "no pool", "waits without the hint");

	reset(MODE_FULL);
	paint_picture();
	blt_fails = 1;
	(void)run_wait(1U, 1, 0);
	check(stall_calls == 50U && pools_held() == 0U, "no Blt", "waits without the hint");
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

/* What efi_main() does from the keys to the notice. */
static unsigned
run_start(
	const char *text,
	int logo,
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
	typed = read_typed_keys(&loader);
	held = loader.keys.held;
	byte_copy(&unchanged, &config, sizeof(config));
	check(apply_boot_keys(&loader, &config, held) == EFI_SUCCESS, "keys", "apply");
	prepare_screen(&loader, &volume, &config, &gop, framebuffer, &mapping, held);
	if (logo)
		paint_picture();
	held = start_notice(&loader, &volume, &config, &unchanged, &gop, framebuffer, &mapping, held, typed, logo);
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
			(void)run_start(BASE_TEXT, 0, &framebuffer);
			text = config.parameter_record.text;
			check((strstr(text, "kmsg=console") != 0) == control, "modifiers", "kmsg");
			check((strstr(text, "kmsg=quiet") == 0) == control, "modifiers", "quiet");
			check(occurrences(text, "kmsg=console") <= 1U, "modifiers", "kmsg once");
			check((strstr(text, "login=console") != 0) == shift, "modifiers", "login");
			check(strcmp(config.kernel_path, alt ? "vmunix.old" : "vmunix") == 0, "modifiers", "kernel");
			check(mode_info.HorizontalResolution == (control ? 640U : 1920U), "modifiers", "mode");
			check(framebuffer.width == mode_info.HorizontalResolution, "modifiers", "framebuffer follows the mode");
			check(stall_calls == 50U, "modifiers", "the wait is one second");
			check(screen_is_black(), "modifiers", "no hint is left");
			check(occurrences(console_text, "Boot: kernel messages (Ctrl)") == (control ? 1U : 0U), "modifiers", "the notice once");
			check((console_calls != 0U) == control, "modifiers", "text flows with Ctrl only");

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
	 * look before it, reads 2 to 51 its fifty turns, read 52 the look after.
	 */
	reset(MODE_FULL);
	hold_from = 52U;
	hold_shift = EFI_LEFT_SHIFT_PRESSED;
	(void)run_start(BASE_TEXT, 0, &framebuffer);
	check(strstr(config.parameter_record.text, "login=console") != 0, "modifier at the end", "counts");

	/* Ctrl appearing on a screen already 640x480 still clears it. */
	reset(MODE_VGA);
	hold_from = 10U;
	hold_shift = EFI_LEFT_CONTROL_PRESSED;
	(void)run_start(BASE_TEXT, 1, &framebuffer);
	check(screen_is_black(), "Ctrl on 640x480", "the logo is cleared");
}

/* (c) When there is no wait, and when the text flows instead of the hint. */
static void
test_notice(void)
{
	struct zbl6_framebuffer framebuffer;
	struct zbl_uefi_framebuffer_mapping mapping;

	/* A usual boot: black screen, hint, nothing on the console. */
	reset(MODE_FULL);
	paint_picture();
	snapshot_at = 25U;
	(void)run_start(BASE_TEXT, 0, &framebuffer);
	check(console_calls == 0U, "usual boot", "no console call");
	check(snapshot_taken && count_colour(snapshot, HINT_FILL_BLACK) > 0U, "usual boot", "hint over black");
	check(screen_is_black() && stall_calls == 50U, "usual boot", "black after one second");

	/* The same over a logo, which is left as it was. */
	reset(MODE_FULL);
	snapshot_at = 25U;
	(void)run_start(BASE_TEXT, 1, &framebuffer);
	check(console_calls == 0U && memcmp(screen, before_screen, sizeof(screen)) == 0, "logo boot", "logo stays");
	check(count_colour(snapshot, HINT_FILL_PICTURE) > 0U, "logo boot", "hint over the logo");

	/* A plain key typed before the wait: no hint, no wait. */
	reset(MODE_FULL);
	add_key(1U, 0U);
	(void)run_start(BASE_TEXT, 0, &framebuffer);
	check(stall_calls == 0U && screen_is_black(), "key before", "no wait");

	/* With a modifier too, it is the modifier that counts. */
	reset(MODE_FULL);
	add_key(1U, 0U);
	hold_from = 2U;
	hold_shift = EFI_LEFT_SHIFT_PRESSED;
	(void)run_start(BASE_TEXT, 0, &framebuffer);
	check(stall_calls == 50U, "key and modifier before", "waits");

	reset(MODE_FULL);
	loader.wait_seconds = 0U;
	snapshot_at = 1U;
	(void)run_start(BASE_TEXT, 0, &framebuffer);
	check(stall_calls == 0U && console_calls == 0U, "menu.wait=0", "no wait");

	/* A screen too small for the pictures. */
	reset(MODE_SHORT);
	(void)run_start(BASE_TEXT, 0, &framebuffer);
	check(stall_calls == 0U, "639x480", "no wait");

	/* No GOP: nothing of the screen. */
	reset(MODE_FULL);
	loader.quiet_console = 0;
	take_configuration(BASE_TEXT);
	byte_copy(&unchanged, &config, sizeof(config));
	(void)start_notice(&loader, &volume, &config, &unchanged, 0, &framebuffer, &mapping, 0U, 0, 0);
	check(stall_calls == 0U && blt_calls == 0U, "no GOP", "no wait");

	/* kmsg=console and no logo: the text flows, no hint, still a wait. */
	reset(MODE_FULL);
	paint_picture();
	snapshot_at = 25U;
	(void)run_start("kernel=vmunix\nkmsg=console\n", 0, &framebuffer);
	check(stall_calls == 50U && console_calls != 0U, "kmsg=console", "flows and waits");
	check(memcmp(screen, before_screen, sizeof(screen)) == 0, "kmsg=console", "no hint");

	/* kmsg=console with a logo: the hint, and no text. */
	reset(MODE_FULL);
	snapshot_at = 25U;
	(void)run_start("kernel=vmunix\nkmsg=console\n", 1, &framebuffer);
	check(console_calls == 0U && count_colour(snapshot, HINT_FILL_PICTURE) > 0U, "kmsg=console and logo", "hint");

	/* The wait comes from the configuration that is booted. */
	reset(MODE_FULL);
	fake_usual.text = "kernel=vmunix\nmenu.wait=2\n";
	fake_usual.present = 1;
	fake_once.present = 0;
	fake_root.protocol.Open = fake_file_open;
	open_fake(&fake_once);
	memset(&volume, 0, sizeof(volume));
	volume.root = &fake_root.protocol;
	open_fake(&fake_usual);
	volume.config = &fake_usual.protocol;
	strcpy(volume.uuid, "1234-ABCD");
	loader.quiet_console = 1;
	check(load_selected_configuration(&loader, &volume, &config) == EFI_SUCCESS, "menu.wait", "loads");
	check(loader.wait_seconds == 2U, "menu.wait", "from zedbsd.cfg");

	reset(MODE_FULL);
	fake_once.text = "kernel=vmunix\nmenu.wait=3\n";
	fake_once.present = 1;
	open_fake(&fake_usual);
	volume.config = &fake_usual.protocol;
	check(load_selected_configuration(&loader, &volume, &config) == EFI_SUCCESS, "menu.wait once", "loads");
	check(loader.wait_seconds == 3U && fake_once.present == 0, "menu.wait once", "from zedonce.cfg");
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
	check(prepare_screen(&loader, &volume, &config, &gop, framebuffer, &mapping, 0U) == EFI_SUCCESS, "screen", "set");
	return show_logo(&loader, &volume, &config, framebuffer);
}

/* (e) logo=firmware keeps the firmware's picture: no file, no text, no mode change. */
static void
test_firmware_logo(void)
{
	struct zbl6_framebuffer framebuffer;
	int shown;
	UINTN kept;

	fake_root.protocol.Open = fake_file_open;
	memset(&volume, 0, sizeof(volume));
	volume.root = &fake_root.protocol;

	/* A 640x480 screen without an EDID: the picture stays and nothing is asked for. */
	reset(MODE_VGA);
	kept = held_length;
	snapshot_at = 25U;
	shown = draw_logo("kernel=vmunix\nkmsg=quiet\nlogo=firmware\n", &framebuffer);
	check(shown == 1, "firmware logo", "is the logo");
	check(file_opens == 0U, "firmware logo", "no file is opened");
	check(set_mode_calls == 0U && mode_info.HorizontalResolution == 640U, "firmware logo", "the mode stays");
	check(console_calls == 0U && held_length == kept, "firmware logo", "no text");
	check(memcmp(screen, before_screen, sizeof(screen)) == 0, "firmware logo", "the picture stays");
	(void)start_notice(&loader, &volume, &config, &unchanged, &gop, &framebuffer, 0, 0U, 0, shown);
	check(count_colour(snapshot, HINT_FILL_PICTURE) > 0U, "firmware logo", "hint over the picture");
	check(memcmp(screen, before_screen, sizeof(screen)) == 0, "firmware logo", "left after the hint");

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
	(void)start_notice(&loader, &volume, &config, &unchanged, &gop, &framebuffer, 0, 0U, 0, shown);
	check(screen_is_black(), "text before", "black");

	/* A file of another name is still opened and still asks for the splash's size. */
	reset(MODE_VGA);
	fake_usual.present = 0;
	shown = draw_logo("kernel=vmunix\nlogo=logo.ppm\n", &framebuffer);
	check(shown == 0 && file_opens != 0U, "logo file", "is opened");
	check(set_mode_calls == 1U && mode_info.HorizontalResolution == 1920U, "logo file", "asks for 1920x1080");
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
	system_table.ConOut = &text_output;
	system_table.BootServices = &boot_services;
	input_ex.ReadKeyStrokeEx = fake_read_key_ex;
	input_plain.ReadKeyStroke = fake_read_key_plain;

	test_wait();
	test_hint();
	test_modifiers();
	test_notice();
	test_firmware_logo();
	test_text();

	printf("%u checks, %u failed\n", checks_made, checks_failed);
	if (checks_failed != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
