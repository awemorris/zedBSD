/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the console picture of a hold (BUG-730 D8, display/
 * present.c): after a lease ends the resident output holds the last
 * picture, and a hold that runs out, or that the display core's question
 * ends, flips the plane to the firmware's framebuffer and stays in the
 * display window, so the text console may draw on it again.
 *
 * The model is host-xd-picture-test.c's (its register model, its panel,
 * its backend), included here whole; its families are not run again (its
 * main is renamed).  The panel is lit on buffer A and the display around
 * it holds the 5330's firmware framebuffer (aperture pages 0..2024,
 * surface 0, 1920x1080, rows of 7680 bytes = a handoff pitch of 1920
 * PIXELS, the pcat handoff's unit; the first version of this test gave
 * the pitch in bytes and so missed that the display read pixels as bytes
 * (the 5330's stride-short), and the firmware's plane record the takeover
 * read: PLANE_STRIDE 120 units, surface 0).  Families: the plane flipped to surface 0 and
 * its live surface read as a surface (a surface of 0 is one, a read that
 * failed is not); the rule that tells whether the framebuffer can be shown
 * again, one reason at a time; the hold's ends (KEEP, LEAVE, CONSOLE); the
 * display core's question and its answers, the flip that follows it, and
 * the flips that cannot be made; and the window's end taking the plane off
 * the firmware's pages.
 *
 *   sh plan/bugs/BUG-730/tests/host-i915-console.sh
 */

#define main i915_xd_pt_picture_main
#include "host-xd-picture-test.c"
#undef main

#include "../../display/present.h"
#include "../../../gpu-console.h"

#include <drivers/gpu/gpu.h>
#include <kern/boot.h>

#include <stdlib.h>

static void i915_xd_pt_test_console_flip(void);
static void i915_xd_pt_test_console_facts(void);
static void i915_xd_pt_test_console_hold(void);
static void i915_xd_pt_test_console_op(void);
static void i915_xd_pt_test_console_end(void);

/* Runs the families in order: the flip, the rule, the hold, the question, the window's end. */
int
main(void)
{
	int status;

	/* The driver's log lines and the passed checks are shown when the run asks. */
	if (getenv("I915_HOST_VERBOSE") != NULL)
		i915_host_verbose = 1;

	/* The families. */
	i915_xd_pt_test_console_flip();
	i915_xd_pt_test_console_facts();
	i915_xd_pt_test_console_hold();
	i915_xd_pt_test_console_op();
	i915_xd_pt_test_console_end();

	/* Reports the tally. */
	status = i915_host_report("xd_console_host_test");
	if (status != 0)
		return status;

	/* Succeeded: every check passed. */
	return 0;
}

/*
 * BUG-730 D8: the console picture.
 *
 * The 5330's firmware framebuffer: the aperture's pages 0..2024 (surface
 * 0), 1920x1080, rows of 7680 bytes, scanned out as B, G, R, X, by a
 * plane whose own control the driver's flip writes anew (0x94000000).
 */
#define I915_XD_PT_FB_BASE		0xb0000000ULL
#define I915_XD_PT_FB_PAGES		2025U
#define I915_XD_PT_FB_BYTES		(7680U * 1080U)
#define I915_XD_PT_DRIVER_PAGE		0x1000U

/* The handoff's pitch in pixels (the pcat unit), the firmware plane's control (the 5330's: enabled, XRGB8888, linear) and its stride in 64-byte units. */
#define I915_XD_PT_PITCH_PIXELS		1920U
#define I915_XD_PT_FW_PLANE_CTL		0x94000008U
#define I915_XD_PT_FW_PLANE_STRIDE	120U

/* The plane's live surface register (plane 1 of pipe A), the one the model mirrors the surface into. */
#define I915_XD_PT_PLANE_SURFLIVE_A	0x701acU

/* The framebuffer the stand-in of the platform's handoff gives, or the error it gives instead. */
static struct kern_boot_framebuffer i915_xd_pt_boot;
static int i915_xd_pt_boot_error;

/* What the display core's and the worker's calls counted. */
static unsigned i915_xd_pt_ready_calls;
static unsigned i915_xd_pt_wake_calls;
static unsigned i915_xd_pt_flush_calls;

/* The reads of the live surface register the model counted, and from which the model reports the buffer A (a plane that did not move). */
static unsigned i915_xd_pt_live_reads;
static unsigned i915_xd_pt_live_stale_from;

/* The pixels of the first resident buffer, and the stand-ins' state. */
static uint32_t i915_xd_pt_pixels[7680U / 4U * 1080U];
static struct i915_gem_object i915_xd_pt_no_object;

/* Stands in for the platform's handoff record. */
int
drv_gpu_boot_framebuffer(
	struct kern_boot_framebuffer *screen)
{
	/* The record, or the error the test asks for. */
	if (i915_xd_pt_boot_error != 0)
		return i915_xd_pt_boot_error;
	*screen = i915_xd_pt_boot;

	/* Succeeded: the framebuffer. */
	return 0;
}

/* Stands in for the display core's poke to ask again: counted. */
void
drv_gpu_console_ready(
	struct drv_gpu_device *device)
{
	(void)device;

	/* One call. */
	i915_xd_pt_ready_calls++;
}

/* Stands in for the worker's wake: counted. */
void
drv_i915_worker_wake(
	struct i915_device *device)
{
	(void)device;

	/* One wake. */
	i915_xd_pt_wake_calls++;
}

/* Stands in for the cache flush of a buffer made visible to the display: counted. */
void
drv_i915_gt_clflush(
	const volatile void *address,
	size_t bytes)
{
	(void)address;
	(void)bytes;

	/* One flush. */
	i915_xd_pt_flush_calls++;
}

/*
 * Reads a register of the model; the plane's live surface is counted, and
 * from the read the test names it is the buffer A (the plane did not
 * move), as a plane that does not scan out the flip would show.
 */
static uint32_t
i915_xd_pt_read32_live(
	void *ctx,
	uint32_t reg)
{
	uint32_t value;

	/* The model's value. */
	value = i915_xd_pt_read32(ctx, reg);

	/* The live surface's reads. */
	if (reg == I915_XD_PT_PLANE_SURFLIVE_A) {
		i915_xd_pt_live_reads++;
		if (i915_xd_pt_live_stale_from != 0U && i915_xd_pt_live_reads >= i915_xd_pt_live_stale_from)
			value = I915_XD_PT_SURF_A;
	}

	/* Succeeded: the value. */
	return value;
}

/* A plane that does not follow its surface: after each write of the surface the live surface is buffer A again. */
static void
i915_xd_pt_hold_live(
	uint32_t offset,
	uint32_t value,
	void *context)
{
	(void)offset;
	(void)value;
	(void)context;

	/* The plane did not move. */
	i915_xd_fake_set(I915_XD_PT_PLANE_SURFLIVE_A, I915_XD_PT_SURF_A);
}

/* The power references the model gave, and from which of them it gives none (0: all are given). */
static unsigned i915_xd_pt_power_gets;
static unsigned i915_xd_pt_power_fail_from;

/* Takes a power reference as the model does, counted; from the call the test names none is given: the display cannot be kept out of DC states. */
static int
i915_xd_pt_power_get_hook(
	void *ctx,
	int domain)
{
	/* The call counts. */
	i915_xd_pt_power_gets++;

	/* No reference from the call the test names. */
	if (i915_xd_pt_power_fail_from != 0U && i915_xd_pt_power_gets >= i915_xd_pt_power_fail_from)
		return 0;

	/* Succeeded: the model's reference. */
	return i915_xd_pt_power_get(ctx, domain);
}

/*
 * Lights the panel on buffer A on the model and puts the display around it:
 * the firmware's framebuffer (the 5330's), the two resident buffers (the
 * first with pixels), the platform's handoff record naming the same pages,
 * and nothing counted.  A flip to a buffer or a frame latches as written.
 */
static void
i915_xd_pt_console_setup(void)
{
	struct i915_xd_picture_config config;
	struct i915_display *display;
	struct i915_device *device;
	unsigned index;
	int error;

	/* The panel lit, the model's reads counted. */
	(void)i915_xd_pt_setup();
	i915_xd_pt_panel_config(&config);
	error = drv_i915_xd_picture_prepare(&i915_xd_pt_pictures, I915_XD_PICTURE_RESIDENT, &config, &i915_xd_pt_model.hooks);
	if (error == 0)
		error = drv_i915_xd_picture_light(&i915_xd_pt_pictures, I915_XD_PICTURE_RESIDENT);
	i915_xd_pt_model.hooks.read32 = i915_xd_pt_read32_live;
	i915_xd_pt_model.hooks.power_get = i915_xd_pt_power_get_hook;
	i915_xd_pt_live_reads = 0U;
	i915_xd_pt_live_stale_from = 0U;
	i915_xd_pt_power_gets = 0U;
	i915_xd_pt_power_fail_from = 0U;
	i915_host_check(error == 0 && i915_xd_fake_get(I915_XD_PT_PLANE_SURF_A) == I915_XD_PT_SURF_A, "H0: the panel is lit on buffer A for the console picture's scenes");

	/* The device and the display. */
	display = &i915_xd_pt_display;
	device = &i915_xd_pt_device;
	display->device = device;
	device->display = display;
	device->gt.gmadr_base = I915_XD_PT_FB_BASE;
	device->gt.gmadr_size = 0x10000000ULL;

	/* The firmware's framebuffer as the display check recorded it. */
	display->xd.firmware.fb_present = 1;
	display->xd.firmware.fb_in_aperture = 1;
	display->xd.firmware.fb_base = I915_XD_PT_FB_BASE;
	display->xd.firmware.fb_first_page = 0U;
	display->xd.firmware.fb_pages = I915_XD_PT_FB_PAGES;
	display->xd.firmware.driver_first_page = I915_XD_PT_DRIVER_PAGE;

	/*
	 * The firmware's output plane as it stands after the takeover (which is
	 * where a hold is prepared): the output is the panel on pipe A, the pipe
	 * is DARK (drv_i915_xd_takeover_stop() marked it so and cleared
	 * lit_pipes), and the plane's words are the ones the record read: linear
	 * XRGB8888, 120 units of 64 bytes, surface 0.
	 */
	display->xd.firmware.output = I915_XD_FW_OUTPUT_PANEL;
	display->xd.firmware.output_pipe = 0U;
	display->xd.firmware.lit_pipes = 0U;
	memset(&display->xd.firmware.pipe[0], 0, sizeof(display->xd.firmware.pipe[0]));
	display->xd.firmware.pipe[0].state = I915_XD_FW_PIPE_DARK;
	display->xd.firmware.pipe[0].plane_ctl = I915_XD_PT_FW_PLANE_CTL;
	display->xd.firmware.pipe[0].plane_stride = I915_XD_PT_FW_PLANE_STRIDE;
	display->xd.firmware.pipe[0].plane_size = ((1080U - 1U) << 16) | (1920U - 1U);
	display->xd.firmware.pipe[0].plane_surface = 0U;

	/* The resident buffers: 1920x1080 at 7680 bytes a row, A with pixels. */
	for (index = 0U; index < 2U; index++) {
		display->resident_buf[index].width = 1920U;
		display->resident_buf[index].height = 1080U;
		display->resident_buf[index].pitch = 7680U;
	}
	display->resident_buf[0].state = I915_SCANOUT_PINNED;
	display->resident_buf[1].state = I915_SCANOUT_PINNED;
	display->resident_buf[0].surf = I915_XD_PT_SURF_A;
	display->resident_buf[1].surf = I915_XD_PT_SURF_B;
	display->resident_buf[0].cpu = i915_xd_pt_pixels;
	display->resident_buf[0].size = (uint32_t)sizeof(i915_xd_pt_pixels);
	for (index = 0U; index < sizeof(i915_xd_pt_pixels) / sizeof(i915_xd_pt_pixels[0]); index++)
		i915_xd_pt_pixels[index] = 0x00123456U;
	display->resident_up = 1;
	display->resident_front = 0U;

	/* The platform's handoff names the same pages. */
	memset(&i915_xd_pt_boot, 0, sizeof(i915_xd_pt_boot));
	i915_xd_pt_boot.physical_base = I915_XD_PT_FB_BASE;
	i915_xd_pt_boot.size = I915_XD_PT_FB_BYTES;
	i915_xd_pt_boot.width = 1920U;
	i915_xd_pt_boot.height = 1080U;
	i915_xd_pt_boot.pitch = I915_XD_PT_PITCH_PIXELS;
	i915_xd_pt_boot.format = KERN_BOOT_FRAMEBUFFER_BGRX8888;
	i915_xd_pt_boot_error = 0;

	/* Nothing counted, no hold. */
	i915_xd_pt_ready_calls = 0U;
	i915_xd_pt_wake_calls = 0U;
	i915_xd_pt_flush_calls = 0U;
	(void)i915_xd_pt_no_object;
}

/*
 * Starts a hold the way the worker does (the device IRQ lock held), then
 * prepares it outside the lock; returns whether the hold started.
 */
static int
i915_xd_pt_console_hold(void)
{
	unsigned long irq;
	int started;

	/* The start, under the lock. */
	irq = spin_lock_irqsave(&i915_xd_pt_device.irq_lock);
	started = drv_i915_present_hold_start(&i915_xd_pt_device);
	spin_unlock_irqrestore(&i915_xd_pt_device.irq_lock, irq);

	/* The preparation, outside it. */
	drv_i915_present_hold_prepare(&i915_xd_pt_device);

	/* Succeeded: whether it started. */
	return started;
}

/* Asks how the hold ends, under the lock as the worker does. */
static int
i915_xd_pt_console_over(void)
{
	unsigned long irq;
	int over;

	/* Under the lock. */
	irq = spin_lock_irqsave(&i915_xd_pt_device.irq_lock);
	over = drv_i915_present_hold_over(&i915_xd_pt_device);
	spin_unlock_irqrestore(&i915_xd_pt_device.irq_lock, irq);

	/* Succeeded: the answer. */
	return over;
}

/*
 * The plane flipped to the firmware's pages: surface 0, the framebuffer's
 * own pitch (120 units of 64 bytes), the driver's byte order; its live
 * surface read as a surface (0 is one), a read that failed an error; a
 * flip back to a buffer of the driver's.
 */
static void
i915_xd_pt_test_console_flip(void)
{
	struct i915_xd_picture_flip flip;
	struct i915_xd_pictures *pictures;
	uint32_t surface;
	int error;
	int settled;

	/* The panel on buffer A, flipped to surface 0 at the firmware's pitch in the driver's byte order. */
	i915_xd_pt_console_setup();
	pictures = &i915_xd_pt_pictures;
	error = drv_i915_xd_picture_flip_frame(pictures, I915_XD_PICTURE_RESIDENT, 0U, 7680U, 0, &flip);
	i915_host_check(error == I915_XD_PICTURE_OK && flip.result == I915_XD_PICTURE_FLIP_ARMED && flip.old_surf == I915_XD_PT_SURF_A,
			"G1: the flip to the firmware's surface 0 is armed from buffer A");
	i915_host_check(i915_xd_fake_get(I915_XD_PT_PLANE_SURF_A) == 0U && i915_xd_fake_get(I915_XD_PT_PLANE_STRIDE_A) == 7680U / 64U &&
			i915_xd_fake_get(I915_XD_PT_PLANE_CTL_A) == I915_XD_PT_CTL_5330,
			"G2: the plane's surface is 0, its stride the firmware's 120 units, its control the driver's B, G, R, X");

	/* Settled: the flip latched, and the live surface reads 0 as a surface. */
	settled = drv_i915_xd_picture_flip_settle(pictures, I915_XD_PICTURE_RESIDENT);
	surface = 0xdeadbeefU;
	error = drv_i915_xd_picture_live_surface(pictures, I915_XD_PICTURE_RESIDENT, &surface);
	i915_host_check(settled == 0 && error == 0 && surface == 0U, "G3: the flip latches and the live surface reads 0 with no error");

	/* A read that could not be made is an error, and the surface stays 0 for nobody to take as a surface. */
	i915_xd_pt_model.hooks.read32 = NULL;
	surface = 0xdeadbeefU;
	error = drv_i915_xd_picture_live_surface(pictures, I915_XD_PICTURE_RESIDENT, &surface);
	i915_host_check(error == EIO && surface == 0U, "G4: a backend that cannot read gives EIO, not the surface 0");
	i915_xd_pt_model.hooks.read32 = i915_xd_pt_read32_live;
	i915_xd_pt_power_fail_from = 1U;
	error = drv_i915_xd_picture_live_surface(pictures, I915_XD_PICTURE_RESIDENT, &surface);
	i915_host_check(error == EIO && surface == 0U, "G5: a display that cannot be kept out of DC states gives EIO");
	i915_xd_pt_power_fail_from = 0U;

	/* The low bits of the register are not the surface. */
	i915_xd_fake_set(I915_XD_PT_PLANE_SURFLIVE_A, 0x00100001U);
	error = drv_i915_xd_picture_live_surface(pictures, I915_XD_PICTURE_RESIDENT, &surface);
	i915_host_check(error == 0 && surface == 0x00100000U, "G9: the surface is the page address of the register");
	i915_xd_fake_set(I915_XD_PT_PLANE_SURFLIVE_A, 0U);

	/* A screen that was never prepared has no plane. */
	error = drv_i915_xd_picture_live_surface(pictures, I915_XD_PICTURE_HEAD, &surface);
	i915_host_check(error == EINVAL, "G6: a screen never prepared has no live surface");
	error = drv_i915_xd_picture_live_surface(pictures, 9U, &surface);
	i915_host_check(error == EINVAL, "G7: a screen out of range has no live surface");

	/* Back to buffer B: its pitch and the driver's order are written back. */
	error = drv_i915_xd_picture_flip_nowait(pictures, I915_XD_PICTURE_RESIDENT, I915_XD_PT_SURF_B, &flip);
	settled = drv_i915_xd_picture_flip_settle(pictures, I915_XD_PICTURE_RESIDENT);
	i915_host_check(error == I915_XD_PICTURE_OK && settled == 0 && i915_xd_fake_get(I915_XD_PT_PLANE_SURF_A) == I915_XD_PT_SURF_B &&
			i915_xd_fake_get(I915_XD_PT_PLANE_STRIDE_A) == 7680U / 64U,
			"G8: from the firmware's pages the flip back to a driver buffer latches at the driver's pitch");
}

/* Checks the reason the console picture's rule gives for facts the test changed one way. */
static void
i915_xd_pt_console_reason(
	const struct i915_present_console_facts *facts,
	const char *want,
	const char *what)
{
	const char *found;
	int same;

	/* The rule's answer. */
	found = drv_i915_present_console_possible(facts);
	same = 0;
	if (want == NULL && found == NULL)
		same = 1;
	if (want != NULL && found != NULL && strcmp(want, found) == 0)
		same = 1;

	/* Succeeded: the reason checked. */
	i915_host_check(same, what);
}

/* The rule that tells whether the plane can show the firmware's framebuffer again: one reason at a time. */
static void
i915_xd_pt_test_console_facts(void)
{
	struct i915_present_console_facts good;
	struct i915_present_console_facts facts;

	/* The 5330's facts. */
	memset(&good, 0, sizeof(good));
	good.fb_present = 1;
	good.fb_in_aperture = 1;
	good.fb_base = I915_XD_PT_FB_BASE;
	good.fb_first_page = 0U;
	good.fb_pages = I915_XD_PT_FB_PAGES;
	good.driver_first_page = I915_XD_PT_DRIVER_PAGE;
	good.width = 1920U;
	good.height = 1080U;
	good.boot_base = I915_XD_PT_FB_BASE;
	good.boot_size = I915_XD_PT_FB_BYTES;
	good.boot_width = 1920U;
	good.boot_height = 1080U;
	good.boot_pitch_pixels = I915_XD_PT_PITCH_PIXELS;
	good.boot_pitch_bytes = I915_XD_PT_PITCH_PIXELS * 4U;
	good.boot_format = KERN_BOOT_FRAMEBUFFER_BGRX8888;
	good.fw_plane_read = 1;
	good.fw_plane_ctl = I915_XD_PT_FW_PLANE_CTL;
	good.fw_plane_stride = I915_XD_PT_FW_PLANE_STRIDE;
	good.fw_plane_size = ((1080U - 1U) << 16) | (1920U - 1U);
	good.fw_plane_surface = 0U;
	i915_xd_pt_console_reason(&good, NULL, "K1: the 5330's firmware framebuffer can be shown again");

	/* The firmware's framebuffer: none, outside the aperture, over the driver's pages, past a surface address. */
	facts = good;
	facts.fb_present = 0;
	i915_xd_pt_console_reason(&facts, "no-firmware-framebuffer", "K2: no firmware framebuffer");
	facts = good;
	facts.fb_in_aperture = 0;
	i915_xd_pt_console_reason(&facts, "outside-aperture", "K3: a framebuffer outside the aperture");
	facts = good;
	facts.driver_first_page = I915_XD_PT_FB_PAGES - 1U;
	i915_xd_pt_console_reason(&facts, "overlap", "K4: pages over the driver's first page");
	facts = good;
	facts.driver_first_page = I915_XD_PT_FB_PAGES;
	i915_xd_pt_console_reason(&facts, NULL, "K5: pages ending exactly at the driver's first page");
	facts = good;
	facts.fb_first_page = 0x100000U;
	facts.driver_first_page = 0x200000U;
	i915_xd_pt_console_reason(&facts, "surface", "K6: pages past a 32-bit surface address");

	/* The output, the plane's size, the handoff. */
	facts = good;
	facts.output_moved = 1;
	i915_xd_pt_console_reason(&facts, "output-moved", "K7: a moved output");
	facts = good;
	facts.width = 0U;
	i915_xd_pt_console_reason(&facts, "plane", "K8: a plane of no width");
	facts = good;
	facts.height = 0U;
	i915_xd_pt_console_reason(&facts, "plane", "K9: a plane of no height");
	facts = good;
	facts.boot_base = 0U;
	i915_xd_pt_console_reason(&facts, "no-boot-framebuffer", "K10: no handoff framebuffer");
	facts = good;
	facts.boot_base = I915_XD_PT_FB_BASE + 0x1000U;
	i915_xd_pt_console_reason(&facts, "boot-differs", "K11: a handoff framebuffer at other pages");
	facts = good;
	facts.boot_width = 1366U;
	i915_xd_pt_console_reason(&facts, "extent", "K12: a handoff framebuffer of another width");
	facts = good;
	facts.boot_height = 768U;
	i915_xd_pt_console_reason(&facts, "extent", "K13: a handoff framebuffer of another height");
	facts = good;
	facts.boot_format = KERN_BOOT_FRAMEBUFFER_RGBX8888;
	i915_xd_pt_console_reason(&facts, "format", "K14: a handoff in the other byte order");

	/*
	 * The rows: the handoff's pitch is in pixels.  Shorter than the width (compared in pixels), a row in bytes
	 * that does not fit 32 bits, not whole 64-byte units, longer than the plane steps, and bytes past the framebuffer.
	 */
	facts = good;
	facts.boot_pitch_pixels = 1919U;
	facts.boot_pitch_bytes = 1919U * 4U;
	i915_xd_pt_console_reason(&facts, "stride-short", "K15: rows shorter than the width (1919 pixels of 1920)");
	facts = good;
	facts.boot_width = 1366U;
	facts.width = 1366U;
	facts.boot_pitch_pixels = 1366U;
	facts.boot_pitch_bytes = 1366U * 4U;
	i915_xd_pt_console_reason(&facts, "stride-align", "K16: 1366 pixels = 5464 bytes, not whole 64-byte units");
	facts = good;
	facts.boot_pitch_pixels = 1936U;
	facts.boot_pitch_bytes = 1936U * 4U;
	facts.boot_size = 1936ULL * 4U * 1080U;
	facts.fw_plane_stride = 1936U * 4U / 64U;
	i915_xd_pt_console_reason(&facts, NULL, "K16b: 1936 pixels = 7744 bytes (121 units), a row wider than the width, can be shown");
	facts = good;
	facts.boot_pitch_pixels = 16384U;
	facts.boot_pitch_bytes = 16384U * 4U;
	facts.boot_size = 16384ULL * 4U * 1080U;
	i915_xd_pt_console_reason(&facts, "stride-max", "K17: 16384 pixels = 65536 bytes, longer than the plane steps");
	facts = good;
	facts.boot_pitch_pixels = 8192U;
	facts.boot_pitch_bytes = 8192U * 4U;
	facts.boot_size = 8192ULL * 4U * 1080U;
	facts.fw_plane_stride = 8192U * 4U / 64U;
	i915_xd_pt_console_reason(&facts, NULL, "K17b: 8192 pixels = 32768 bytes, exactly the plane's limit, can be shown");
	facts = good;
	facts.boot_pitch_pixels = 8193U;
	facts.boot_pitch_bytes = 8193U * 4U;
	i915_xd_pt_console_reason(&facts, "stride-align", "K17c: 8193 pixels = 32772 bytes is not whole 64-byte units");
	facts = good;
	facts.boot_pitch_pixels = 0x40000000U;
	facts.boot_pitch_bytes = 0U;
	i915_xd_pt_console_reason(&facts, "stride-max", "K17d: a pitch whose bytes overflow 32 bits (bytes 0) is stride-max");
	facts = good;
	facts.boot_pitch_pixels = 7680U;
	facts.boot_pitch_bytes = 7680U * 4U;
	i915_xd_pt_console_reason(&facts, "bounds", "K20: bytes put in the pixels field (7680 pixels = 30720 bytes) cannot show: bounds");
	facts = good;
	facts.boot_size = I915_XD_PT_FB_BYTES - 4U;
	i915_xd_pt_console_reason(&facts, "bounds", "K18: a framebuffer a pixel short of what the plane reads");
	facts = good;
	facts.boot_size = I915_XD_PT_FB_BYTES;
	i915_xd_pt_console_reason(&facts, NULL, "K19: a framebuffer exactly what the plane reads");

	/* The firmware's own plane (the takeover's record) must be the framebuffer the handoff describes. */
	facts = good;
	facts.fw_plane_stride = 119U;
	i915_xd_pt_console_reason(&facts, "stride-differs", "K21: the firmware's PLANE_STRIDE (119 units) is not the handoff's row (7680 bytes)");
	facts = good;
	facts.fw_plane_stride = I915_XD_PT_FW_PLANE_STRIDE | 0x00001000U;
	i915_xd_pt_console_reason(&facts, NULL, "K21b: only the units field of PLANE_STRIDE is compared");
	facts = good;
	facts.fw_plane_surface = 0x1000U;
	i915_xd_pt_console_reason(&facts, "surface-differs", "K22: the firmware's PLANE_SURF (0x1000) is not the framebuffer's first page");
	facts = good;
	facts.fb_first_page = 16U;
	facts.fw_plane_surface = 0x10000U;
	i915_xd_pt_console_reason(&facts, NULL, "K22b: the firmware's PLANE_SURF at page 16 matches a framebuffer that starts at page 16");
	facts = good;
	facts.fw_plane_ctl |= 0x00000400U;
	i915_xd_pt_console_reason(&facts, "firmware-tiled", "K23: a tiled firmware plane cannot be read at the handoff's pitch");
	facts = good;
	facts.fw_plane_read = 0;
	facts.fw_plane_stride = 119U;
	facts.fw_plane_surface = 0x1000U;
	facts.fw_plane_ctl |= 0x00000400U;
	i915_xd_pt_console_reason(&facts, NULL, "K24: a firmware plane that was not read skips the cross-check");
	facts = good;
	facts.fw_plane_ctl = I915_XD_PT_FW_PLANE_CTL & ~0x80000000U;
	facts.fw_plane_stride = 119U;
	i915_xd_pt_console_reason(&facts, NULL, "K24b: a firmware plane that is not enabled skips the cross-check");
}

/* The window of the hold: where a hold is, when it ends, and what it ends in. */
static void
i915_xd_pt_test_console_hold(void)
{
	struct i915_display *display;
	unsigned long irq;
	int started;
	int possible;

	/* A hold the shutdown ended does not start. */
	i915_xd_pt_console_setup();
	display = &i915_xd_pt_display;
	display->window.hold_ended = 1;
	irq = spin_lock_irqsave(&i915_xd_pt_device.irq_lock);
	started = drv_i915_present_hold_start(&i915_xd_pt_device);
	spin_unlock_irqrestore(&i915_xd_pt_device.irq_lock, irq);
	i915_host_check(started == 0 && display->window.holding == 0, "L1: a hold the shutdown ended does not start");
	display->window.hold_ended = 0;

	/* A hold that starts is prepared: the firmware's framebuffer can be shown, and nobody asked. */
	started = i915_xd_pt_console_hold();
	possible = display->window.console_possible;
	i915_host_check(started == 1 && display->window.holding == 1 && possible == 1 && display->window.console_asked == 0 && display->window.console_shown == 0,
			"L2: a hold starts and its preparation finds the firmware's framebuffer can be shown");
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_KEEP, "L3: a hold that has not run out and was not asked goes on");

	/* Ran out: the plane goes to the console picture. */
	display->window.hold_until = 0U;
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_CONSOLE, "L4: a hold that ran out, where the framebuffer can be shown, ends in the console picture");

	/* Ran out where it cannot be shown: the output is stopped as before. */
	display->window.console_possible = 0;
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_LEAVE, "L5: a hold that ran out, where the framebuffer cannot be shown, leaves the window");

	/* Asked, not run out. */
	display->window.hold_until = UINT64_MAX;
	display->window.console_asked = 1;
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_KEEP, "L6: a question the framebuffer cannot answer does not end the hold");
	display->window.console_possible = 1;
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_CONSOLE, "L7: the display core's question ends the hold in the console picture at once");

	/* A cut, the shutdown and an unplug end the hold whatever was asked. */
	display->window.hold_cut = 1;
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_LEAVE, "L8: a cut ends the hold though the core asked");
	display->window.hold_cut = 0;
	display->window.hold_ended = 1;
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_LEAVE, "L9: the shutdown ends the hold though the core asked");
	display->window.hold_ended = 0;
	display->window.unplugged = 1;
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_LEAVE, "L10: an unplug ends the hold");
	display->window.unplugged = 0;

	/* In the console picture: the hold does not run out, and the end of it is still the shutdown's or an unplug's. */
	display->window.console_shown = 1;
	display->window.hold_until = 0U;
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_KEEP, "L11: a plane in the console picture stays though the hold's time is past");
	display->window.hold_ended = 1;
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_LEAVE, "L12: the shutdown ends the console picture too");
	display->window.hold_ended = 0;
	display->window.holding = 0;
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_KEEP, "L13: nothing held, nothing to end");

	/* A hold prepared where the framebuffer cannot be shown (the handoff names other pages) says no. */
	i915_xd_pt_console_setup();
	i915_xd_pt_boot.physical_base = I915_XD_PT_FB_BASE + 0x1000U;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L14: a hold prepared with another handoff framebuffer cannot end in the console picture");
	i915_xd_pt_boot_error = ENODEV;
	i915_xd_pt_console_setup();
	i915_xd_pt_boot_error = ENODEV;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L15: a hold prepared with no handoff framebuffer cannot end in the console picture");
	i915_xd_pt_boot_error = 0;

	/* The handoff's pitch is in pixels: the preparation converts it, so the 5330's 1920 can be shown and a pitch given in bytes cannot. */
	i915_xd_pt_console_setup();
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 1, "L16: a hold prepared with the handoff's pitch of 1920 pixels can end in the console picture");
	i915_xd_pt_console_setup();
	i915_xd_pt_boot.pitch = 7680U;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L17: a pitch of 7680 (bytes put in the pixel field) cannot end in the console picture");
	i915_xd_pt_console_setup();
	i915_xd_pt_boot.pitch = 0x40000000U;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L18: a pitch whose bytes overflow 32 bits (to 0) cannot end in the console picture");
	/* An overflow that wraps to a plausible row (64 bytes, the unit the firmware plane here is made to show) is refused as well. */
	i915_xd_pt_console_setup();
	i915_xd_pt_boot.pitch = 0x40000010U;
	display->xd.firmware.pipe[0].plane_stride = 1U;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L18b: a pitch whose bytes wrap to 64 cannot end in the console picture");

	/* The takeover's record of the firmware's plane is read: a stride of another size, another surface, a tiled plane say no; a firmware that drove no output is skipped. */
	i915_xd_pt_console_setup();
	display->xd.firmware.pipe[0].plane_stride = 119U;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L19: a firmware plane stride that is not the handoff's row cannot end in the console picture");
	i915_xd_pt_console_setup();
	display->xd.firmware.pipe[0].plane_surface = 0x1000U;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L20: a firmware plane surface that is not the framebuffer's first page cannot end in the console picture");
	i915_xd_pt_console_setup();
	display->xd.firmware.pipe[0].plane_ctl |= 0x00000400U;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L21: a tiled firmware plane cannot end in the console picture");
	i915_xd_pt_console_setup();
	display->xd.firmware.pipe[0].plane_stride = 119U;
	display->xd.firmware.output = I915_XD_FW_OUTPUT_NONE;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 1, "L22: a firmware that drove no output has no plane record to check against");
	i915_xd_pt_console_setup();
	display->xd.firmware.pipe[0].plane_stride = 119U;
	i915_host_check(display->xd.firmware.pipe[0].state == I915_XD_FW_PIPE_DARK && display->xd.firmware.lit_pipes == 0U, "L22a: the setup is the takeover's state: the pipe dark, no pipe lit");
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L22b: the record is checked although the takeover's stop left the pipe dark");
	i915_xd_pt_console_setup();
	display->xd.firmware.pipe[0].plane_stride = 119U;
	display->xd.firmware.pipe[0].state = I915_XD_FW_PIPE_LIT;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L22c: the record is checked whatever the pipe's state is (lit, as before the takeover's stop)");
	i915_xd_pt_console_setup();
	display->xd.firmware.pipe[0].plane_stride = 121U;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 0, "L23: a firmware plane stride of 121 units (7744 bytes) is not the handoff's row (7680 bytes)");
	i915_xd_pt_console_setup();
	display->xd.firmware.pipe[0].plane_stride = 120U;
	started = i915_xd_pt_console_hold();
	i915_host_check(started == 1 && display->window.console_possible == 1, "L23b: a firmware plane stride of 120 units is the handoff's row, after the takeover has stopped the pipe");
}

/* The display core's question, and the worker's flip that answers it. */
static void
i915_xd_pt_test_console_op(void)
{
	struct kern_boot_framebuffer surface;
	struct i915_display *display;
	int error;
	unsigned wakes;

	/* A node without a display, a handoff that is another device's, none at all. */
	i915_xd_pt_console_setup();
	display = &i915_xd_pt_display;
	i915_xd_pt_device.display = NULL;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == ENODEV, "N1: a node without a display holds no screen");
	i915_xd_pt_device.display = display;
	i915_xd_pt_boot.physical_base = 0xc0000000ULL;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == ENODEV, "N2: a handoff framebuffer in other pages is another device's");
	i915_xd_pt_boot_error = ENODEV;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == ENODEV, "N3: no handoff framebuffer is nobody's");
	i915_xd_pt_boot_error = 0;
	i915_xd_pt_boot.physical_base = I915_XD_PT_FB_BASE;

	/* No hold: the output does not hold the last picture, so the console cannot come back through this path (a stale answer of the preparation is not a hold). */
	display->window.console_possible = 1;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY && display->window.console_asked == 0 && i915_xd_pt_wake_calls == 0U, "N4: with no hold the question is EBUSY and nobody is woken");
	display->window.console_possible = 0;

	/* A hold that cannot end in the console picture: the question is EBUSY and asks nothing. */
	(void)i915_xd_pt_console_hold();
	display->window.console_possible = 0;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY && display->window.console_asked == 0 && i915_xd_pt_wake_calls == 0U, "N5: a hold that cannot show the framebuffer is not asked to");
	display->window.console_possible = 1;

	/* A display that failed, and a lease: EBUSY without asking. */
	display->window.display_failed = 1;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY && display->window.console_asked == 0 && i915_xd_pt_wake_calls == 0U, "N6: a failed display answers EBUSY and asks nothing");
	display->window.display_failed = 0;
	display->rd.owner = &i915_xd_pt_no_object;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY && display->window.console_asked == 0 && i915_xd_pt_wake_calls == 0U, "N7: a lease answers EBUSY and asks nothing");
	display->rd.owner = NULL;

	/* The hold ends with the question: EINPROGRESS now (the return is under way), the worker woken once, the core told when the plane flips. */
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EINPROGRESS && display->window.console_asked == 1 && i915_xd_pt_wake_calls == 1U && i915_xd_pt_ready_calls == 0U,
			"N8: the question during a hold ends the hold: EINPROGRESS, the flag set, the worker woken");
	wakes = i915_xd_pt_wake_calls;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EINPROGRESS && wakes == i915_xd_pt_wake_calls, "N9: asked again before the flip, EINPROGRESS again and the worker is not woken again");

	/* While the flip is to come: a lease, a failed display and a cut hold are EBUSY, never "in progress". */
	display->rd.owner = &i915_xd_pt_no_object;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY && wakes == i915_xd_pt_wake_calls, "N9a: a lease while the flip is to come answers EBUSY");
	display->rd.owner = NULL;
	display->window.display_failed = 1;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY && wakes == i915_xd_pt_wake_calls, "N9b: a failed display while the flip is to come answers EBUSY");
	display->window.display_failed = 0;
	display->window.hold_cut = 1;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY && wakes == i915_xd_pt_wake_calls, "N9c: a cut hold is not coming back: EBUSY");
	display->window.hold_cut = 0;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EINPROGRESS && wakes == i915_xd_pt_wake_calls, "N9d: the cut cleared, the flip is to come again: EINPROGRESS");
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_CONSOLE, "N10: the worker sees the hold end in the console picture");

	/* The flip: the plane to the firmware's pages, the core told to ask again. */
	drv_i915_present_hold_console(&i915_xd_pt_device);
	i915_host_check(display->window.console_shown == 1 && display->window.console_asked == 0 && display->window.hold_cut == 0 &&
			display->window.hold_until == UINT64_MAX && i915_xd_pt_ready_calls == 1U,
			"N11: the flip is done: the plane is the console's, the core is told to ask again, the hold does not run out");
	i915_host_check(i915_xd_fake_get(I915_XD_PT_PLANE_SURF_A) == 0U && i915_xd_fake_get(I915_XD_PT_PLANE_STRIDE_A) == 7680U / 64U &&
			i915_xd_fake_get(I915_XD_PT_PLANE_CTL_A) == I915_XD_PT_CTL_5330,
			"N12: the plane scans the firmware's pages at the firmware's pitch (the handoff's 1920 pixels written as 120 units of 64 bytes, not 30)");
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_KEEP, "N13: the plane stays in the console picture");

	/* The answer: yes, with the handoff framebuffer as the screen. */
	memset(&surface, 0, sizeof(surface));
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == 0 && surface.physical_base == I915_XD_PT_FB_BASE && surface.width == 1920U && surface.pitch == I915_XD_PT_PITCH_PIXELS,
			"N14: shown, the question is answered yes with the boot framebuffer");
	display->window.console_asked = 1;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == 0, "N14a: shown, a question flag left set does not make the answer \"in progress\"");
	display->window.console_asked = 0;

	/* A lease, a failed display, a plane that is not on the pages: no. */
	display->rd.owner = &i915_xd_pt_no_object;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY, "N15: a lease while the plane is the console's answers EBUSY");
	display->rd.owner = NULL;
	display->window.display_failed = 1;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY, "N16: a failed display while the plane is the console's answers EBUSY");
	display->window.display_failed = 0;
	i915_xd_fake_set(I915_XD_PT_PLANE_SURFLIVE_A, I915_XD_PT_SURF_A);
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY, "N17: a plane the register shows on buffer A is not the console's");
	i915_xd_fake_set(I915_XD_PT_PLANE_SURFLIVE_A, 0U);
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == 0, "N18: the register shows surface 0 again: the console's");
	i915_xd_pt_model.hooks.read32 = NULL;
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY, "N19: a register that cannot be read is not surface 0");
	i915_xd_pt_model.hooks.read32 = i915_xd_pt_read32_live;

	/* A flip that cannot be made: the framebuffer changed under the hold. */
	i915_xd_pt_console_setup();
	(void)i915_xd_pt_console_hold();
	i915_xd_pt_boot.width = 1366U;
	drv_i915_present_hold_console(&i915_xd_pt_device);
	i915_host_check(display->window.console_shown == 0 && display->window.hold_cut == 1 && i915_xd_pt_ready_calls == 0U &&
			i915_xd_fake_get(I915_XD_PT_PLANE_SURF_A) == I915_XD_PT_SURF_A,
			"N20: a handoff framebuffer that changed ends the hold as a cut: nothing flipped, the core not told");
	i915_host_check(i915_xd_pt_console_over() == I915_PRESENT_HOLD_LEAVE, "N21: the cut leaves the window");
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY, "N21a: after the flip was refused (cut) the question is EBUSY, not in progress");

	/* A flip that does not latch: the model's live surface does not follow the surface. */
	i915_xd_pt_console_setup();
	(void)i915_xd_pt_console_hold();
	i915_xd_fake_rule_call(I915_XD_PT_PLANE_SURF_A, i915_xd_pt_hold_live, NULL);
	drv_i915_present_hold_console(&i915_xd_pt_device);
	i915_host_check(display->window.console_shown == 0 && display->window.hold_cut == 1 && i915_xd_pt_ready_calls == 0U,
			"N22: a flip that does not latch ends the hold as a cut: the core is not told");

	/* A flip that latched, whose live surface then reads another page: cut, never shown. */
	i915_xd_pt_console_setup();
	(void)i915_xd_pt_console_hold();
	i915_xd_pt_live_reads = 0U;
	drv_i915_present_hold_console(&i915_xd_pt_device);
	error = (int)i915_xd_pt_live_reads;
	i915_host_check(display->window.console_shown == 1 && error >= 1, "N23: the live surface is read from the register while the flip is made");
	i915_xd_pt_console_setup();
	(void)i915_xd_pt_console_hold();
	i915_xd_pt_live_stale_from = (unsigned)error;
	i915_xd_pt_live_reads = 0U;
	drv_i915_present_hold_console(&i915_xd_pt_device);
	i915_host_check(display->window.console_shown == 0 && display->window.hold_cut == 1 && i915_xd_pt_ready_calls == 0U,
			"N24: a plane whose live surface is not the firmware's pages after the flip is never reported shown");

	/* A hold ended meanwhile has nothing to show: nothing is written. */
	i915_xd_pt_console_setup();
	(void)i915_xd_pt_console_hold();
	display->window.hold_ended = 1;
	drv_i915_present_hold_console(&i915_xd_pt_device);
	i915_host_check(display->window.console_shown == 0 && display->window.hold_cut == 0 && i915_xd_fake_get(I915_XD_PT_PLANE_SURF_A) == I915_XD_PT_SURF_A,
			"N25: a hold the shutdown ended meanwhile is not flipped");

	/* The last lease's flip still armed: it latches first, then the console flip is made. */
	i915_xd_pt_console_setup();
	(void)i915_xd_pt_console_hold();
	{
		struct i915_xd_picture_flip armed;

		error = drv_i915_xd_picture_flip_nowait(&i915_xd_pt_pictures, I915_XD_PICTURE_RESIDENT, I915_XD_PT_SURF_B, &armed);
	}
	drv_i915_present_hold_console(&i915_xd_pt_device);
	i915_host_check(error == I915_XD_PICTURE_OK && display->window.console_shown == 1 && i915_xd_fake_get(I915_XD_PT_PLANE_SURF_A) == 0U,
			"N26: a flip of the ended lease that is armed latches first: the console flip is made after it");

	/* A framebuffer that does not start at page 0 and has a longer row: its pages and its pitch are the plane's. */
	i915_xd_pt_console_setup();
	display->xd.firmware.fb_first_page = 16U;
	i915_xd_pt_boot.pitch = 2048U;
	i915_xd_pt_boot.size = 8192U * 1080U;
	display->xd.firmware.pipe[0].plane_stride = 8192U / 64U;
	display->xd.firmware.pipe[0].plane_surface = 0x10000U;
	(void)i915_xd_pt_console_hold();
	display->window.console_asked = 1;
	drv_i915_present_hold_console(&i915_xd_pt_device);
	i915_host_check(display->window.console_shown == 1 && i915_xd_fake_get(I915_XD_PT_PLANE_SURF_A) == 0x10000U &&
			i915_xd_fake_get(I915_XD_PT_PLANE_STRIDE_A) == 8192U / 64U,
			"N27: the plane is given the framebuffer's first page and its own row length");
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == 0 && surface.pitch == 2048U, "N28: the question is answered yes for a framebuffer at its first page");
	i915_xd_fake_set(I915_XD_PT_PLANE_SURFLIVE_A, 0U);
	error = drv_i915_present_console_surface(&i915_xd_pt_device, &surface);
	i915_host_check(error == EBUSY, "N29: the plane on page 0 is not the framebuffer that starts at page 16");

	/* The live register cannot be read at the end of the flip (no power reference): never reported shown. */
	i915_xd_pt_console_setup();
	(void)i915_xd_pt_console_hold();
	i915_xd_pt_power_gets = 0U;
	drv_i915_present_hold_console(&i915_xd_pt_device);
	wakes = i915_xd_pt_power_gets;
	i915_host_check(display->window.console_shown == 1 && wakes >= 1U, "N30: the flip takes a power reference for the live read");
	i915_xd_pt_console_setup();
	(void)i915_xd_pt_console_hold();
	i915_xd_pt_power_gets = 0U;
	i915_xd_pt_power_fail_from = wakes;
	drv_i915_present_hold_console(&i915_xd_pt_device);
	i915_xd_pt_power_fail_from = 0U;
	i915_host_check(display->window.console_shown == 0 && display->window.hold_cut == 1 && i915_xd_pt_ready_calls == 0U,
			"N31: a live surface that cannot be read after the flip is a surface of nobody's: cut, never shown");
}

/* The window's end with the plane on the firmware's pages: the plane goes back to a black buffer A. */
static void
i915_xd_pt_test_console_end(void)
{
	struct i915_display *display;
	unsigned long irq;
	uint32_t surface;
	unsigned writes;
	unsigned flushes;
	int error;
	int live_error;

	/* In the console picture, as the flip left it. */
	i915_xd_pt_console_setup();
	display = &i915_xd_pt_display;
	(void)i915_xd_pt_console_hold();
	display->window.console_asked = 1;
	drv_i915_present_hold_console(&i915_xd_pt_device);
	i915_host_check(display->window.console_shown == 1, "E1: the plane is in the console picture");

	/* The window's end: buffer A is black and the plane is on it, latched. */
	drv_i915_present_console_leave(display);
	surface = 0xdeadbeefU;
	live_error = drv_i915_xd_picture_live_surface(&i915_xd_pt_pictures, I915_XD_PICTURE_RESIDENT, &surface);
	error = display->window.console_shown;
	i915_host_check(error == 0 && display->window.console_asked == 0 && live_error == 0 && surface == I915_XD_PT_SURF_A && i915_xd_fake_get(I915_XD_PT_PLANE_SURF_A) == I915_XD_PT_SURF_A &&
			display->resident_front == 0U,
			"E2: the plane is taken off the firmware's pages onto buffer A, which the run began and ends with");
	i915_host_check(i915_xd_pt_pixels[0] == 0xff000000U && i915_xd_pt_pixels[1920U * 1079U / 1U + 1919U] == 0xff000000U && i915_xd_pt_flush_calls >= 1U,
			"E3: buffer A was made opaque black and published before the plane went to it");
	i915_host_check(i915_xd_fake_get(I915_XD_PT_PLANE_STRIDE_A) == 7680U / 64U && i915_xd_fake_get(I915_XD_PT_PLANE_CTL_A) == I915_XD_PT_CTL_5330,
			"E4: the plane is back at the driver's pitch and byte order");

	/* The end is done once: nothing is flipped again for a plane that is not on the pages. */
	writes = i915_xd_fake_writes();
	flushes = i915_xd_pt_flush_calls;
	drv_i915_present_console_leave(display);
	i915_host_check(i915_xd_fake_writes() == writes && i915_xd_pt_flush_calls == flushes && display->resident_front == 0U,
			"E5: a plane that is not in the console picture is left alone at the window's end: no register written, nothing published");

	/* The question after the end: no (the plane is on a driver buffer). */
	irq = spin_lock_irqsave(&i915_xd_pt_device.irq_lock);
	display->window.console_shown = 0;
	spin_unlock_irqrestore(&i915_xd_pt_device.irq_lock, irq);
}
