/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the boot framebuffer display's answer to the display
 * core's question whether the text console may draw again
 * (display/bootfb.c: the console_surface display operation, and
 * display/xd9-flip.c: the plane's check).
 *
 * The display is bound on a Gen9 node whose flips are given up (the copy
 * step), so the plane is the firmware's.  The lease is taken and ended
 * through the display's own claim and release operations.  The decision of
 * the flipped plane is checked by its arithmetic: the registers read now
 * against the firmware's, the flip back that did not latch, the scaler's
 * mode, the panel's power.
 *
 *   sh plan/bugs/BUG-713/tests/run-i915-console-host-test.sh
 */

#include "host-test.h"

#include "../../display/bootfb.h"
#include "../../display/display.h"
#include "../../display/internal.h"
#include "../../display/xd9-flip.h"
#include "../../display/xd9-step.h"
#include "../../i915.h"
#include "../../session.h"

#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-display.h>
#include <kern/boot.h>
#include <kern/platform.h>
#include <kern/pmem.h>
#include <uapi/errno.h>
#include <uapi/gpu.h>
#include <uapi/gpu-display.h>

#include <stdint.h>
#include <string.h>

/* The loader's framebuffer: where it is, its size, extent, stride (pixels) and order, none of them a default value. */
#define I915_HC_FB_PHYSICAL	0xb0000000ULL
#define I915_HC_FB_WIDTH	1366U
#define I915_HC_FB_HEIGHT	768U
#define I915_HC_FB_PITCH	1408U
#define I915_HC_FB_BYTES	((uint64_t)I915_HC_FB_PITCH * 4U * I915_HC_FB_HEIGHT)

/* The device, its display, the two sessions, the bound operations and the loader's record. */
static struct i915_device i915_hc_device;
static struct i915_display i915_hc_display;
static struct i915_session i915_hc_session[2];
static struct drv_gpu_ops i915_hc_ops;
static struct kern_boot_framebuffer i915_hc_boot;

/* The aperture that holds the framebuffer, and the staging area the display allocates. */
static uint8_t i915_hc_aperture[I915_HC_FB_BYTES + 4096U];
static uint8_t i915_hc_staging[(((5504U * I915_HC_FB_HEIGHT) + 4095U) / 4096U) * 4096U];

/* The calls the text console's stand-ins counted. */
static unsigned i915_hc_suspends;
static unsigned i915_hc_resumes;

static void i915_hc_setup(void);
static void i915_hc_test_table(void);
static void i915_hc_test_surface(void);
static void i915_hc_test_lease(void);
static void i915_hc_test_plane(void);
static void i915_hc_test_power(void);
static void i915_hc_test_panel(void);
static void i915_hc_plane(struct i915_xd9_flip_plane *plane, uint32_t surface, uint32_t stride, uint32_t control, uint32_t size);
static int i915_hc_surface_equals(const struct kern_boot_framebuffer *left, const struct kern_boot_framebuffer *right);

/* Runs the families in order. */
int
main(void)
{
	int status;

	/* The node, its flips given up, and the display bound on the loader's framebuffer. */
	i915_hc_setup();

	/* The families. */
	i915_hc_test_table();
	i915_hc_test_surface();
	i915_hc_test_lease();
	i915_hc_test_plane();
	i915_hc_test_power();
	i915_hc_test_panel();

	/* Reports the tally. */
	status = i915_host_report("host_bootfb_console_test");
	if (status != 0)
		return status;

	/* Succeeded: every check passed. */
	return 0;
}

/* Makes the node and binds the boot framebuffer display on it. */
static void
i915_hc_setup(void)
{
	/* The loader's record: a framebuffer the aperture holds. */
	i915_hc_boot.physical_base = I915_HC_FB_PHYSICAL;
	i915_hc_boot.size = I915_HC_FB_BYTES + 0x1000U;
	i915_hc_boot.width = I915_HC_FB_WIDTH;
	i915_hc_boot.height = I915_HC_FB_HEIGHT;
	i915_hc_boot.pitch = I915_HC_FB_PITCH;
	i915_hc_boot.format = KERN_BOOT_FRAMEBUFFER_RGBX8888;

	/* A Gen9 node whose display was left to the firmware, with the framebuffer in its aperture. */
	i915_hc_device.display = &i915_hc_display;
	i915_hc_display.device = &i915_hc_device;
	i915_hc_display.absent = 1;
	i915_hc_device.gt.graphics_ver = 9U;
	i915_hc_device.gt.aperture = i915_hc_aperture;
	i915_hc_device.gt.gmadr_base = I915_HC_FB_PHYSICAL;
	i915_hc_device.gt.gmadr_size = sizeof(i915_hc_aperture);

	/* The flips are given up, so the plane is the firmware's and the copies draw in its framebuffer. */
	drv_i915_xd9_step_fail(I915_XD9_STEP_FLIP, "the host test runs the copy step", 0);

	drv_i915_bootfb_bind_ops(&i915_hc_device, &i915_hc_ops);
}

/* C1-C2: the display binds, and the console_surface operation is among its operations. */
static void
i915_hc_test_table(void)
{
	i915_host_check(i915_hc_ops.display != NULL, "C1: the boot framebuffer display is bound");
	if (i915_hc_ops.display == NULL)
		return;
	i915_host_check(i915_hc_ops.display->console_surface != NULL, "C2: the display answers the console's question (console_surface)");
}

/* C3-C5: free, the answer is the loader's record; the device that is not asked has none. */
static void
i915_hc_test_surface(void)
{
	struct kern_boot_framebuffer surface;
	int error;

	if (i915_hc_ops.display == NULL || i915_hc_ops.display->console_surface == NULL)
		return;

	/* No lease and no flips: the plane is the firmware's, so the loader's record is the answer, field by field. */
	memset(&surface, 0xa5, sizeof(surface));
	error = i915_hc_ops.display->console_surface(&i915_hc_device, &surface);
	i915_host_check(error == 0, "C3: no lease and the plane the firmware's: the answer is 0");
	i915_host_check(i915_hc_surface_equals(&surface, &i915_hc_boot), "C4: the surface is the loader's record, the address and the format included");
	i915_host_check(surface.physical_base == I915_HC_FB_PHYSICAL && surface.pitch == I915_HC_FB_PITCH &&
	    surface.width == I915_HC_FB_WIDTH && surface.height == I915_HC_FB_HEIGHT && surface.format == KERN_BOOT_FRAMEBUFFER_RGBX8888,
	    "C5: the address, the stride, the extent and the order are the loader's");
}

/* C6-C11: a lease makes the answer EBUSY and leaves the surface alone; its end gives the record again. */
static void
i915_hc_test_lease(void)
{
	struct kern_boot_framebuffer surface;
	struct kern_boot_framebuffer untouched;
	struct gpu_display_claim claim;
	struct gpu_display_release release;
	int error;

	if (i915_hc_ops.display == NULL || i915_hc_ops.display->console_surface == NULL)
		return;

	/* A session claims the panel. */
	memset(&claim, 0, sizeof(claim));
	claim.display_id = 1U;
	claim.generation = 1U;
	claim.plane_index = 0U;
	error = i915_hc_ops.display->claim(&i915_hc_device, &i915_hc_session[0], &claim);
	i915_host_check(error == 0 && claim.lease != 0U, "C6: a session claims the panel");
	i915_host_check(i915_hc_suspends == 1U, "C7: the claim stops the text console");

	/* A lease is held: the framebuffer is the session's. */
	memset(&surface, 0x5a, sizeof(surface));
	untouched = surface;
	error = i915_hc_ops.display->console_surface(&i915_hc_device, &surface);
	i915_host_check(error == EBUSY, "C8: while a lease is held the answer is EBUSY");
	i915_host_check(i915_hc_surface_equals(&surface, &untouched), "C9: an answer other than 0 leaves the surface as it was");

	/* The lease ends. */
	memset(&release, 0, sizeof(release));
	release.lease = claim.lease;
	error = i915_hc_ops.display->release(&i915_hc_device, &i915_hc_session[0], &release);
	i915_host_check(error == 0, "C10: the holder releases the lease");
	i915_host_check(i915_hc_resumes == 1U, "C10b: the lease's end lets a console that was not moved off draw again");

	memset(&surface, 0xa5, sizeof(surface));
	error = i915_hc_ops.display->console_surface(&i915_hc_device, &surface);
	i915_host_check(error == 0 && i915_hc_surface_equals(&surface, &i915_hc_boot), "C11: after the lease the answer is 0 with the loader's record");
}

/* C12-C25: the plane's decision. */
static void
i915_hc_test_plane(void)
{
	struct i915_xd9_flip_plane firmware;
	struct i915_xd9_flip_plane live;

	/* The firmware's plane, as a Gen9 laptop leaves it. */
	i915_hc_plane(&firmware, 0x00000000U, 0x00000054U, 0x82000000U, 0x02ff0555U);

	/* The registers are the firmware's. */
	live = firmware;
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(0, 1, 0, &live, &firmware) == 1, "C12: the live registers are the firmware's: the plane shows it");

	/* The live surface is the address of a buffer of the driver's. */
	live = firmware;
	live.surface = 0x00a40000U;
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(0, 1, 0, &live, &firmware) == 0, "C13: another live surface: not the firmware's");

	/* Bits below the surface's address are not part of it (the live register carries the plane's flags). */
	live = firmware;
	live.surface = firmware.surface | 0x00000005U;
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(0, 1, 0, &live, &firmware) == 1, "C14: the flag bits under the address do not count");

	/* A buffer at an address that differs from the firmware's only in the high bits. */
	i915_hc_plane(&firmware, 0x00100000U, 0x00000054U, 0x82000000U, 0x02ff0555U);
	live = firmware;
	live.surface = 0x00200000U;
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(0, 1, 0, &live, &firmware) == 0, "C15: a firmware surface that is not 0: the address is compared whole");
	i915_hc_plane(&firmware, 0x00000000U, 0x00000054U, 0x82000000U, 0x02ff0555U);

	/* Each register that shapes the plane, changed alone. */
	live = firmware;
	live.stride = 0x00000058U;
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(0, 1, 0, &live, &firmware) == 0, "C16: another stride: not the firmware's");
	live = firmware;
	live.control = firmware.control | (1U << 20);
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(0, 1, 0, &live, &firmware) == 0, "C17: the byte order bit of the control set: not the firmware's");
	live = firmware;
	live.size = 0x01bf027fU;
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(0, 1, 0, &live, &firmware) == 0, "C18: a smaller plane (the scaler's mode): not the firmware's");

	/* A flip back that did not latch is remembered, whatever the registers say now. */
	live = firmware;
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(1, 1, 0, &live, &firmware) == 0, "C19: a flip back that did not latch keeps the answer at no");

	/* The scaler's mode that did not come back at the end of a lease. */
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(0, 0, 0, &live, &firmware) == 0, "C20: a mode that was not put back: not the firmware's");

	/* A panel the lease's holder switched off shows nothing. */
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(0, 1, 1, &live, &firmware) == 0, "C21: a panel that is off: not the firmware's");

	/* The same registers with every flag clear are the firmware's. */
	i915_host_check(drv_i915_xd9_flip_plane_is_firmware(0, 1, 0, &live, &firmware) == 1, "C22: all flags clear and the registers equal: the firmware's");
}

/*
 * C26-C32: GPU_DISPLAY_POWER.  The panel has no power control, so on, off
 * and suspend are all refused with EOPNOTSUPP and nothing is written; an
 * old generation is stale and another output is unknown.
 */
static void
i915_hc_test_power(void)
{
	struct gpu_display_power request;
	int error;

	if (i915_hc_ops.display == NULL || i915_hc_ops.display->power == NULL)
		return;

	/* The panel: each state is refused. */
	memset(&request, 0, sizeof(request));
	request.display_id = 1U;
	request.generation = 1U;
	request.state = GPU_DISPLAY_POWER_ON;
	error = i915_hc_ops.display->power(&i915_hc_device, &i915_hc_session[0], &request);
	i915_host_check(error == EOPNOTSUPP, "C26: power on of the panel is not supported");
	request.state = GPU_DISPLAY_POWER_OFF;
	error = i915_hc_ops.display->power(&i915_hc_device, &i915_hc_session[0], &request);
	i915_host_check(error == EOPNOTSUPP, "C27: power off of the panel is not supported");
	request.state = GPU_DISPLAY_POWER_SUSPEND;
	error = i915_hc_ops.display->power(&i915_hc_device, &i915_hc_session[0], &request);
	i915_host_check(error == EOPNOTSUPP, "C28: suspend of the panel is not supported");

	/* An old generation of the panel. */
	request.state = GPU_DISPLAY_POWER_OFF;
	request.generation = 2U;
	error = i915_hc_ops.display->power(&i915_hc_device, &i915_hc_session[0], &request);
	i915_host_check(error == ESTALE, "C29: an old generation is stale");

	/* An output the node does not have. */
	request.generation = 1U;
	request.display_id = 7U;
	error = i915_hc_ops.display->power(&i915_hc_device, &i915_hc_session[0], &request);
	i915_host_check(error == ENOENT, "C30: another output is not found");

	/* No request. */
	error = i915_hc_ops.display->power(&i915_hc_device, &i915_hc_session[0], NULL);
	i915_host_check(error == ENOENT, "C31: no request is not found");

	/* No lease was needed and none was taken: the panel is not leased. */
	i915_host_check(i915_hc_device.display->rd.owner == NULL, "C32: the refused power change leaves the panel unleased");
}

/*
 * C33-C38: the end of a lease and a dark panel.  A panel that is dark when
 * a lease ends is lit before the firmware's surface goes back; one that
 * runs, or flips that never ran, are left alone.  The node's flips are given
 * up, so the lighting itself is not reached here: the decision is, and the
 * lighting of flips that did not run does nothing.
 */
static void
i915_hc_test_panel(void)
{
	/* The flips run and the panel is dark: it is lit. */
	i915_host_check(drv_i915_xd9_flip_lease_end_lights(1, 1) == 1, "C33: flips running and the panel dark: the lease's end lights it");

	/* The panel runs. */
	i915_host_check(drv_i915_xd9_flip_lease_end_lights(1, 0) == 0, "C34: the panel runs: nothing to light");

	/* The flips never ran: the panel was never taken over, dark or not. */
	i915_host_check(drv_i915_xd9_flip_lease_end_lights(0, 1) == 0, "C35: flips that never ran: the panel is not touched");
	i915_host_check(drv_i915_xd9_flip_lease_end_lights(0, 0) == 0, "C36: no flips and a running panel: nothing to light");

	/* Any nonzero flag counts as set. */
	i915_host_check(drv_i915_xd9_flip_lease_end_lights(2, 3) == 1, "C37: nonzero flags are set flags");

	/* The lighting of flips that did not run returns 0 and touches nothing (no device is needed). */
	i915_host_check(drv_i915_xd9_flip_light_panel(NULL) == 0, "C38: flips that did not run: the lighting does nothing");
}

/* Fills a plane's registers. */
static void
i915_hc_plane(
	struct i915_xd9_flip_plane *plane,
	uint32_t surface,
	uint32_t stride,
	uint32_t control,
	uint32_t size)
{
	plane->surface = surface;
	plane->stride = stride;
	plane->control = control;
	plane->size = size;
}

/* Reports nonzero when two framebuffer records are equal in every field. */
static int
i915_hc_surface_equals(
	const struct kern_boot_framebuffer *left,
	const struct kern_boot_framebuffer *right)
{
	return left->physical_base == right->physical_base &&
	    left->size == right->size &&
	    left->width == right->width &&
	    left->height == right->height &&
	    left->pitch == right->pitch &&
	    left->format == right->format;
}

/*
 * Stand-ins the binding of the display links and this test drives.
 */

/* The loader's framebuffer. */
int
kern_boot_framebuffer(
	const char *prefix,
	struct kern_boot_framebuffer *framebuffer)
{
	if (strcmp(prefix, "pcat.framebuffer") != 0)
		return ENOENT;
	*framebuffer = i915_hc_boot;
	return 0;
}

/* The staging area: a fixed buffer of the size the layout asks for. */
int
kern_pmem_alloc_limited(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	struct kern_pmem *run)
{
	UNUSED_PARAMETER(alignment);
	UNUSED_PARAMETER(max_address);
	UNUSED_PARAMETER(boundary);

	if (size > sizeof(i915_hc_staging))
		return ENOMEM;
	run->paddr = 0x1000U;
	run->size = size;
	return 0;
}

int
kern_pmem_free(
	struct kern_pmem *run)
{
	UNUSED_PARAMETER(run);
	return 0;
}

void *
kern_pmem_to_kernel(
	kern_physaddr_t address)
{
	UNUSED_PARAMETER(address);
	return i915_hc_staging;
}

/* The text console's calls. */
void
kern_text_suspend(void)
{
	i915_hc_suspends++;
}

void
kern_text_resume(void)
{
	i915_hc_resumes++;
}

/* The cache flush of the staging area. */
void
drv_i915_gt_clflush(
	const volatile void *address,
	size_t bytes)
{
	UNUSED_PARAMETER(address);
	UNUSED_PARAMETER(bytes);
}

/* The core's event publication, which the hotplug path reaches and this test does not. */
void
drv_gpu_display_changed(
	struct drv_gpu_device *device,
	uint64_t sequence)
{
	UNUSED_PARAMETER(device);
	UNUSED_PARAMETER(sequence);
}
