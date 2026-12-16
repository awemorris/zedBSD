/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The flip display of a display 9 node (xd9-flip.c).
 *
 * A display 9 node keeps the mode the firmware set.  When the
 * firmware lit exactly one pipe whose first plane scans out a linear
 * XRGB8888 surface, the boot framebuffer display (bootfb.c) shows the
 * desktop by flipping that plane instead of copying every frame into the
 * firmware's framebuffer: to the presented frame itself when the plane
 * can scan it out (zero-copy), else to the one of two buffers of the
 * driver's own the plane does not show, after the GPU drew the frame
 * into it.  The plane's surface register is pointed at it, which takes
 * effect at the next vertical blank, with the plane's byte order set to
 * the surface's.  The pipe's cursor plane shows the lease holder's cursor.
 * The mode, the clocks and the plane's size and format stay the
 * firmware's; the watermarks are the firmware's until the
 * cursor plane or an external display needs its part of the display
 * buffer (xd9-outputs.c).
 */

#ifndef DRIVERS_GPU_I915_DISPLAY_XD9_FLIP_H
#define DRIVERS_GPU_I915_DISPLAY_XD9_FLIP_H

#include <stdint.h>

struct gpu_display_cursor_image;
struct gpu_display_present;
struct i915_device;
struct i915_gem_object;
struct i915_xd_vbt_panel;
struct i915_xd_io;
struct i915_xd9_panel;

/* How long a flip may take to latch before the flips are given up: six frames at 60 Hz. */
#define I915_XD9_FLIP_LATCH_MS		100U

/* The scratch pages the display window keeps on each side of a buffer (the scanout buffer's VT-d guard). */
#define I915_XD9_FLIP_GUARD_PAGES	168U

/* The pages a buffer's 256 KiB alignment may skip in the display window. */
#define I915_XD9_FLIP_ALIGN_PAGES	64U

/* How many presented frames may be bound for direct scanout at once. */
#define I915_XD9_FLIP_DIRECT_SLOTS	4U

/*
 * The longest row a linear surface of the plane may have, in bytes
 * (display 9 before display 13).
 *
 * Value referenced: Linux v6.8.12
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (skl_plane_max_stride).
 */
#define I915_XD9_FLIP_MAX_STRIDE	32768U

/* The surface alignment of a linear surface, and the stride's unit, in bytes. */
#define I915_XD9_FLIP_SURF_ALIGN	(256U * 1024U)
#define I915_XD9_FLIP_STRIDE_UNIT	64U

/*
 * One presented frame as the direct scanout check sees it: its extent,
 * row bytes and format (GPU_PIXEL_*), its byte offset in its storage, the
 * storage's bytes and the physical address of its first byte, whether it
 * was presented as a shared allocation (GPU_DISPLAY_PRESENT_BLOB), and the
 * highest physical address the display reaches.  A presented frame is
 * always linear: the present carries no tiling.
 */
struct i915_xd9_flip_frame {
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
	uint64_t offset;
	uint64_t bytes;
	uint64_t physical;
	int shared;
	uint64_t max_address;
};

/*
 * The plane registers the console's check compares: the live surface's
 * address, and the stride, control and size registers.
 */
struct i915_xd9_flip_plane {
	uint32_t surface;
	uint32_t stride;
	uint32_t control;
	uint32_t size;
};

/*
 * ==== The arithmetic (host-tested) ====
 */

/* Decides whether the plane shows the firmware's picture again from the registers read now and the firmware's. */
int drv_i915_xd9_flip_plane_is_firmware(int kept, int mode_restored, int panel_off, const struct i915_xd9_flip_plane *live, const struct i915_xd9_flip_plane *firmware);

/* Decides whether a lease's end lights the panel before the firmware's surface goes back: the flips run and the panel is dark. */
int drv_i915_xd9_flip_lease_end_lights(int ready, int panel_off);

/* Reports the display window pages two buffers of the given size need. */
unsigned drv_i915_xd9_flip_window_pages(uint32_t buffer_bytes);

/* Reports the display window pages the panel needs: its two buffers, the direct frames and the cursor's two buffers. */
unsigned drv_i915_xd9_flip_panel_window_pages(uint32_t buffer_bytes);

/* Reports why a frame cannot be scanned out directly by the plane, or NULL with the pages of its storage the plane reads and their byte order. */
const char *drv_i915_xd9_flip_direct_check(const struct i915_xd9_flip_frame *frame, uint32_t plane_width, uint32_t plane_height, unsigned *first_page, unsigned *pages, int *rgbx);

/* Reports the plane's control for a surface of a byte order: the firmware's with the order bit. */
uint32_t drv_i915_xd9_flip_plane_control(uint32_t firmware_control, int rgbx);

/* Reports the plane's control for the panel lit again: the firmware's with the surface's byte order. */
uint32_t drv_i915_xd9_flip_relight_control(uint32_t firmware_control, int rgbx);

/* Encodes a cursor position (the image's top-left corner) as the cursor's position register holds it. */
uint32_t drv_i915_xd9_cursor_position(int32_t x, int32_t y);

/* Reports nonzero when a 64x64 cursor at a position shows any pixel on a pipe of the given extent. */
int drv_i915_xd9_cursor_visible(int32_t x, int32_t y, uint32_t width, uint32_t height);

/* Shows the cursor plane at a position on a base, or turns it off; the base's write arms the change. */
void drv_i915_xd9_cursor_program(struct i915_xd_io *io, unsigned pipe, int show, int32_t x, int32_t y, uint32_t base);

/*
 * ==== The node (bootfb.c calls these under the display's lease mutex) ====
 */

/* Reads the firmware's display and makes the two buffers; 0 when the flips are used. */
int drv_i915_xd9_flip_start(struct i915_device *device, uint64_t fb_physical);

/* Reports the extent and the refresh the flips show. */
void drv_i915_xd9_flip_extent(uint32_t *width, uint32_t *height, uint32_t *refresh_millihz);

/* Reads the flipped panel pipe's PIPE_FRMCOUNT; returns 0 or ENOENT. */
int drv_i915_xd9_flip_frame_count(uint32_t *frame);

/* Describes the flipped panel for the external outputs: 0, or ENOENT without flips or a measured pixel clock. */
int drv_i915_xd9_flip_panel(struct i915_xd9_panel *panel);

/* Readies the buffers and the flip interrupt for a new lease. */
void drv_i915_xd9_flip_claim(struct i915_device *device);

/* Draws a frame into the buffer the plane does not show and flips to it (see drv_i915_xd9_flip_failed for its errors). */
int drv_i915_xd9_flip_present(struct i915_device *device, void *session, void *object, const struct gpu_display_present *request);

/* Waits until the newest flip has latched; reports the tick it latched at. */
int drv_i915_xd9_flip_wait(uint64_t *latched_tick);

/* Reports nonzero when the error a presentation or a wait just returned was the flips' own. */
int drv_i915_xd9_flip_failed(void);

/* Checks after a sleep in D0 that the flipped panel still runs, and recovers it if off. */
void drv_i915_xd9_flip_resume(struct i915_device *device);

/* Stores the VBT panel description for panel power sequencing and fallback modes. */
void drv_i915_xd9_panel_set_vbt(const struct i915_xd_vbt_panel *vbt);

/* Turns the built-in panel off cleanly. */
int drv_i915_xd9_panel_off(struct i915_device *device);

/* Turns the built-in panel on at its active mode (native or pipe-scaled). */
int drv_i915_xd9_panel_on(struct i915_device *device);

/* Changes the built-in panel's active source dimensions (native or pipe-scaled). */
int drv_i915_xd9_panel_set_mode(struct i915_device *device, uint32_t width, uint32_t height);

/* Lights the panel at the end of a lease when it is dark; returns 0, or the error of the lighting (logged). */
int drv_i915_xd9_flip_light_panel(struct i915_device *device);

/* Gives the plane back the firmware's surface at the end of a lease. */
int drv_i915_xd9_flip_release(struct i915_device *device);

/* Reports nonzero when the panel's plane shows the firmware's picture, as it does when the flips never ran. */
int drv_i915_xd9_flip_shows_firmware(void);

/* Gives the flips up for the rest of the boot after a flip did not latch. */
void drv_i915_xd9_flip_stop(struct i915_device *device);

/* Frees the buffers once the plane is shown not to read them. */
void drv_i915_xd9_flip_fini(struct i915_device *device);

/* Acknowledges the flip's pipe interrupt and wakes the waiter; runs in the interrupt handler. */
void drv_i915_xd9_flip_irq(uint32_t master_ctl);

/*
 * ==== The cursor plane (bootfb.c calls these under the display's lease mutex, the lease checked) ====
 */

/* Reports nonzero when the flipped panel's cursor plane has its buffers (any context). */
int drv_i915_xd9_flip_cursor_ready(void);

/* Reports and records whether the cursor plane has its part of the display buffer and its watermarks. */
int drv_i915_xd9_flip_cursor_planned(void);
void drv_i915_xd9_flip_cursor_set_planned(void);

/* Takes a new cursor image; a shown cursor shows it from the next vertical blank. */
int drv_i915_xd9_flip_cursor_set(const struct i915_gem_object *storage, const struct gpu_display_cursor_image *request);

/* Shows the cursor image at a position, or hides it. */
int drv_i915_xd9_flip_cursor_move(int32_t x, int32_t y);
void drv_i915_xd9_flip_cursor_hide(void);

/* Hides the cursor and forgets its image, for a new lease or the end of one. */
void drv_i915_xd9_flip_cursor_reset(void);

#endif /* DRIVERS_GPU_I915_DISPLAY_XD9_FLIP_H */
