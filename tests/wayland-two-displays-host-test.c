/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the compositor showing two displays at once
 * (userland/desktop/wayland/heads.c and output-switch.c), with stand-ins
 * for the display thread and for a machine that lights an external display
 * beside its built-in panel only: the panel is refused as a second output
 * beside an external one.
 *
 * It checks that each way to two displays ends with the output on the
 * panel, a head on the external display and no display marked held back:
 * the panel turned on, and the mirror chosen, while the external display is
 * the only one shown; the compositor started on the external display; the
 * external display plugged in again.  It checks that the external display
 * alone can be chosen again, that a panel or a head that cannot be shown
 * leaves the other display showing the desktop and is tried again when the
 * user asks again (and not when only the light is kept), that a display
 * kept off under a closed lid stays off, and that displays without a panel
 * among them keep the output where it is.
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/compose.h"
#include "userland/desktop/wayland/displays.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The displays of the machine. */
#define TEST_PANEL		((VkDisplayKHR)(uintptr_t)0x11U)
#define TEST_EXTERNAL		((VkDisplayKHR)(uintptr_t)0x22U)
#define TEST_PANEL_NAME		"zedbsd-port-v1:pci:0000:00:02.0:edp:A"
#define TEST_EXTERNAL_NAME	"zedbsd-port-v1:pci:0000:00:02.0:dp:TC2"

/* The look at the displays a hotplug's signal asks for (output-switch.c). */
#define TEST_LOOK_FIRST		1U
#define TEST_LOOK_SIGNAL	2U

/* The most rounds of the follow one step needs. */
#define TEST_ROUNDS		8U

/* A display the machine has: its handle, its name, and whether it cannot be lit as the output or as a head. */
struct test_display {
	VkDisplayKHR handle;
	const char *name;
	int output_fails;
	int head_fails;
};

/* The displays connected now. */
static struct test_display displays[2];
static unsigned display_count;

/* The head asked for, how many were asked for, and how many outputs were opened. */
static unsigned heads_asked;
static unsigned outputs_opened;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void start(struct kwl_server *server, struct kwl_compose *compose, VkDisplayKHR display);
static void follow(struct kwl_server *server);
static void look(struct kwl_server *server, unsigned kind);
static const struct test_display *display_find(VkDisplayKHR display);
static int panel_named(const char *name);
static int head_refused(struct kwl_server *server, VkDisplayKHR display);
static VkDisplayKHR head_shown(struct kwl_compose *compose);
static int both_shown(struct kwl_compose *compose);

/* Stands in for the clock. */
uint64_t
kwl_milliseconds(void)
{
	return 1000U;
}

/* Stands in for the loop's wake: the check runs the follow itself. */
void
kwl_thread_wake(
	int descriptor)
{
	(void)descriptor;
}

/* Stands in for the reading of the displays connected. */
void
kwl_display_enumerate(
	struct kwl_server *server,
	struct kwl_display_list *list,
	kwl_display_fn *then,
	void *context)
{
	unsigned index;

	/* The displays connected now. */
	memset(list, 0, sizeof(*list));
	list->result = VK_SUCCESS;
	list->count = display_count;
	for (index = 0U; index < display_count; index++) {
		list->displays[index] = displays[index].handle;
		(void)snprintf(list->names[index], sizeof(list->names[index]), "%s", displays[index].name);
		list->widths[index] = 1920U;
		list->heights[index] = 1080U;
	}

	/* The reading goes on. */
	then(server, 0, context);
}

/* Stands in for the reading of one display. */
VkResult
kwl_compose_display_read(
	struct kwl_server *server,
	VkDisplayKHR display,
	uint32_t *width,
	uint32_t *height,
	uint32_t *refresh,
	char *name,
	size_t size)
{
	const struct test_display *found;

	/* Only one connected. */
	(void)server;
	found = display_find(display);
	if (found == NULL)
		return VK_ERROR_SURFACE_LOST_KHR;
	*width = 1920U;
	*height = 1080U;
	*refresh = 60000U;
	(void)snprintf(name, size, "%s", found->name);
	return VK_SUCCESS;
}

/* Stands in for a change of the display's state. */
int
kwl_display_busy(
	struct kwl_server *server)
{
	return (int)server->compose->display_busy;
}

/* Stands in for the wait for a change running: the steps run at once, so none runs. */
void
kwl_display_settle(
	struct kwl_server *server)
{
	(void)server;
}

/* Stands in for the beginning of a change. */
int
kwl_display_begin(
	struct kwl_server *server,
	kwl_display_fn *parked,
	void *context)
{
	/* One at a time. */
	if (server->compose->display_busy)
		return EBUSY;
	server->compose->display_busy = 1U;
	parked(server, 0, context);
	return 0;
}

/* Stands in for the end of a change. */
void
kwl_display_end(
	struct kwl_server *server)
{
	server->compose->display_busy = 0U;
}

/* Stands in for the output's close: its heads close with it. */
void
kwl_display_close(
	struct kwl_server *server,
	kwl_display_fn *then,
	void *context)
{
	struct kwl_head_rest rests[KWL_HEADS];
	unsigned count;

	/* The heads first, then the output. */
	if (server->compose->output_open)
		kwl_heads_close_all(server, rests, &count);
	server->compose->output_open = 0U;
	then(server, 0, context);
}

/* Stands in for the output's opening. */
void
kwl_display_open(
	struct kwl_server *server,
	kwl_display_fn *then,
	void *context)
{
	const struct test_display *found;
	struct kwl_compose *compose;

	/* Refused by a display gone or one that cannot be lit. */
	compose = server->compose;
	found = display_find(compose->display);
	if (found == NULL || found->output_fails) {
		then(server, EIO, context);
		return;
	}

	/* Open: the heads are owed. */
	outputs_opened++;
	compose->output_open = 1U;
	compose->heads_stale = 1U;
	kwl_output_follow_later(server);
	then(server, 0, context);
}

/* Stands in for the display thread's part of the heads: the machine's rule. */
void
kwl_display_heads(
	struct kwl_server *server,
	struct kwl_head_rest *rests,
	unsigned rest_count,
	struct kwl_head_opening *opens,
	unsigned open_count,
	kwl_display_fn *then,
	void *context)
{
	unsigned index;
	int refused;

	/* Each head asked for, lit or refused. */
	(void)rests;
	(void)rest_count;
	for (index = 0U; index < open_count; index++) {
		heads_asked++;
		opens[index].width = 1920U;
		opens[index].height = 1080U;
		opens[index].refresh = 60000U;
		opens[index].error = 0;
		refused = head_refused(server, opens[index].display);
		if (refused)
			opens[index].error = EIO;
	}

	/* The heads go on. */
	then(server, 0, context);
}

/* Stands in for the scale chosen for a head: a pixel for a unit. */
void
kwl_output_scale_head(
	struct kwl_server *server,
	struct kwl_head *head)
{
	(void)server;
	head->scale120 = KWL_SCALE_ONE;
	head->width = head->pixel_width;
	head->height = head->pixel_height;
}

/* Stands in for a semaphore. */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateSemaphore(
	VkDevice device,
	const VkSemaphoreCreateInfo *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkSemaphore *pSemaphore)
{
	(void)device;
	(void)pCreateInfo;
	(void)pAllocator;
	*pSemaphore = (VkSemaphore)(uintptr_t)0x99U;
	return VK_SUCCESS;
}

/* Stands in for a semaphore's end. */
VKAPI_ATTR void VKAPI_CALL
vkDestroySemaphore(
	VkDevice device,
	VkSemaphore semaphore,
	const VkAllocationCallbacks *pAllocator)
{
	(void)device;
	(void)semaphore;
	(void)pAllocator;
}

/* Stands in for the closing of a head's surface. */
void
vkdemo_display_close(
	VkInstance instance,
	VkDevice device,
	struct vkdemo_display *display)
{
	(void)instance;
	(void)device;
	(void)display;
}

/* Stands in for the giving back of a display. */
void
kwl_os_display_release(
	struct kwl_server *server,
	VkPhysicalDevice physical,
	VkDisplayKHR display)
{
	(void)server;
	(void)physical;
	(void)display;
}

/* Stands in for the file I/O thread: the choice is not written here. */
int
kwl_io_file_submit(
	struct kwl_server *server,
	struct kwl_lane_job *job,
	const struct kwl_lane_ops *ops,
	uint64_t key)
{
	(void)server;
	(void)ops;
	(void)key;
	free(job);
	return 0;
}

/* The parts of the compositor that hear of a change; the check looks at the displays alone. */
void kwl_compose_park(struct kwl_server *server) { (void)server; }
void kwl_compose_unpark(struct kwl_server *server) { (void)server; }
void kwl_device_wait_idle(struct kwl_compose *compose) { (void)compose; }
void kwl_displays_tell(struct kwl_server *server) { (void)server; }
void kwl_outputs_changed(struct kwl_server *server) { (void)server; }
void kwl_input_geometry(struct kwl_server *server) { (void)server; }
void kwl_cursor_images_rescale(struct kwl_server *server) { (void)server; }
void kwl_glass_output_resized(struct kwl_server *server) { (void)server; }
void kwl_key_view_refit(void) { }
void kwl_admin_ask_refit(void) { }
void kwl_confirm_ask_refit(void) { }

/* Stands in for the images the render thread holds. */
void
kwl_compose_forget(
	struct kwl_server *server,
	unsigned output,
	unsigned heads_mask)
{
	(void)server;
	(void)output;
	(void)heads_mask;
}

/* Stands in for a wl_output global's coming. */
void
kwl_output_global_add(
	struct kwl_server *server,
	uint32_t name)
{
	(void)server;
	(void)name;
}

/* Stands in for a wl_output global's going. */
void
kwl_output_global_remove(
	struct kwl_server *server,
	uint32_t name)
{
	(void)server;
	(void)name;
}

/* Stands in for the pointer's warp. */
void
kwl_pointer_warp(
	struct kwl_server *server,
	const struct kwl_plane_rect *outputs,
	kwl_cursor_box_move_fn *move,
	const void *context)
{
	(void)server;
	(void)outputs;
	(void)move;
	(void)context;
}

/* Stands in for the docked windows' retreat. */
void
kwl_glass_leave_quiet(
	struct kwl_server *server,
	unsigned output,
	const char *why)
{
	(void)server;
	(void)output;
	(void)why;
}

/* Stands in for the arranged windows' retreat. */
void
kwl_arrange_end_all(
	struct kwl_server *server,
	unsigned output,
	const char *why)
{
	(void)server;
	(void)output;
	(void)why;
}

/* Stands in for the bar's popups' retreat. */
void
kwl_bar_popups_dismiss_output(
	struct kwl_server *server,
	unsigned output,
	const char *why)
{
	(void)server;
	(void)output;
	(void)why;
}

/* Stands in for the end of a resolution's trial: none runs. */
int
kwl_output_resolution_revert(
	struct kwl_server *server,
	const char *key)
{
	(void)server;
	(void)key;
	return ENOENT;
}

/* Stands in for the answer of a held result. */
void
kwl_displays_move_settled(
	struct kwl_server *server,
	int failed)
{
	(void)server;
	(void)failed;
}

/* Counts one check. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL %s\n", name);
}

/* Makes the compositor in window mode with the output open on a display, both displays connected and lit when asked. */
static void
start(
	struct kwl_server *server,
	struct kwl_compose *compose,
	VkDisplayKHR display)
{
	/* The machine. */
	memset(displays, 0, sizeof(displays));
	displays[0].handle = TEST_PANEL;
	displays[0].name = TEST_PANEL_NAME;
	displays[1].handle = TEST_EXTERNAL;
	displays[1].name = TEST_EXTERNAL_NAME;
	display_count = 2U;

	/* The compositor. */
	memset(server, 0, sizeof(*server));
	memset(compose, 0, sizeof(*compose));
	server->compose = compose;
	server->windowed = 1;
	server->wake[1] = -1;
	kwl_displays_config_init(&compose->config);
	compose->config_loaded = 1U;
	compose->display = display;
	compose->boot_display = display;
	(void)snprintf(compose->display_name, sizeof(compose->display_name), "%s", display_find(display)->name);
	kwl_output_size_set(server, 1920U, 1080U, KWL_ROTATE_0, KWL_SCALE_ONE);
	compose->output_open = 1U;
}

/* Runs the follow of the displays until none is owed. */
static void
follow(
	struct kwl_server *server)
{
	unsigned round;

	/* Each round an event left owed. */
	for (round = 0U; round < TEST_ROUNDS && server->compose->follow_pending; round++)
		kwl_output_follow(server);
	check(!server->compose->follow_pending, "the follow of the displays comes to an end");
}

/* Looks at the displays as after the first fence or a hotplug. */
static void
look(
	struct kwl_server *server,
	unsigned kind)
{
	server->compose->follow_look = kind;
	server->compose->follow_pending = 1U;
	follow(server);
}

/* Finds a display connected now, or NULL. */
static const struct test_display *
display_find(
	VkDisplayKHR display)
{
	unsigned index;

	/* Each one. */
	for (index = 0U; index < display_count; index++) {
		if (displays[index].handle == display)
			return &displays[index];
	}

	/* Not connected. */
	return NULL;
}

/* Tells whether a name is a built-in panel's. */
static int
panel_named(
	const char *name)
{
	return strstr(name, ":edp:") != NULL;
}

/* Tells whether the machine refuses a display as a second output: beside anything but its panel, or one that cannot be lit. */
static int
head_refused(
	struct kwl_server *server,
	VkDisplayKHR display)
{
	const struct test_display *found;
	int panel;
	int has_panel;

	/* Not connected, or it cannot be lit. */
	found = display_find(display);
	if (found == NULL || found->head_fails)
		return 1;

	/* A machine with a panel lights a second output beside the panel only. */
	has_panel = panel_named(displays[0].name);
	panel = panel_named(server->compose->display_name);
	return has_panel && !panel;
}

/* Gives the display of the only head open, or none. */
static VkDisplayKHR
head_shown(
	struct kwl_compose *compose)
{
	VkDisplayKHR shown;
	unsigned index;

	/* Each head. */
	shown = VK_NULL_HANDLE;
	for (index = 0U; index < KWL_HEADS; index++) {
		if (compose->heads[index].open)
			shown = compose->heads[index].display;
	}
	return shown;
}

/* Tells whether the output is on the panel with a head on the external display, and nothing is held back. */
static int
both_shown(
	struct kwl_compose *compose)
{
	return compose->output_open && compose->display == TEST_PANEL && head_shown(compose) == TEST_EXTERNAL && compose->limited == 0U;
}

/*
 * Runs the checks.
 */
int
main(void)
{
	static struct kwl_server server;
	static struct kwl_compose compose;
	struct kwl_display_config wanted;
	unsigned asked;
	unsigned opened;
	int saved;
	int error;

	/* The external display alone (the panel turned off), as the choice's file keeps it. */
	start(&server, &compose, TEST_EXTERNAL);
	(void)kwl_displays_set_off(&compose.config, TEST_PANEL_NAME, 1U);
	(void)kwl_displays_set(&compose.config, TEST_EXTERNAL_NAME, 0, 0);
	look(&server, TEST_LOOK_FIRST);
	check(compose.display == TEST_EXTERNAL && head_shown(&compose) == VK_NULL_HANDLE, "the panel turned off stays off");

	/* The panel turned on: both displays, extended. */
	error = kwl_displays_set_shown(&server, TEST_PANEL_NAME, 1U, &saved);
	follow(&server);
	check(error == 0 && both_shown(&compose), "the panel turned on shows both displays");
	check(compose.heads[0].x == 1920 && compose.heads[0].y == 0, "the external display is placed beside the panel");
	wanted = compose.config;
	error = kwl_displays_apply(&server, &wanted, &saved);
	follow(&server);
	check(error == 0 && both_shown(&compose), "the choice as it is kept can be applied again");

	/* The panel turned off again: the external display alone. */
	error = kwl_displays_set_shown(&server, TEST_PANEL_NAME, 0U, &saved);
	follow(&server);
	check(error == 0 && compose.display == TEST_EXTERNAL && compose.output_open && head_shown(&compose) == VK_NULL_HANDLE, "the external display alone again");

	/* The mirror chosen with the panel turned off: both, mirrored; then extended: the panel is off again. */
	wanted = compose.config;
	wanted.mode = KWL_DISPLAYS_MIRROR;
	error = kwl_displays_apply(&server, &wanted, &saved);
	follow(&server);
	check(error == 0 && both_shown(&compose) && compose.config.mode == KWL_DISPLAYS_MIRROR, "the mirror shows both displays");
	wanted = compose.config;
	wanted.mode = KWL_DISPLAYS_EXTENDED;
	error = kwl_displays_apply(&server, &wanted, &saved);
	follow(&server);
	check(error == 0 && compose.display == TEST_EXTERNAL && head_shown(&compose) == VK_NULL_HANDLE, "extended again leaves the panel turned off");

	/* The places kept for both hold across the output's move. */
	(void)kwl_displays_set(&compose.config, TEST_PANEL_NAME, 1920, 0);
	(void)kwl_displays_set(&compose.config, TEST_EXTERNAL_NAME, 0, 0);
	error = kwl_displays_set_shown(&server, TEST_PANEL_NAME, 1U, &saved);
	follow(&server);
	check(both_shown(&compose) && compose.output_x == 1920 && compose.heads[0].x == 0, "both displays take the places kept for them");

	/* Started on the external display, both on, the mirror kept in the file. */
	start(&server, &compose, TEST_EXTERNAL);
	compose.config.mode = KWL_DISPLAYS_MIRROR;
	compose.display_mode = KWL_DISPLAYS_MIRROR;
	(void)snprintf(compose.config.anchor, sizeof(compose.config.anchor), "%s", TEST_EXTERNAL_NAME);
	look(&server, TEST_LOOK_FIRST);
	check(both_shown(&compose), "a start on the external display shows both");

	/* Started on the panel, right of the external display in the file. */
	start(&server, &compose, TEST_PANEL);
	(void)kwl_displays_set(&compose.config, TEST_PANEL_NAME, 1920, 0);
	(void)kwl_displays_set(&compose.config, TEST_EXTERNAL_NAME, 0, 0);
	look(&server, TEST_LOOK_FIRST);
	check(both_shown(&compose), "a start on the panel shows both");
	check(compose.output_x == 1920 && compose.heads[0].x == 0, "a start puts both at the places kept for them");

	/* The external display unplugged and plugged in again. */
	display_count = 1U;
	look(&server, TEST_LOOK_SIGNAL);
	check(compose.display == TEST_PANEL && compose.output_open && head_shown(&compose) == VK_NULL_HANDLE, "the external display unplugged leaves the panel");
	display_count = 2U;
	look(&server, TEST_LOOK_SIGNAL);
	check(both_shown(&compose), "the external display plugged in again shows both");

	/* The external display alone, unplugged (the panel shows, also turned off) and plugged in again. */
	(void)kwl_displays_set_shown(&server, TEST_PANEL_NAME, 0U, &saved);
	follow(&server);
	display_count = 1U;
	look(&server, TEST_LOOK_SIGNAL);
	check(compose.display == TEST_PANEL && compose.output_open, "the only display unplugged lights the panel");
	display_count = 2U;
	look(&server, TEST_LOOK_SIGNAL);
	check(compose.display == TEST_EXTERNAL && compose.output_open, "plugged in again it is alone again");

	/* A panel that cannot be lit: the external display keeps the desktop, and the panel is told as held back. */
	displays[0].output_fails = 1;
	(void)kwl_displays_set_shown(&server, TEST_PANEL_NAME, 1U, &saved);
	follow(&server);
	check(compose.display == TEST_EXTERNAL && compose.output_open && compose.output_lost == 0U, "a panel that cannot be lit leaves the external display");
	check(compose.limited == 1U, "the panel is told as held back");

	/* The light kept tries nothing again; the user's next choice does. */
	displays[0].output_fails = 0;
	opened = outputs_opened;
	asked = heads_asked;
	wanted = compose.config;
	(void)kwl_displays_apply(&server, &wanted, &saved);
	follow(&server);
	check(opened == outputs_opened && asked == heads_asked && compose.limited == 1U, "the light kept tries no refused display again");
	wanted.mode = KWL_DISPLAYS_MIRROR;
	(void)kwl_displays_apply(&server, &wanted, &saved);
	follow(&server);
	check(both_shown(&compose), "the next choice of the user tries the panel again");

	/* A head that cannot be lit: the panel keeps the desktop, and the external display alone can still be chosen. */
	start(&server, &compose, TEST_PANEL);
	displays[1].head_fails = 1;
	look(&server, TEST_LOOK_FIRST);
	check(compose.display == TEST_PANEL && compose.output_open && compose.limited == 2U, "a head that cannot be lit leaves the panel");
	error = kwl_displays_set_shown(&server, TEST_PANEL_NAME, 0U, &saved);
	follow(&server);
	check(error == 0 && compose.display == TEST_EXTERNAL && compose.output_open, "the external display alone is still a choice");

	/* The panel kept off under a closed lid is not lit by a choice. */
	start(&server, &compose, TEST_EXTERNAL);
	compose.kept_off = TEST_PANEL;
	look(&server, TEST_LOOK_FIRST);
	wanted = compose.config;
	wanted.mode = KWL_DISPLAYS_MIRROR;
	(void)kwl_displays_apply(&server, &wanted, &saved);
	follow(&server);
	check(compose.display == TEST_EXTERNAL && head_shown(&compose) == VK_NULL_HANDLE && compose.limited == 0U, "a panel under a closed lid stays off");

	/* Displays none of which is named a panel: the output stays, and the other display is its head. */
	start(&server, &compose, TEST_EXTERNAL);
	displays[0].name = "Monitor one";
	displays[1].name = "Monitor two";
	(void)snprintf(compose.display_name, sizeof(compose.display_name), "%s", displays[1].name);
	look(&server, TEST_LOOK_FIRST);
	check(compose.display == TEST_EXTERNAL && head_shown(&compose) == TEST_PANEL, "without a panel the output stays where it is");
	wanted = compose.config;
	wanted.mode = KWL_DISPLAYS_MIRROR;
	(void)kwl_displays_apply(&server, &wanted, &saved);
	follow(&server);
	check(compose.display == TEST_EXTERNAL && head_shown(&compose) == TEST_PANEL && compose.limited == 0U, "a choice leaves the output there too");

	/* The result. */
	printf("wayland two displays: %u checks, %u failed\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}
