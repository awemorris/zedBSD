/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the keys a Japanese keyboard adds, along the whole way of a
 * Remote Desktop key: the two clients' evdev-to-scancode tables, the server's
 * scancode-to-HID table and the compositor's scancode-to-evdev table (the
 * extended screen).  The extended keys come out as the same key on both ways
 * of the server.  Every other key is compared with the tables as they were
 * without those keys.  And the keys sent in place of those the desktop keeps
 * for itself.
 *
 * netdisp.c is included for its static table; the linker drops what the test
 * does not reach.  The terminal's tab keeps its whole table of operations,
 * whose few calls out of the file are stood in for at the end.
 */

#include "userland/desktop/wayland/netdisp.c"

#include "apps/terminal/common/mikuterm.h"
#include "apps/terminal/common/rdp-tab.h"
#include "userland/desktop/librdp/rdp.h"
#include "userland/desktop/rdp/rdp-client.h"
#include "userland/desktop/rdpd/rdpd.h"
#include "userland/desktop/terminal/terminal.h"

#include <stdio.h>
#include <string.h>

/* One key of the Japanese keyboard, as it must come through each table. */
struct japanese_key {
	const char *name;
	uint32_t evdev;		/* The key on the client. */
	uint16_t scancode;	/* What the client sends. */
	uint8_t usage;		/* What rdpd's input device reports. */
	uint32_t extended;	/* What the extended screen's compositor gets. */
};

/*
 * The six keys.  The half/full-width key's scancode 0x29 is the key left of
 * the digit 1, which a Japanese USB keyboard also reports as HID 0x35, so the
 * extended screen gets that key's evdev number, 41.
 */
static const struct japanese_key japanese_keys[] = {
	{ "Zenkaku/Hankaku", 85U, 0x29U, 0x35U, 41U },
	{ "Ro", 89U, 0x73U, 0x87U, 89U },
	{ "Henkan", 92U, 0x79U, 0x8AU, 92U },
	{ "Katakana/Hiragana", 93U, 0x70U, 0x88U, 93U },
	{ "Muhenkan", 94U, 0x7BU, 0x8BU, 94U },
	{ "Yen", 124U, 0x7DU, 0x89U, 124U }
};

/* The clients' extended keys, which the Japanese keys do not change. */
static const struct {
	uint32_t evdev;
	uint16_t scan;
} extended_keys[] = {
	{ 96U, 0x1CU }, { 97U, 0x1DU }, { 98U, 0x35U }, { 100U, 0x38U },
	{ 102U, 0x47U }, { 103U, 0x48U }, { 104U, 0x49U }, { 105U, 0x4BU },
	{ 106U, 0x4DU }, { 107U, 0x4FU }, { 108U, 0x50U }, { 109U, 0x51U },
	{ 110U, 0x52U }, { 111U, 0x53U }, { 125U, 0x5BU }, { 126U, 0x5CU },
	{ 127U, 0x5DU }
};

/*
 * Extended keys a user types with: the key on the client, what is sent, what
 * rdpd's input device reports, and the key the extended screen's compositor
 * gets, which is the one that usage means.
 */
static const struct japanese_key typed_extended_keys[] = {
	{ "Up", 103U, 0x48U, 0x52U, 103U },
	{ "Down", 108U, 0x50U, 0x51U, 108U },
	{ "Left", 105U, 0x4BU, 0x50U, 105U },
	{ "Right", 106U, 0x4DU, 0x4FU, 106U },
	{ "Home", 102U, 0x47U, 0x4AU, 102U },
	{ "End", 107U, 0x4FU, 0x4DU, 107U },
	{ "Page Up", 104U, 0x49U, 0x4BU, 104U },
	{ "Page Down", 109U, 0x51U, 0x4EU, 109U },
	{ "Insert", 110U, 0x52U, 0x49U, 110U },
	{ "Delete", 111U, 0x53U, 0x4CU, 111U },
	{ "Right Ctrl", 97U, 0x1DU, 0xE4U, 97U },
	{ "Right Alt", 100U, 0x38U, 0xE6U, 100U },
	{ "Keypad Enter", 96U, 0x1CU, 0x58U, 96U },
	{ "Menu", 127U, 0x5DU, 0x65U, 127U }
};

/* The HID usages of the scancodes 0x00 to 0x58, as they were. */
static const uint8_t base_usages[0x59] = {
	0x00U, 0x29U, 0x1EU, 0x1FU, 0x20U, 0x21U, 0x22U, 0x23U,
	0x24U, 0x25U, 0x26U, 0x27U, 0x2DU, 0x2EU, 0x2AU, 0x2BU,
	0x14U, 0x1AU, 0x08U, 0x15U, 0x17U, 0x1CU, 0x18U, 0x0CU,
	0x12U, 0x13U, 0x2FU, 0x30U, 0x28U, 0xE0U, 0x04U, 0x16U,
	0x07U, 0x09U, 0x0AU, 0x0BU, 0x0DU, 0x0EU, 0x0FU, 0x33U,
	0x34U, 0x35U, 0xE1U, 0x31U, 0x1DU, 0x1BU, 0x06U, 0x19U,
	0x05U, 0x11U, 0x10U, 0x36U, 0x37U, 0x38U, 0xE5U, 0x55U,
	0xE2U, 0x2CU, 0x39U, 0x3AU, 0x3BU, 0x3CU, 0x3DU, 0x3EU,
	0x3FU, 0x40U, 0x41U, 0x42U, 0x43U, 0x53U, 0x47U, 0x5FU,
	0x60U, 0x61U, 0x56U, 0x5CU, 0x5DU, 0x5EU, 0x57U, 0x59U,
	0x5AU, 0x5BU, 0x62U, 0x63U, 0x00U, 0x00U, 0x64U, 0x44U,
	0x45U
};

/* The extended scancodes rdpd knows, with their usages. */
static const struct {
	uint16_t scan;
	uint8_t usage;
	uint32_t evdev;
} extended_scancodes[] = {
	{ 0x1CU, 0x58U, 96U }, { 0x1DU, 0xE4U, 97U }, { 0x35U, 0x54U, 98U },
	{ 0x38U, 0xE6U, 100U }, { 0x47U, 0x4AU, 102U }, { 0x48U, 0x52U, 103U },
	{ 0x49U, 0x4BU, 104U }, { 0x4BU, 0x50U, 105U }, { 0x4DU, 0x4FU, 106U },
	{ 0x4FU, 0x4DU, 107U }, { 0x50U, 0x51U, 108U }, { 0x51U, 0x4EU, 109U },
	{ 0x52U, 0x49U, 110U }, { 0x53U, 0x4CU, 111U }, { 0x5BU, 0xE3U, 125U },
	{ 0x5CU, 0xE7U, 126U }, { 0x5DU, 0x65U, 127U }
};

#define COUNT(table)	(sizeof(table) / sizeof((table)[0]))

/* The number of checks that failed. */
static unsigned failures;

static void fail(const char *table, const char *what, uint32_t key, uint32_t got, uint32_t want);
static void test_japanese_keys(void);
static void test_extended_keys(void);
static void test_client_others(void);
static void test_server_others(void);
static void test_substitutes(void);

/*
 * Runs the checks and reports the result.
 */
int
main(
	void)
{
	/* The six keys through every table, the extended keys, then every other key. */
	test_japanese_keys();
	test_extended_keys();
	test_client_others();
	test_server_others();
	test_substitutes();

	/* The last line tells the result. */
	if (failures != 0U) {
		printf("rdp-keys: FAIL (%u)\n", failures);
		return 1;
	}


	/* Succeeded: every check held. */
	printf("rdp-keys: PASS\n");
	return 0;
}

/* Counts one failed check and, for the first ones, says which. */
static void
fail(
	const char *table,
	const char *what,
	uint32_t key,
	uint32_t got,
	uint32_t want)
{
	failures++;
	if (failures <= 40U)
		printf("FAIL %s: %s 0x%x: got 0x%x, want 0x%x\n", table, what, key, got, want);
}

/* Sends each Japanese key through both clients and both ways of the server. */
static void
test_japanese_keys(
	void)
{
	const struct japanese_key *key;
	uint16_t scan;
	uint16_t flags;
	uint32_t evdev;
	uint8_t usage;
	size_t index;
	int known;

	/* Each of the six keys through the four tables. */
	for (index = 0U; index < COUNT(japanese_keys); index++) {
		key = &japanese_keys[index];

		/* The Remote Desktop program's table. */
		scan = 0U;
		flags = 0xFFFFU;
		known = rdp_evdev_to_scancode(key->evdev, &scan, &flags);
		if (known != 1 || scan != key->scancode || flags != 0U)
			fail("rdp/input.c", key->name, key->evdev, scan, key->scancode);

		/* The terminal's table. */
		scan = 0U;
		flags = 0xFFFFU;
		known = rdp_tab_evdev_to_scancode(key->evdev, &scan, &flags);
		if (known != 1 || scan != key->scancode || flags != 0U)
			fail("rdp-tab.c", key->name, key->evdev, scan, key->scancode);

		/* rdpd's input device, the key pressed and released. */
		usage = rdpd_ps2_to_hid_usage(key->scancode, 0U);
		if (usage != key->usage)
			fail("rdpd/hid.c", key->name, key->scancode, usage, key->usage);

		/* A release reports the same usage. */
		usage = rdpd_ps2_to_hid_usage(key->scancode, RDP_KBD_FLAG_RELEASE);
		if (usage != key->usage)
			fail("rdpd/hid.c release", key->name, key->scancode, usage, key->usage);

		/* The extended screen's compositor. */
		evdev = ps2_to_evdev(key->scancode, 0U);
		if (evdev != key->extended)
			fail("netdisp.c", key->name, key->scancode, evdev, key->extended);
	}
}

/* Sends each extended key from both clients through both ways of the server. */
static void
test_extended_keys(
	void)
{
	static const uint16_t press_release[] = { 0U, RDP_KBD_FLAG_RELEASE };
	const struct japanese_key *key;
	uint16_t scan;
	uint16_t flags;
	uint16_t sent;
	uint32_t evdev;
	uint8_t usage;
	size_t index;
	size_t state;
	int known;

	/* Each extended key typed with. */
	for (index = 0U; index < COUNT(typed_extended_keys); index++) {
		key = &typed_extended_keys[index];

		/* Both clients send the scancode with the extended flag. */
		scan = 0U;
		flags = 0U;
		known = rdp_evdev_to_scancode(key->evdev, &scan, &flags);
		if (known != 1 || scan != key->scancode || flags != RDP_KBD_FLAG_EXTENDED)
			fail("rdp/input.c", key->name, key->evdev, scan, key->scancode);

		/* The terminal's tab sends it the same way. */
		scan = 0U;
		flags = 0U;
		known = rdp_tab_evdev_to_scancode(key->evdev, &scan, &flags);
		if (known != 1 || scan != key->scancode || flags != RDP_KBD_FLAG_EXTENDED)
			fail("rdp-tab.c", key->name, key->evdev, scan, key->scancode);

		/* Pressed and released, both ways of the server give that key. */
		for (state = 0U; state < COUNT(press_release); state++) {
			sent = (uint16_t)(RDP_KBD_FLAG_EXTENDED | press_release[state]);
			usage = rdpd_ps2_to_hid_usage(key->scancode, sent);
			if (usage != key->usage)
				fail("rdpd/hid.c", key->name, key->scancode, usage, key->usage);

			/* The extended screen gets the same key. */
			evdev = ps2_to_evdev(key->scancode, sent);
			if (evdev != key->extended)
				fail("netdisp.c", key->name, key->scancode, evdev, key->extended);
		}
	}
}

/* Compares every other evdev key of both clients with the tables as they were. */
static void
test_client_others(
	void)
{
	uint16_t scan;
	uint16_t flags;
	uint16_t want_scan;
	uint16_t want_flags;
	uint32_t code;
	size_t index;
	int want_known;
	int japanese;
	int known;
	int table;

	/* Every code the clients' tables can be asked. */
	for (code = 0U; code < 0x300U; code++) {
		/* The six keys are checked by themselves. */
		japanese = 0;
		for (index = 0U; index < COUNT(japanese_keys); index++) {
			if (japanese_keys[index].evdev == code)
				japanese = 1;
		}

		/* A new key is left to its own check. */
		if (japanese)
			continue;

		/* What the tables gave: the main block as its number, the extended keys, nothing else. */
		want_known = 0;
		want_scan = 0U;
		want_flags = 0U;
		if (code >= 1U && code <= 88U) {
			want_known = 1;
			want_scan = (uint16_t)code;
		}

		/* The extended keys keep their scancodes. */
		for (index = 0U; index < COUNT(extended_keys); index++) {
			if (extended_keys[index].evdev == code) {
				want_known = 1;
				want_scan = extended_keys[index].scan;
				want_flags = RDP_KBD_FLAG_EXTENDED;
			}
		}

		/* Both clients still give it. */
		for (table = 0; table < 2; table++) {
			scan = 0U;
			flags = 0U;
			if (table == 0)
				known = rdp_evdev_to_scancode(code, &scan, &flags);
			else
				known = rdp_tab_evdev_to_scancode(code, &scan, &flags);

			/* Either table answers, and answers the same. */
			if (known != want_known) {
				fail("client", "known", code, (uint32_t)known, (uint32_t)want_known);
			} else if (known != 0 && (scan != want_scan || flags != want_flags)) {
				fail("client", "scancode", code, scan, want_scan);
			}
		}
	}
}

/* Compares every other scancode of both server tables with the tables as they were. */
static void
test_server_others(
	void)
{
	/* The key flags of librdp, which rdpd passes on to both ways. */
	static const uint16_t flag_sets[] = {
		0U, RDP_KBD_FLAG_RELEASE, RDP_KBD_FLAG_EXTENDED,
		(uint16_t)(RDP_KBD_FLAG_EXTENDED | RDP_KBD_FLAG_RELEASE),
		RDP_KBD_FLAG_EXTENDED1
	};
	uint32_t code;
	uint32_t evdev;
	uint32_t want_evdev;
	uint8_t usage;
	uint8_t want_usage;
	uint16_t flags;
	size_t set;
	size_t index;
	int extended;
	int japanese;

	/* Every scancode both server tables can be asked. */
	for (code = 0U; code <= 0xFFFFU; code++) {
		/* The five scancodes that are new, without the extended flag. */
		japanese = 0;
		for (index = 0U; index < COUNT(japanese_keys); index++) {
			if (japanese_keys[index].scancode == code && code != 0x29U)
				japanese = 1;
		}

		/* With each set of key flags. */
		for (set = 0U; set < COUNT(flag_sets); set++) {
			flags = flag_sets[set];
			extended = 0;
			if ((flags & RDP_KBD_FLAG_EXTENDED) != 0U)
				extended = 1;

			/* What the two tables gave. */
			want_usage = 0U;
			want_evdev = 0U;
			if (!extended) {
				if (code < COUNT(base_usages))
					want_usage = base_usages[code];

				/* The base block's evdev number is its scancode. */
				if (code < 128U)
					want_evdev = code;
			} else {
				for (index = 0U; index < COUNT(extended_scancodes); index++) {
					if (extended_scancodes[index].scan == code) {
						want_usage = extended_scancodes[index].usage;
						want_evdev = extended_scancodes[index].evdev;
					}
				}
			}

			/* The new scancodes are checked by themselves. */
			if (japanese && !extended)
				continue;

			/* rdpd's table and the compositor's still give it. */
			usage = rdpd_ps2_to_hid_usage((uint16_t)code, flags);
			if (usage != want_usage)
				fail("rdpd/hid.c", "scancode", code, usage, want_usage);

			/* The compositor's table too. */
			evdev = ps2_to_evdev(code, flags);
			if (evdev != want_evdev)
				fail("netdisp.c", "scancode", code, evdev, want_evdev);
		}
	}
}

/* What the client sends in place of the keys the desktop keeps for itself. */
static void
test_substitutes(
	void)
{
	static const struct {
		const char *name;
		uint32_t evdev;
		int ctrl;
		int shift;
		unsigned count;
		struct rdp_key_step steps[RDP_KEY_STEPS_MAX];
	} substitutes[] = {
		{ "Alt+Home", 102U, 0, 0, 5U,
			{ { 0x1DU, 0x00U }, { 0x38U, 0x01U }, { 0x1DU, 0x01U }, { 0x5BU, 0x02U }, { 0x5BU, 0x03U } } },
		{ "Alt+PageUp", 104U, 0, 0, 2U,
			{ { 0x0FU, 0x00U }, { 0x0FU, 0x01U } } },
		{ "Alt+Shift+PageUp", 104U, 0, 1, 2U,
			{ { 0x0FU, 0x00U }, { 0x0FU, 0x01U } } },
		{ "Alt+PageDown", 109U, 0, 0, 4U,
			{ { 0x2AU, 0x00U }, { 0x0FU, 0x00U }, { 0x0FU, 0x01U }, { 0x2AU, 0x01U } } },
		{ "Alt+Delete", 111U, 0, 0, 2U,
			{ { 0x39U, 0x00U }, { 0x39U, 0x01U } } },
		{ "Ctrl+Alt+End", 107U, 1, 0, 2U,
			{ { 0x53U, 0x02U }, { 0x53U, 0x03U } } }
	};
	static const struct {
		const char *name;
		uint32_t evdev;
		int ctrl;
		int alt;
		int shift;
	} kept[] = {
		{ "Home without Alt", 102U, 0, 0, 0 },
		{ "Ctrl+Alt+Home", 102U, 1, 1, 0 },
		{ "Alt+Shift+Home", 102U, 0, 1, 1 },
		{ "Ctrl+Alt+PageUp", 104U, 1, 1, 0 },
		{ "Ctrl+Alt+PageDown", 109U, 1, 1, 0 },
		{ "Ctrl+Alt+Delete", 111U, 1, 1, 0 },
		{ "Alt+End without Ctrl", 107U, 0, 1, 0 },
		{ "Ctrl+End without Alt", 107U, 1, 0, 0 },
		{ "Alt+Tab", 15U, 0, 1, 0 },
		{ "Alt+A", 30U, 0, 1, 0 }
	};
	struct rdp_key_step steps[RDP_KEY_STEPS_MAX];
	unsigned count;
	unsigned step;
	size_t index;

	/* Each replaced key, all of its steps. */
	for (index = 0U; index < COUNT(substitutes); index++) {
		memset(steps, 0xFF, sizeof(steps));
		count = rdp_key_substitute(substitutes[index].evdev, substitutes[index].ctrl, 1, substitutes[index].shift, steps);
		if (count != substitutes[index].count) {
			fail("rdp/input.c steps", substitutes[index].name, substitutes[index].evdev, count, substitutes[index].count);
			continue;
		}

		/* Each step's scancode and flags. */
		for (step = 0U; step < count; step++) {
			if (steps[step].scancode != substitutes[index].steps[step].scancode)
				fail("rdp/input.c step scancode", substitutes[index].name, step, steps[step].scancode, substitutes[index].steps[step].scancode);

			/* The flags of the step. */
			if (steps[step].flags != substitutes[index].steps[step].flags)
				fail("rdp/input.c step flags", substitutes[index].name, step, steps[step].flags, substitutes[index].steps[step].flags);
		}
	}

	/* The keys that go as they are. */
	for (index = 0U; index < COUNT(kept); index++) {
		count = rdp_key_substitute(kept[index].evdev, kept[index].ctrl, kept[index].alt, kept[index].shift, steps);
		if (count != 0U)
			fail("rdp/input.c kept", kept[index].name, kept[index].evdev, count, 0U);
	}
}

/*
 * Stands in for the calls of the terminal's tab, which the key tables never
 * make.
 */
uint64_t
kl_clock_us(
	void)
{
	return 0U;
}

/*
 * Stands in for the end of a mutex.
 */
void
kl_mutex_destroy(
	struct kl_mutex *mutex)
{
	(void)mutex;
}

/*
 * Stands in for taking a mutex.
 */
void
kl_mutex_lock(
	struct kl_mutex *mutex)
{
	(void)mutex;
}

/*
 * Stands in for giving a mutex back.
 */
void
kl_mutex_unlock(
	struct kl_mutex *mutex)
{
	(void)mutex;
}

/*
 * Stands in for waking a worker.
 */
void
kl_socket_waker_ring(
	struct kl_socket_waker *waker)
{
	(void)waker;
}

/*
 * Stands in for closing a worker's waker.
 */
void
kl_socket_waker_close(
	struct kl_socket_waker *waker)
{
	(void)waker;
}

/*
 * Stands in for the terminal's log.
 */
void
mikuterm_log(
	const char *format,
	...)
{
	(void)format;
}

/*
 * Stands in for hiding the pointer over a tab.
 */
void
terminal_window_set_cursor_hidden(
	struct terminal_window *window,
	int hidden)
{
	(void)window;
	(void)hidden;
}
