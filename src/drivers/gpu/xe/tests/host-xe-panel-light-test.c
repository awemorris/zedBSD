/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the panel's light while the desktop is shown on an external
 * output alone (display/bootfb.c, unchanged): the light goes off once no
 * lease holds the panel and an external output is lit, in either order of
 * the panel's release and the external output's lighting; it comes back
 * with the panel's next lease, with the end of the external output's lease
 * and with the close of the session that held it; a wake is followed by
 * the external output's next frame; and a machine without an external
 * output never has its light turned off.
 *
 * The native display, the light and the external outputs are stand-ins
 * that keep only what the light follows.  The functions bootfb.c calls and
 * this path does not reach are left undefined at the link.
 *
 * Build and run from the top of the tree:
 *
 *   cc -std=gnu99 -O1 -g -Wall -Wextra -Werror -DHAL_ARCH_AMD64 \
 *       -ffunction-sections -no-pie -Wl,--gc-sections \
 *       -Wl,--unresolved-symbols=ignore-all \
 *       -I include -I src -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-panel-light-test.c \
 *       src/drivers/gpu/xe/display/bootfb.c \
 *       -o build/tmp/host-xe-panel-light-test
 *   build/tmp/host-xe-panel-light-test
 */

#include "display/backlight.h"
#include "display/bootfb.h"
#include "display/native.h"
#include "display/outputs.h"
#include "session.h"

#include <drivers/gpu/gpu-display.h>
#include <kern/klog.h>
#include <kern/lock.h>
#include <kern/platform.h>

#include <uapi/errno.h>
#include <uapi/gpu-display.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The framebuffer the loader hands over, in the stolen memory. */
#define TEST_WIDTH	64U
#define TEST_HEIGHT	16U
#define TEST_PHYSICAL	0x10000000ULL
#define TEST_BYTES	(TEST_WIDTH * TEST_HEIGHT * 4U)

/* The display IDs of the panel and of the first external output. */
#define TEST_PANEL	1U
#define TEST_EXTERNAL	XE_OUTPUTS_FIRST_ID

/* The device under test, its outputs, and the display's operations. */
static struct xe_device test_device;
static struct xe_outputs test_outputs;
static const struct drv_gpu_display_ops *test_ops;

/* The two sessions; an external lease's holder and value. */
static int test_desktop;
static int test_other;
static void *external_owner;
static uint64_t external_lease;

/* The light as the hardware has it, the times it was turned, and its refusals still to come. */
static int light_on;
static unsigned light_changes;
static unsigned light_asked;
static unsigned light_refusals;

/* Nonzero while a sleep or a power off holds the light. */
static int light_held;

/* The text console: nonzero while it draws. */
static int text_on;

/* The memory behind the framebuffer's view. */
static uint8_t test_pixels[2U * 4096U] __attribute__((aligned(4096)));

/* How many checks ran and how many failed. */
static unsigned checks;
static unsigned failures;

static void check(int ok, const char *what);
static uint64_t claim(void *session, uint32_t display_id);
static int release(void *session, uint64_t lease);
static void present_external(uint64_t lease);
static void prepare(int outputs);

/* The kernel's logs, dropped. */
void
kern_logf(const char *format, ...)
{
	(void)format;
}

void
kern_logf_debug(enum kern_log_class log_class, const char *format, ...)
{
	(void)log_class;
	(void)format;
}

/* One thread: the locks do nothing. */
int
mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name)
{
	(void)mutex;
	(void)rank;
	(void)name;
	return 0;
}

void
mutex_lock(struct mutex *mutex)
{
	check(mutex->locked == 0U, "a mutex is not taken twice");
	mutex->locked = 1U;
}

void
mutex_unlock(struct mutex *mutex)
{
	mutex->locked = 0U;
}

/* The kernel's memory. */
void *
kern_calloc(size_t count, size_t size)
{
	return calloc(count, size);
}

void *
kern_malloc(size_t size)
{
	(void)size;
	return NULL;
}

void *
kern_memset(void *bytes, int value, size_t size)
{
	return memset(bytes, value, size);
}

/* The loader's framebuffer and its view. */
int
kern_boot_framebuffer(const char *prefix, struct kern_boot_framebuffer *framebuffer)
{
	(void)prefix;
	memset(framebuffer, 0, sizeof(*framebuffer));
	framebuffer->physical_base = TEST_PHYSICAL;
	framebuffer->size = TEST_BYTES;
	framebuffer->width = TEST_WIDTH;
	framebuffer->height = TEST_HEIGHT;
	framebuffer->pitch = TEST_WIDTH;
	framebuffer->format = KERN_BOOT_FRAMEBUFFER_BGRX8888;
	return 0;
}

int
kern_device_map(uint64_t physical, size_t bytes, unsigned attributes, void **result)
{
	(void)physical;
	(void)attributes;
	check(bytes <= sizeof(test_pixels), "the view fits the test's memory");
	*result = test_pixels;
	return 0;
}

/* The text console. */
void
kern_text_suspend(void)
{
	text_on = 0;
}

int
kern_text_resume(void)
{
	text_on = 1;
	return 0;
}

/* The device is awake. */
int
drv_xe_rpm_get(struct xe_rpm *rpm)
{
	(void)rpm;
	return 0;
}

void
drv_xe_rpm_put(struct xe_rpm *rpm)
{
	(void)rpm;
}

/* The native display: ready, lit, its power wanted on. */
int
drv_xe_native_init(struct xe_device *device, const struct xe_bootfb_layout *layout)
{
	(void)device;
	(void)layout;
	return 0;
}

int
drv_xe_native_wanted(const struct xe_device *device)
{
	(void)device;
	return 1;
}

int
drv_xe_native_ready(const struct xe_device *device)
{
	(void)device;
	return 1;
}

int
drv_xe_native_lit(struct xe_device *device)
{
	(void)device;
	return 1;
}

int
drv_xe_native_power_wanted(struct xe_device *device)
{
	(void)device;
	return 1;
}

int
drv_xe_native_wake(struct xe_device *device)
{
	(void)device;
	return 0;
}

uint32_t
drv_xe_native_refresh_millihz(const struct xe_device *device)
{
	(void)device;
	return 60000U;
}

int
drv_xe_display_held(const struct xe_device *device, unsigned bit)
{
	(void)device;
	if (bit == XE_HOLD_LIGHT)
		return light_held;
	return 0;
}

/* The rest of what the start, a claim and the end of a lease call: nothing the light follows. */
void
drv_xe_native_lease_start(struct xe_device *device)
{
	(void)device;
}

void
drv_xe_native_lease_end(struct xe_device *device)
{
	(void)device;
}

void
drv_xe_native_cursor_lock(struct xe_device *device)
{
	(void)device;
}

void
drv_xe_native_cursor_unlock(struct xe_device *device)
{
	(void)device;
}

void
drv_xe_native_refresh_init(struct xe_device *device, const struct xe_panel_sink *sink)
{
	(void)device;
	(void)sink;
}

void
drv_xe_overlay_claim(struct xe_device *device)
{
	(void)device;
}

void
drv_xe_overlay_lease_end(struct xe_device *device)
{
	(void)device;
}

void
drv_xe_cpu_flush(const volatile void *address, size_t bytes)
{
	(void)address;
	(void)bytes;
}

void
drv_xe_native_extent(const struct xe_device *device, uint32_t *width, uint32_t *height)
{
	(void)device;
	*width = TEST_WIDTH;
	*height = TEST_HEIGHT;
}

unsigned
drv_xe_native_refresh_count(const struct xe_device *device)
{
	(void)device;
	return 0U;
}

int
drv_xe_overlay_init(struct xe_device *device)
{
	(void)device;
	return ENOTSUP;
}

int
drv_xe_panel_size_mm(struct xe_device *device, unsigned pipe, uint32_t *width_mm, uint32_t *height_mm)
{
	(void)device;
	(void)pipe;
	(void)width_mm;
	(void)height_mm;
	return ENOENT;
}

int
drv_xe_backlight_init(struct xe_device *device, unsigned pipe)
{
	(void)device;
	(void)pipe;
	return 0;
}

int
drv_xe_outputs_init(struct xe_device *device)
{
	(void)device;
	return 0;
}

/* The light: a refusal leaves it as it was, and a hold answers without a write, as backlight.c does. */
int
drv_xe_backlight_power(struct xe_device *device, int on)
{
	(void)device;
	light_asked++;
	if (light_refusals != 0U) {
		light_refusals--;
		return EIO;
	}
	if (light_held == 0 && light_on != (on != 0)) {
		light_on = (on != 0);
		light_changes++;
	}
	return 0;
}

/* The external outputs: one lease, lit by its first frame. */
int
drv_xe_outputs_claim(struct xe_device *device, void *session, struct gpu_display_claim *request, uint64_t lease)
{
	(void)device;
	external_owner = session;
	external_lease = lease;
	request->lease = lease;
	return 0;
}

int
drv_xe_outputs_holds(struct xe_device *device, void *session, uint64_t lease)
{
	(void)device;
	return external_owner != NULL && external_owner == session && external_lease == lease;
}

uint32_t
drv_xe_outputs_count(const struct xe_device *device)
{
	return device->outputs != NULL ? 1U : 0U;
}

int
drv_xe_outputs_present(struct xe_device *device, void *session, struct xe_user_object *frame, struct gpu_display_present *request)
{
	(void)session;
	(void)frame;
	(void)request;
	device->outputs->lit = &device->outputs->output[0];
	return 0;
}

int
drv_xe_outputs_release(struct xe_device *device, void *session, const struct gpu_display_release *request)
{
	(void)session;
	(void)request;
	device->outputs->lit = NULL;
	external_owner = NULL;
	return 0;
}

void
drv_xe_outputs_session_close(struct xe_device *device, void *session)
{
	if (device->outputs == NULL || external_owner != session)
		return;
	device->outputs->lit = NULL;
	external_owner = NULL;
}

/* Runs the checks. */
int
main(void)
{
	uint64_t panel;
	uint64_t external;
	unsigned index;

	/* A machine with the panel alone: the light is never asked to go off. */
	prepare(0);
	panel = claim(&test_desktop, TEST_PANEL);
	check(text_on == 0, "panel alone: the console stops for the lease");
	check(release(&test_desktop, panel) == 0, "panel alone: the release");
	check(light_on == 1 && light_changes == 0U, "panel alone: the light stays on");
	check(text_on == 1, "panel alone: the console draws again");
	panel = claim(&test_desktop, TEST_PANEL);
	drv_xe_bootfb_session_close(&test_device, &test_desktop);
	check(light_on == 1 && light_changes == 0U && text_on == 1, "panel alone: a close leaves the light on");

	/* A machine with outputs of which none is lit is the same. */
	prepare(1);
	panel = claim(&test_desktop, TEST_PANEL);
	external = claim(&test_desktop, TEST_EXTERNAL);
	(void)release(&test_desktop, panel);
	check(light_on == 1, "a claimed output that is dark: the light stays on");
	(void)release(&test_desktop, external);
	check(light_on == 1 && light_changes == 0U, "no output was lit: the light was not touched");

	/* Both, then the panel let go, then taken again. */
	prepare(1);
	panel = claim(&test_desktop, TEST_PANEL);
	external = claim(&test_desktop, TEST_EXTERNAL);
	present_external(external);
	check(light_on == 1 && light_changes == 0U, "both displays: the light stays on");
	(void)release(&test_desktop, panel);
	check(light_on == 0, "the external output alone: the light is off");
	for (index = 0U; index < 3U; index++)
		present_external(external);
	check(light_changes == 1U && light_asked == 2U, "frames do not turn the light again");
	drv_xe_bootfb_session_close(&test_device, &test_other);
	check(light_on == 0, "another session's close leaves the light off");
	panel = claim(&test_desktop, TEST_PANEL);
	check(light_on == 1 && light_changes == 2U, "the panel's next lease: the light is on");

	/* The external output's end leaves the panel as it is; then both go. */
	(void)release(&test_desktop, external);
	(void)release(&test_desktop, panel);
	check(light_on == 1 && light_changes == 2U && text_on == 1, "both let go: the console can be seen");

	/* The other order: the panel let go before the external output is taken. */
	prepare(1);
	panel = claim(&test_desktop, TEST_PANEL);
	(void)release(&test_desktop, panel);
	external = claim(&test_desktop, TEST_EXTERNAL);
	check(light_on == 1, "the output is still dark: the light stays on");
	present_external(external);
	check(light_on == 0, "the output is lit: the light is off");
	(void)release(&test_desktop, external);
	check(light_on == 1, "the output let go: the console can be seen");

	/* A session that dies with the external output's lease. */
	external = claim(&test_desktop, TEST_EXTERNAL);
	present_external(external);
	check(light_on == 0, "the external output alone again");
	drv_xe_bootfb_session_close(&test_device, &test_desktop);
	check(light_on == 1, "the holder's close: the console can be seen");

	/* A wake lights the panel; the external output's next frame turns the light off again. */
	external = claim(&test_desktop, TEST_EXTERNAL);
	present_external(external);
	(void)drv_xe_bootfb_wake(&test_device);
	light_on = 1;
	light_held = 1;
	present_external(external);
	check(light_on == 1, "a held light is not turned");
	light_held = 0;
	present_external(external);
	check(light_on == 0, "a frame after the wake: the light is off");

	/* A light that does not come back is asked for again. */
	light_refusals = 1U;
	(void)release(&test_desktop, external);
	check(light_on == 0, "the light refused");
	drv_xe_bootfb_session_close(&test_device, &test_other);
	check(light_on == 1, "the next close asks again");

	/* A light that does not go off is asked once in a rest. */
	external = claim(&test_desktop, TEST_EXTERNAL);
	light_asked = 0U;
	light_refusals = 1U;
	for (index = 0U; index < 3U; index++)
		present_external(external);
	check(light_on == 1 && light_asked == 1U, "a refused off is not repeated at every frame");

	/* The result. */
	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	printf("PASS\n");
	return 0;
}

/* Counts a check and names one that does not hold. */
static void
check(int ok, const char *what)
{
	checks++;
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Claims a display and returns the lease. */
static uint64_t
claim(void *session, uint32_t display_id)
{
	struct gpu_display_claim request;
	int error;

	memset(&request, 0, sizeof(request));
	request.display_id = display_id;
	request.generation = 1U;
	error = test_ops->claim(&test_device, session, &request);
	check(error == 0, "a claim");
	return request.lease;
}

/* Releases a lease and returns the answer. */
static int
release(void *session, uint64_t lease)
{
	struct gpu_display_release request;

	memset(&request, 0, sizeof(request));
	request.lease = lease;
	return test_ops->release(&test_device, session, &request);
}

/* Presents a frame on the external output. */
static void
present_external(uint64_t lease)
{
	struct gpu_display_present request;
	int error;

	memset(&request, 0, sizeof(request));
	request.lease = lease;
	request.width = TEST_WIDTH;
	request.height = TEST_HEIGHT;
	error = test_ops->present(&test_device, &test_desktop, NULL, &request);
	check(error == 0, "a present on the external output");
}

/* Starts the display anew on a lit panel, with or without external outputs. */
static void
prepare(int outputs)
{
	struct drv_gpu_ops ops;
	int error;

	/* A device whose firmware lit one plane on the loader's framebuffer. */
	memset(&test_device, 0, sizeof(test_device));
	memset(&test_outputs, 0, sizeof(test_outputs));
	test_device.memory.stolen_bus_base = TEST_PHYSICAL;
	test_device.memory.stolen_bytes = 2U * TEST_BYTES;
	test_device.memory.plane_count = 1U;
	error = drv_xe_bootfb_init(&test_device);
	check(error == 0, "the display's start");
	if (outputs)
		test_device.outputs = &test_outputs;

	/* The display's operations, as the node calls them. */
	memset(&ops, 0, sizeof(ops));
	drv_xe_bootfb_bind_ops(&test_device, &ops);
	test_ops = ops.display;

	/* The light is on and the console draws, as the firmware and the boot left them. */
	external_owner = NULL;
	light_on = 1;
	light_changes = 0U;
	light_asked = 0U;
	light_refusals = 0U;
	light_held = 0;
	text_on = 1;
}
