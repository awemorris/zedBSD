/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check that userland/desktop/xserver/wayland.c records the
 * wl_keyboard.enter serial and passes it when setting clipboard and
 * primary selections.
 */

#include "userland/desktop/xserver/wayland.c"

#include <stdio.h>
#include <string.h>

/* Test counters for checks and failures. */
static unsigned test_checks;
static unsigned test_failures;

/* Dummy Wayland proxy objects returned by test stubs. */
static int dummy_data_source_a;
static int dummy_data_source_b;
static int dummy_primary_source_a;
static int dummy_primary_source_b;
static unsigned data_source_next;
static unsigned primary_source_next;

/* Observed calls to wl_data_device_set_selection and primary set_selection. */
static unsigned clipboard_set_calls;
static uint32_t clipboard_set_serial;
static unsigned primary_set_calls;
static uint32_t primary_set_serial;

static void check_int(long long got, long long want, const char *name);
static void reset_observations(void);

/* Stubs for Wayland clipboard and primary selection client calls. */
struct wl_data_source *
wl_data_device_manager_create_data_source(
	struct wl_data_device_manager *manager)
{
	void *source;

	(void)manager;
	source = &dummy_data_source_a;
	if ((data_source_next & 1U) != 0U)
		source = &dummy_data_source_b;
	data_source_next++;
	return (struct wl_data_source *)source;
}

int
wl_data_source_add_listener(
	struct wl_data_source *source,
	const struct wl_data_source_listener *listener,
	void *data)
{
	(void)source;
	(void)listener;
	(void)data;
	return 0;
}

void
wl_data_source_offer(
	struct wl_data_source *source,
	const char *mime_type)
{
	(void)source;
	(void)mime_type;
}

void
wl_data_source_destroy(
	struct wl_data_source *source)
{
	(void)source;
}

void
wl_data_device_set_selection(
	struct wl_data_device *device,
	struct wl_data_source *source,
	uint32_t serial)
{
	(void)device;
	(void)source;
	clipboard_set_calls++;
	clipboard_set_serial = serial;
}

struct zwp_primary_selection_source_v1 *
zwp_primary_selection_device_manager_v1_create_source(
	struct zwp_primary_selection_device_manager_v1 *manager)
{
	void *source;

	(void)manager;
	source = &dummy_primary_source_a;
	if ((primary_source_next & 1U) != 0U)
		source = &dummy_primary_source_b;
	primary_source_next++;
	return (struct zwp_primary_selection_source_v1 *)source;
}

int
zwp_primary_selection_source_v1_add_listener(
	struct zwp_primary_selection_source_v1 *source,
	const struct zwp_primary_selection_source_v1_listener *listener,
	void *data)
{
	(void)source;
	(void)listener;
	(void)data;
	return 0;
}

void
zwp_primary_selection_source_v1_offer(
	struct zwp_primary_selection_source_v1 *source,
	const char *mime_type)
{
	(void)source;
	(void)mime_type;
}

void
zwp_primary_selection_source_v1_destroy(
	struct zwp_primary_selection_source_v1 *source)
{
	(void)source;
}

void
zwp_primary_selection_device_v1_set_selection(
	struct zwp_primary_selection_device_v1 *device,
	struct zwp_primary_selection_source_v1 *source,
	uint32_t serial)
{
	(void)device;
	(void)source;
	primary_set_calls++;
	primary_set_serial = serial;
}

int
wl_display_flush(
	struct wl_display *display)
{
	(void)display;
	return 0;
}

int
main(void)
{
	struct x11_wayland wayland;
	struct wl_array keys;
	int dummy_manager;
	int dummy_device;
	int dummy_primary_manager;
	int dummy_primary_device;
	int dummy_display;
	int error;

	/* Initializes a minimal backend with clipboard and primary devices and no prior input. */
	memset(&wayland, 0, sizeof(wayland));
	memset(&keys, 0, sizeof(keys));
	wayland.display = (struct wl_display *)&dummy_display;
	wayland.data_manager = (struct wl_data_device_manager *)&dummy_manager;
	wayland.data_device = (struct wl_data_device *)&dummy_device;
	wayland.primary_manager = (struct zwp_primary_selection_device_manager_v1 *)&dummy_primary_manager;
	wayland.primary_device = (struct zwp_primary_selection_device_v1 *)&dummy_primary_device;

	/* 1. Focus enters before any button or key: selections must use the enter serial. */
	wayland_keyboard_enter(&wayland, NULL, 42U, NULL, &keys);
	reset_observations();
	error = wayland_clipboard_offer(&wayland, X11_SELECTION_CLIPBOARD, (const uint8_t *)"hello", 5U);
	check_int(error, 0, "clipboard after initial enter returns 0");
	check_int(clipboard_set_calls, 1, "clipboard set_selection called once");
	check_int(clipboard_set_serial, 42, "clipboard after initial enter carries enter serial");

	reset_observations();
	error = wayland_clipboard_offer(&wayland, X11_SELECTION_PRIMARY, (const uint8_t *)"world", 5U);
	check_int(error, 0, "primary after initial enter returns 0");
	check_int(primary_set_calls, 1, "primary set_selection called once");
	check_int(primary_set_serial, 42, "primary after initial enter carries enter serial");

	/* 2. After an older input serial, focus returns with a newer enter serial. */
	wayland_pointer_button(&wayland, NULL, 10U, 0U, WAYLAND_BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
	wayland_keyboard_enter(&wayland, NULL, 77U, NULL, &keys);

	reset_observations();
	error = wayland_clipboard_offer(&wayland, X11_SELECTION_CLIPBOARD, (const uint8_t *)"next", 4U);
	check_int(error, 0, "clipboard after refocus enter returns 0");
	check_int(clipboard_set_serial, 77, "clipboard after refocus enter carries new enter serial");

	reset_observations();
	error = wayland_clipboard_offer(&wayland, X11_SELECTION_PRIMARY, (const uint8_t *)"next", 4U);
	check_int(error, 0, "primary after refocus enter returns 0");
	check_int(primary_set_serial, 77, "primary after refocus enter carries new enter serial");

	/* Releases copies owned by the backend. */
	free(wayland.source_text);
	free(wayland.primary_source_text);

	/* Reports the test summary. */
	printf("xserver-selection-serial-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Reports that every check passed. */
	return 0;
}

/* Counts one integer comparison and prints a diagnostic on mismatch. */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	test_checks++;
	if (got != want) {
		test_failures++;
		printf("FAIL %s: got %lld want %lld\n", name, got, want);
	}
}

/* Clears recorded set_selection observations before a test step. */
static void
reset_observations(void)
{
	clipboard_set_calls = 0U;
	clipboard_set_serial = 0U;
	primary_set_calls = 0U;
	primary_set_serial = 0U;
}
