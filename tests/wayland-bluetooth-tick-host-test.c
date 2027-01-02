/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what a change of the Bluetooth state draws again
 * (userland/desktop/wayland/bluetooth-shell.c's tick, with the bar's icon of
 * bluetooth-bar.c): the whole frame only when the icon changes, else the
 * system indicator's pages alone.  The backend and the popup's damage are
 * stubs.
 *
 * Built and run by tests/wayland-bluetooth-tick-host-test.sh.
 */

#include "userland/desktop/wayland/bluetooth-shell.c"
#include "userland/desktop/wayland/status-page.h"

#include <stdio.h>
#include <string.h>

/* What the next update reports, and what the backend then holds. */
static unsigned stub_changed;
static struct kl_backend_bluetooth_state stub_state;
static struct kl_backend_bluetooth_device stub_devices[4];
static size_t stub_device_count;

/* The popup's pages asked to be drawn again, as bits of enum kwl_status_page. */
static unsigned stub_pages;

/* The checks that failed. */
static unsigned test_failures;

/* The backend: a handle never read, the stubbed state and devices. */
struct kl_backend_bluetooth *kl_backend_bluetooth_open(void) { static int handle; return (struct kl_backend_bluetooth *)&handle; }
int kl_backend_bluetooth_update(struct kl_backend_bluetooth *bluetooth, unsigned *changed) { (void)bluetooth; *changed = stub_changed; return 0; }
void kl_backend_bluetooth_get_state(const struct kl_backend_bluetooth *bluetooth, struct kl_backend_bluetooth_state *state) { (void)bluetooth; *state = stub_state; }
size_t
kl_backend_bluetooth_get_devices(
	const struct kl_backend_bluetooth *bluetooth,
	struct kl_backend_bluetooth_device *devices,
	size_t capacity)
{
	(void)bluetooth;
	if (stub_device_count <= capacity)
		memcpy(devices, stub_devices, stub_device_count * sizeof(devices[0]));
	return stub_device_count;
}
void kl_backend_bluetooth_set_watching(struct kl_backend_bluetooth *bluetooth, unsigned on) { (void)bluetooth; (void)on; }
void kl_backend_bluetooth_set_scanning(struct kl_backend_bluetooth *bluetooth, unsigned on) { (void)bluetooth; (void)on; }

/* The server's parts the tick reaches. */
uint64_t kwl_milliseconds(void) { return 1000U; }
void kwl_bluetooth_ask_tick(struct kwl_server *server, unsigned reachable) { (void)server; (void)reachable; }
void kwl_status_panel_damage_page(struct kwl_server *server, enum kwl_status_page page) { (void)server; stub_pages |= 1U << page; }

/* Says one check. */
static void
check(int passed, const char *name)
{
	fprintf(stderr, "%s: %s\n", passed ? "ok" : "FAIL", name);
	if (!passed)
		test_failures++;
}

/* Runs one tick after a change of the kind, from a clean frame. */
static void
tick(struct kwl_server *server, unsigned changed)
{
	stub_changed = changed;
	stub_pages = 0U;
	server->dirty = 0;
	kwl_bluetooth_tick(server);
}

/* Runs the checks; returns 0 when all pass. */
int
main(void)
{
	static struct kwl_server server;
	const unsigned both = 1U << KWL_STATUS_CONTROLS | 1U << KWL_STATUS_BLUETOOTH;

	/* The service answers with the controller on: the icon comes. */
	stub_state.reachable = 1U;
	stub_state.state = KL_BACKEND_BT_ON;
	tick(&server, KL_BACKEND_BT_CHANGED_STATE);
	check(server.dirty != 0 && stub_pages == 0U, "the icon comes: the frame");

	/* A paired device not connected: the icon stays. */
	(void)snprintf(stub_devices[0].address, sizeof(stub_devices[0].address), "%s", "00:11:22:33:44:55");
	stub_devices[0].paired = 1U;
	stub_device_count = 1U;
	tick(&server, KL_BACKEND_BT_CHANGED_DEVICES);
	check(server.dirty == 0 && stub_pages == both, "a device listed: the popup alone");

	/* It connects: the icon has its dots. */
	stub_devices[0].connected = 1U;
	tick(&server, KL_BACKEND_BT_CHANGED_DEVICES);
	check(server.dirty != 0, "a device connects: the frame");

	/* Another appears: the dots stay. */
	stub_device_count = 2U;
	tick(&server, KL_BACKEND_BT_CHANGED_DEVICES);
	check(server.dirty == 0 && stub_pages == both, "another listed: the popup alone");

	/* Off: the icon is pale. */
	stub_state.state = KL_BACKEND_BT_OFF;
	tick(&server, KL_BACKEND_BT_CHANGED_STATE);
	check(server.dirty != 0, "turned off: the frame");

	/* Nothing changed: nothing drawn. */
	tick(&server, 0U);
	check(server.dirty == 0 && stub_pages == 0U, "nothing new: nothing drawn");

	if (test_failures != 0U) {
		fprintf(stderr, "wayland-bluetooth-tick: %u FAIL\n", test_failures);
		return 1;
	}
	fprintf(stderr, "wayland-bluetooth-tick: PASS\n");
	return 0;
}
