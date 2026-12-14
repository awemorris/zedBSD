/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the capture display's answer to the display core's
 * console question (BUG-730 D8, display/capture.c, the test build's
 * I915_TEST_CAPTURE): the capture display never touches the firmware's
 * display, so a boot framebuffer in the device's aperture is shown as it
 * was once no lease is held; one outside it, or none, is not the device's.
 *
 *   sh plan/bugs/BUG-730/tests/host-i915-console.sh
 *
 * capture.c is compiled only with I915_TEST_CAPTURE, so this file includes
 * it with the macro set, as host-capture-test.c does.
 */

#define I915_TEST_CAPTURE 1

#include "host-test.h"

#include "../../display/capture.c"

#include <stdlib.h>

/* The device's aperture, and the framebuffer the platform hands over. */
#define I915_CC_APERTURE	0xb0000000ULL
#define I915_CC_APERTURE_SIZE	0x10000000ULL

static struct i915_device i915_cc_device;
static struct i915_display i915_cc_display;
static struct kern_boot_framebuffer i915_cc_boot;
static int i915_cc_boot_error;
static int i915_cc_object;

/* Stands in for the platform's handoff record. */
int
drv_gpu_boot_framebuffer(
	struct kern_boot_framebuffer *screen)
{
	/* The record, or the error the test asks for. */
	if (i915_cc_boot_error != 0)
		return i915_cc_boot_error;
	*screen = i915_cc_boot;

	/* Succeeded: the framebuffer. */
	return 0;
}

/* Runs the scenes. */
int
main(void)
{
	struct kern_boot_framebuffer surface;
	int status;
	int error;

	/* A device with a display, the aperture, and a framebuffer in it. */
	i915_cc_device.display = &i915_cc_display;
	i915_cc_display.device = &i915_cc_device;
	i915_cc_device.gt.gmadr_base = I915_CC_APERTURE;
	i915_cc_device.gt.gmadr_size = I915_CC_APERTURE_SIZE;
	i915_cc_boot.physical_base = I915_CC_APERTURE;
	i915_cc_boot.size = 7680U * 1080U;
	i915_cc_boot.width = 1920U;
	i915_cc_boot.height = 1080U;
	i915_cc_boot.pitch = 7680U;
	i915_cc_boot.format = KERN_BOOT_FRAMEBUFFER_BGRX8888;

	/* No lease machinery yet: nobody ever claimed, and the framebuffer is shown as the firmware left it. */
	memset(&surface, 0, sizeof(surface));
	error = i915_capture_console_surface(&i915_cc_device, &surface);
	i915_host_check(error == 0 && surface.physical_base == I915_CC_APERTURE && surface.pitch == 7680U,
			"P1: the capture display never touched the firmware's display: the boot framebuffer is shown as it was");

	/* The lease machinery prepared and idle: the same. */
	drv_i915_present_lease_init(&i915_cc_display);
	error = i915_capture_console_surface(&i915_cc_device, &surface);
	i915_host_check(error == 0, "P2: no lease held: yes");

	/* A lease held. */
	i915_cc_display.rd.owner = &i915_cc_object;
	error = i915_capture_console_surface(&i915_cc_device, &surface);
	i915_host_check(error == EBUSY, "P3: a lease held: EBUSY");
	i915_cc_display.rd.owner = NULL;

	/* A framebuffer that is another device's. */
	i915_cc_boot.physical_base = 0xc0000000ULL;
	error = i915_capture_console_surface(&i915_cc_device, &surface);
	i915_host_check(error == ENODEV, "P4: a boot framebuffer outside the aperture is another device's");
	i915_cc_boot.physical_base = I915_CC_APERTURE + I915_CC_APERTURE_SIZE - 4096U;
	error = i915_capture_console_surface(&i915_cc_device, &surface);
	i915_host_check(error == ENODEV, "P5: a boot framebuffer that runs past the aperture is not inside it");
	i915_cc_boot.physical_base = I915_CC_APERTURE;

	/* No framebuffer at all, and a node without a display. */
	i915_cc_boot_error = ENODEV;
	error = i915_capture_console_surface(&i915_cc_device, &surface);
	i915_host_check(error == ENODEV, "P6: no boot framebuffer is nobody's");
	i915_cc_boot_error = 0;
	i915_cc_device.display = NULL;
	error = i915_capture_console_surface(&i915_cc_device, &surface);
	i915_host_check(error == ENODEV, "P7: a node without a display holds no screen");
	i915_cc_device.display = &i915_cc_display;

	/* A boot framebuffer that cannot be read after the facts said yes is busy: the answer helper's own read. */
	error = i915_capture_console_surface(&i915_cc_device, &surface);
	i915_host_check(error == 0 && surface.width == 1920U, "P8: the answer carries the screen");

	/* Reports the tally. */
	status = i915_host_report("capture_console_host_test");
	if (status != 0)
		return status;

	/* Succeeded: every check passed. */
	return 0;
}
