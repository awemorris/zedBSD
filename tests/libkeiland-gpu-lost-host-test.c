/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a libkeiland window that loses its GPU
 * (userland/desktop/libkeiland/ui/window.c and present.c).
 *
 * It checks that a frame failing with VK_ERROR_DEVICE_LOST (or failing
 * otherwise while the device is lost) closes Vulkan, switches the window
 * to shared memory and asks the application to draw again (EAGAIN), that
 * any other failure stays EIO with Vulkan kept, that a window without
 * wl_shm cannot switch, that a resize that finds the device lost goes to
 * shared memory too, that a Vulkan window that cannot be opened is shown
 * through shared memory, that the frames after the switch go through
 * shared memory (the desktop's surface told its parts), that a configure
 * which changed nothing makes a window that lost its GPU draw while a
 * healthy one is left alone.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/libkeiland/ui -Iapps/keiland/include \
 *    tests/libkeiland-gpu-lost-host-test.c userland/desktop/libkeiland/ui/chrome-none.c \
 *    -Wl,--unresolved-symbols=ignore-all -o <out> && <out>
 *
 * (Symbols of libraries that are not linked are never reached by the cases.)
 */

#include "userland/desktop/libkeiland/ui/window.c"

#include <stdlib.h>
#include <string.h>

/* The checks made and the checks that failed. */
static unsigned checks;
static unsigned failures;

/* What the stubs report and count. */
static VkResult stub_frame_result;
static VkResult stub_resize_result;
static unsigned stub_closes;
static unsigned stub_shm_presents;
static unsigned stub_desktop_frames;
static unsigned stub_lost_asks;
static int stub_lost_answer;

/* A window and the wl_shm it is given. */
static struct kl_window *window;
static int shm_object;

static void check(int condition, const char *name);
static void window_reset(void);
static void case_frame_lost(void);
static void case_frame_other_failure(void);
static void case_without_shm(void);
static void case_resize_lost(void);
static void case_open_falls_back(void);
static void case_frames_after_switch(void);
static void case_configure_nudge(void);

/*
 * The stubs of the presenter and of the protocol the window's own code
 * reaches; each notes itself.
 */
VkResult
keiui_present_frame(
	struct keiui_present *present,
	const uint32_t *pixels,
	size_t stride,
	const struct kl_rect *parts,
	unsigned count)
{
	(void)present;
	(void)pixels;
	(void)stride;
	(void)parts;
	(void)count;
	return stub_frame_result;
}

VkResult
keiui_present_resize(
	struct keiui_present *present,
	uint32_t width,
	uint32_t height)
{
	(void)present;
	(void)width;
	(void)height;
	return stub_resize_result;
}

void
keiui_present_close(
	struct keiui_present *present)
{
	/* Nothing is owned afterwards. */
	memset(present, 0, sizeof(*present));
	stub_closes++;
}

int
keiui_present_lost(
	struct keiui_present *present)
{
	(void)present;
	stub_lost_asks++;
	return stub_lost_answer;
}

int
keiui_shm_present(
	struct kl_window *window_given,
	const uint32_t *pixels,
	size_t stride)
{
	(void)window_given;
	(void)pixels;
	(void)stride;
	stub_shm_presents++;
	return 0;
}

void
keiui_desktop_frame(
	struct kl_desktop *desktop,
	const uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height,
	const struct kl_rect *parts,
	unsigned count)
{
	(void)desktop;
	(void)pixels;
	(void)stride;
	(void)width;
	(void)height;
	(void)parts;
	(void)count;
	stub_desktop_frames++;
}

VkResult
keiui_present_open(
	struct keiui_present *present,
	struct kl_window *window_given)
{
	(void)window_given;

	/* A device that failed in part: something was made. */
	present->instance = (VkInstance)(uintptr_t)0x10U;
	return VK_ERROR_INITIALIZATION_FAILED;
}

void
xdg_surface_ack_configure(
	struct xdg_surface *object,
	uint32_t serial)
{
	/* The protocol's request goes nowhere here. */
	(void)object;
	(void)serial;
}

/*
 * Counts a check and reports a failed one.
 */
static void
check(
	int condition,
	const char *name)
{
	/* One check more. */
	checks++;

	/* A failed one is told by its name. */
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
	}
}

/*
 * Makes a Vulkan window of 100 by 50 pixels with wl_shm bound and the
 * stubs' counts at zero.
 */
static void
window_reset(void)
{
	/* The previous window goes. */
	free(window);
	window = calloc(1U, sizeof(*window));
	if (window == NULL)
		exit(2);

	/* Vulkan, shown at a swapchain's size; wl_shm is a bound object. */
	window->present = KL_PRESENT_VULKAN;
	window->shm = (struct wl_shm *)&shm_object;
	window->width = 100U;
	window->height = 50U;
	window->pixel_width = 100U;
	window->pixel_height = 50U;
	window->vulkan.extent.width = 120U;
	window->vulkan.extent.height = 60U;
	window->vulkan.device = (VkDevice)(uintptr_t)0x20U;
	window->vulkan.queue = (VkQueue)(uintptr_t)0x30U;

	/* The failure is told once a window, to the connection (not here). */
	window->present_told = 1;

	/* The stubs' state: healthy. */
	stub_frame_result = VK_SUCCESS;
	stub_resize_result = VK_SUCCESS;
	stub_closes = 0U;
	stub_shm_presents = 0U;
	stub_desktop_frames = 0U;
	stub_lost_asks = 0U;
	stub_lost_answer = 0;
}

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The cases, each from a fresh window. */
	case_frame_lost();
	case_frame_other_failure();
	case_without_shm();
	case_resize_lost();
	case_open_falls_back();
	case_frames_after_switch();
	case_configure_nudge();

	/* The result. */
	printf("libkeiland-gpu-lost-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/*
 * A frame that fails with the device lost switches the window to shared
 * memory and asks for the frame again.
 */
static void
case_frame_lost(void)
{
	uint32_t pixels[4];
	int error;

	/* The device is lost at the present. */
	window_reset();
	stub_frame_result = VK_ERROR_DEVICE_LOST;
	error = kl_window_present_parts(window, pixels, 2U, NULL, 0U);
	check(error == EAGAIN, "frame lost: the frame is asked for again");
	check(window->present == KL_PRESENT_SHM, "frame lost: the window shows through shared memory");
	check(stub_closes == 1U, "frame lost: Vulkan is closed once");
	check(window->shm_width == 100U && window->shm_height == 50U, "frame lost: frames are the window's size in pixels");
	check(window->vulkan.device == VK_NULL_HANDLE, "frame lost: no device is held");

	/* A failure that is not named lost, while the queue says it is. */
	window_reset();
	stub_frame_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
	stub_lost_answer = 1;
	error = kl_window_present_parts(window, pixels, 2U, NULL, 0U);
	check(error == EAGAIN && window->present == KL_PRESENT_SHM, "frame lost: an ordinary error of a lost device switches too");
	check(stub_lost_asks == 1U, "frame lost: the device was asked");
}

/*
 * A failure that is not a loss stays an error and keeps Vulkan.
 */
static void
case_frame_other_failure(void)
{
	uint32_t pixels[4];
	int error;

	/* An out-of-date swapchain is the existing EAGAIN, Vulkan kept. */
	window_reset();
	stub_frame_result = VK_ERROR_OUT_OF_DATE_KHR;
	error = kl_window_present_parts(window, pixels, 2U, NULL, 0U);
	check(error == EAGAIN, "other failure: out of date asks again");
	check(window->present == KL_PRESENT_VULKAN && stub_closes == 0U, "other failure: out of date keeps Vulkan");
	check(stub_lost_asks == 0U, "other failure: out of date does not ask the device");

	/* Any other failure while the device is healthy. */
	window_reset();
	stub_frame_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
	error = kl_window_present_parts(window, pixels, 2U, NULL, 0U);
	check(error == EIO, "other failure: EIO");
	check(window->present == KL_PRESENT_VULKAN && stub_closes == 0U, "other failure: Vulkan kept");
}

/*
 * Without wl_shm there is nowhere to go: the error stays and nothing changes.
 */
static void
case_without_shm(void)
{
	uint32_t pixels[4];
	int error;

	/* The device is lost, the window has no shared memory. */
	window_reset();
	window->shm = NULL;
	stub_frame_result = VK_ERROR_DEVICE_LOST;
	error = kl_window_present_parts(window, pixels, 2U, NULL, 0U);
	check(error == EIO, "without shm: EIO");
	check(window->present == KL_PRESENT_VULKAN && stub_closes == 0U, "without shm: Vulkan kept");
}

/*
 * A resize that finds the device lost shows the window through shared
 * memory and reports the window's size in pixels.
 */
static void
case_resize_lost(void)
{
	uint32_t width;
	uint32_t height;
	int error;

	/* The swapchain cannot be made on a lost device. */
	window_reset();
	stub_resize_result = VK_ERROR_DEVICE_LOST;
	width = 0U;
	height = 0U;
	error = kl_window_present_resize(window, &width, &height);
	check(error == 0, "resize lost: succeeds");
	check(window->present == KL_PRESENT_SHM, "resize lost: shared memory");
	check(width == 100U && height == 50U, "resize lost: the size in pixels");

	/* A failure of a healthy device is still EIO. */
	window_reset();
	stub_resize_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
	error = kl_window_present_resize(window, &width, &height);
	check(error == EIO && window->present == KL_PRESENT_VULKAN, "resize lost: another failure stays EIO");
}

/*
 * The first Vulkan open failing leaves the window with shared memory.
 */
static void
case_open_falls_back(void)
{
	/* The helper the opens use, on a window whose open failed in part. */
	window_reset();
	window->vulkan.instance = (VkInstance)(uintptr_t)0x10U;
	check(window_shm_fall_back(window, "test") == 1, "open: falls back");
	check(window->present == KL_PRESENT_SHM, "open: shared memory");
	check(window->vulkan.instance == VK_NULL_HANDLE && stub_closes == 1U, "open: what was made is closed");

	/* Without wl_shm it cannot. */
	window_reset();
	window->shm = NULL;
	check(window_shm_fall_back(window, "test") == 0, "open: no fall back without shm");
	check(window->present == KL_PRESENT_VULKAN, "open: Vulkan kept without shm");
}

/*
 * After the switch the frames go through shared memory, and the desktop's
 * surface is told the parts of its frames as before.
 */
static void
case_frames_after_switch(void)
{
	uint32_t pixels[4];
	int error;
	int desktop;

	/* An ordinary window. */
	window_reset();
	(void)window_shm_fall_back(window, "test");
	error = kl_window_present_parts(window, pixels, 2U, NULL, 0U);
	check(error == 0, "after the switch: the frame is shown");
	check(stub_shm_presents == 1U, "after the switch: through shared memory");
	check(stub_desktop_frames == 0U, "after the switch: no desktop frame for a window");

	/* The desktop's surface. */
	window_reset();
	window->desktop = (struct kl_desktop *)&desktop;
	(void)window_shm_fall_back(window, "test");
	error = kl_window_present_parts(window, pixels, 2U, NULL, 0U);
	check(error == 0 && stub_shm_presents == 1U, "after the switch: the desktop's frame is shown");
	check(stub_desktop_frames == 1U, "after the switch: the desktop's frame tells its parts");
}

/*
 * A configure that changed nothing makes a window that lost its GPU draw.
 */
static void
case_configure_nudge(void)
{
	unsigned before;

	/* A healthy window: asked, nothing is queued. */
	window_reset();
	window->configured = 1;
	before = window->event_count;
	window_configure(window, NULL, 1U);
	check(stub_lost_asks == 1U, "configure: a Vulkan window is asked");
	check(window->event_count == before, "configure: a healthy window draws nothing");

	/* A window that lost its GPU is told to draw. */
	window_reset();
	window->configured = 1;
	stub_lost_answer = 1;
	before = window->event_count;
	window_configure(window, NULL, 2U);
	check(window->event_count == before + 1U, "configure: a lost window is told to draw");
	check(window->events[window->event_first].kind == KL_WINDOW_RESIZE, "configure: with a resize");

	/* A configure that resized asks nothing: the application draws anyway. */
	window_reset();
	window->configured = 1;
	window->configure_resized = 1;
	window_configure(window, NULL, 3U);
	check(stub_lost_asks == 0U, "configure: a resize asks nothing");

	/* The window's first configure asks nothing. */
	window_reset();
	window_configure(window, NULL, 4U);
	check(stub_lost_asks == 0U, "configure: the first asks nothing");

	/* A window already on shared memory asks nothing. */
	window_reset();
	window->configured = 1;
	(void)window_shm_fall_back(window, "test");
	window_configure(window, NULL, 5U);
	check(stub_lost_asks == 0U, "configure: a shared-memory window asks nothing");
}
