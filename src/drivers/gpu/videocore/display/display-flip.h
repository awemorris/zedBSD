/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Display lists made from the recorded plane state, within the boot display's established mode. */
#ifndef KERN_DRIVERS_GPU_BCM2711_DISPLAY_FLIP_H
#define KERN_DRIVERS_GPU_BCM2711_DISPLAY_FLIP_H

#include <stdbool.h>
#include <stdint.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/waitq.h>

#include "drivers/gpu/videocore/bcm2711-gpu.h"

/*
 * Three private SRAM lists while the boot console list stays intact: the
 * adopted one, one published but not yet seen adopted, and one that may
 * replace it before the hardware takes it.
 */
#define BCM2711_FLIP_SLOTS 3U

/* The slot index that stands for the boot console list. */
#define BCM2711_FLIP_NO_SLOT 3U

/* The borrowed images waiting for the adoption that lets them go. */
#define BCM2711_FLIP_RETIRING 16U

/* The overlay planes between the primary and the cursor (planes 1 and 2 of a commit). */
#define BCM2711_FLIP_OVERLAYS 2U

/* The primary and the overlays: the planes a commit names. */
#define BCM2711_FLIP_PLANES (1U + BCM2711_FLIP_OVERLAYS)

/*
 * The formats of a recorded plane's image (drv_bcm2711_boot_screen.format):
 * RGB32 with blue or red in the lowest byte, and two-plane NV12 in linear
 * rows, which only an overlay of a backend that encodes it may show.
 */
#define BCM2711_FLIP_FORMAT_BGRA 0U
#define BCM2711_FLIP_FORMAT_RGBA 1U
#define BCM2711_FLIP_FORMAT_NV12 2U

/* A shared allocation a recorded plane borrows (buffer.h). */
struct bcm2711_buffer;

/*
 * Who may change the planes: the open holding the display lease and the
 * lease, or no open and lease zero while nothing leases the display (the
 * driver's own checks at boot use that).
 */
struct bcm2711_flip_owner {
	const void *session;
	uint64_t lease;
};

/*
 * The cursor plane drawn above a composed frame: an unscaled image of at most
 * 64x64 pixels with premultiplied alpha, in contiguous RAM below one GiB that
 * stays unchanged while a list names it.  x and y place its top-left corner
 * and may lie partly outside the output, which clips it.
 */
struct bcm2711_flip_cursor {
	bool shown;
	uint32_t physical;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t format;
	int32_t x;
	int32_t y;
};

/*
 * The primary plane: an unscaled image placed at (x, y) over the console,
 * opaque or with premultiplied alpha.  An opaque image that covers the whole
 * output hides the console, which is then left out of the list.  hold is the
 * borrowed allocation the recorded state keeps (NULL for driver-owned
 * storage); it goes when a later record replaces the plane and a list made
 * after that is adopted.
 */
struct bcm2711_flip_primary {
	bool shown;
	bool premultiplied;
	uint32_t x;
	uint32_t y;
	struct drv_bcm2711_boot_screen frame;
	struct bcm2711_buffer *hold;
};

/*
 * One overlay plane: an unscaled part of an image with premultiplied alpha,
 * or of an NV12 picture.  frame describes the whole image (physical is its
 * first pixel, size every byte the planes read); the source rectangle
 * inside it is shown at the destination rectangle inside the output.  An
 * NV12 picture's CbCr rows start chroma_offset bytes after its first
 * pixel, and colour (GPU_IMAGE_NV12_BT*) and full_range say how its
 * samples convert.  below stacks the overlay under the primary, which then
 * lets it through its transparent pixels.  hold is the borrowed
 * allocation, as for the primary.
 */
struct bcm2711_flip_overlay {
	bool shown;
	bool below;
	struct drv_bcm2711_boot_screen frame;
	uint32_t chroma_offset;
	uint32_t colour;
	bool full_range;
	struct bcm2711_buffer *hold;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_x;
	uint32_t dst_y;
	uint32_t dst_width;
	uint32_t dst_height;
};

/*
 * One plane's new state in a commit (GPU_DISPLAY_COMMIT): plane 0 is the
 * primary.  image says frame and hold name a new image (the caller's
 * reference), with an NV12 picture's chroma_offset, colour and full_range
 * as in an overlay; otherwise the plane keeps its image.  below stacks an
 * overlay under the primary.  recorded is the outcome: false when a later
 * serial of the plane was recorded before (DROPPED), and the caller then
 * keeps its reference.
 */
struct bcm2711_flip_change {
	uint32_t plane;
	uint64_t serial;
	bool shown;
	bool below;
	bool image;
	struct drv_bcm2711_boot_screen frame;
	uint32_t chroma_offset;
	uint32_t colour;
	bool full_range;
	struct bcm2711_buffer *hold;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_x;
	uint32_t dst_y;
	uint32_t dst_width;
	uint32_t dst_height;
	bool recorded;
};

/*
 * One SRAM list slot: used while the hardware may read the list (the adopted
 * list and the published ones not yet seen adopted), with the state number
 * it was made from and the images it names.
 */
struct bcm2711_flip_slot {
	bool used;
	uint64_t serial;
	bool has_frame;
	struct drv_bcm2711_boot_screen frame;
	uint32_t cursor_image;
};

/* A borrowed image replaced by the record numbered serial; it goes once that record's list is adopted. */
struct bcm2711_flip_retiring {
	struct bcm2711_buffer *hold;
	uint64_t serial;
};

/*
 * One display's plane state and lists, alive until shutdown.
 *
 * guard protects every field below it against the vblank IRQ and the
 * recording threads.  The recorded state (owner, primary, cursor) is the
 * truth; a list is made from all of it, so a change is a new state number
 * (state_serial) and lists carry the number they were made from.
 * list_serial is the number of the newest list written, adopted_serial the
 * highest number shown by an adopted list (every lower record is then shown
 * or replaced by a shown one).  clock_mutex serializes firmware clock
 * requests, which sleep, and is taken before the guard.
 */
struct bcm2711_flip_state {
	struct spinlock guard;
	struct mutex clock_mutex;
	struct wait_queue adoption_waitq;
	bool initialized;
	bool attached;
	bool uncertain;
	bool restoring;
	const void *owner;
	uint64_t lease;
	bool revoking;
	struct bcm2711_flip_primary primary;
	struct bcm2711_flip_overlay overlays[BCM2711_FLIP_OVERLAYS];
	struct bcm2711_flip_cursor cursor;

	/*
	 * plane_serials[p] is the last serial a commit recorded for plane p (zero
	 * at a lease's start); planes_generation counts primary and
	 * overlay records, so a commit can tell its checked view is still the
	 * state (cursor records do not move it).
	 */
	uint64_t plane_serials[BCM2711_FLIP_PLANES];
	uint64_t planes_generation;
	uint64_t state_serial;
	uint64_t list_serial;
	uint64_t adopted_serial;
	uint32_t active_list;
	uint32_t active_slot;
	uint32_t pending[2];
	uint32_t pending_count;
	bool console_pending;
	struct bcm2711_flip_slot slots[BCM2711_FLIP_SLOTS];
	struct bcm2711_flip_retiring retiring[BCM2711_FLIP_RETIRING];
	uint32_t retiring_count;
	uint64_t frame_sequence;
	uint64_t adopted_ticks;
	uint32_t core_hz;

	/* The first list with an NV12 overlay was logged (its words, once a boot). */
	bool nv12_logged;
};

/* A caller-owned copy of the state's progress and of its primary plane. */
struct bcm2711_flip_status {
	bool uncertain;
	uint32_t active_list;
	uint32_t pending_count;
	uint32_t retiring_count;
	uint64_t frame_sequence;
	uint64_t adopted_serial;
	struct bcm2711_flip_primary primary;
};

/* The driver keeps this owner and its mapped registers alive throughout use. */
struct bcm2711_display;

/* Initialization precedes IRQ publication; it must never reset a live owner. */
void bcm2711_display_flip_init(struct bcm2711_display *display);

/* Attachment requires a successful initial scanout and sole ownership of HVS channel zero. */
int bcm2711_display_flip_attach(struct bcm2711_display *display);

/* Registration unwind may detach only at the confirmed, unheld console list. */
int bcm2711_display_flip_detach(struct bcm2711_display *display);

/* Gives the planes to a new lease, with the cursor hidden. */
void bcm2711_display_flip_own(struct bcm2711_display *display, const struct bcm2711_flip_owner *owner);

/* Starts ending a lease: later records fail and waiters return; EINVAL when the lease is not the owner's. */
int bcm2711_display_flip_revoke(struct bcm2711_display *display, const struct bcm2711_flip_owner *owner);

/* Gives the planes back to the driver once the console is restored. */
void bcm2711_display_flip_disown(struct bcm2711_display *display);

/* Tells whether an owner may change the planes now: 0, or EBUSY. */
int bcm2711_display_flip_owned(struct bcm2711_display *display, const struct bcm2711_flip_owner *owner);

/*
 * Records the primary plane and returns the record's number without waiting.
 * On success the state takes the caller's reference in primary->hold.
 * May sleep for the clock; never call from IRQ or while holding a lock.
 */
int bcm2711_display_flip_record(struct bcm2711_display *display, const struct bcm2711_flip_owner *owner, const struct bcm2711_flip_primary *primary, uint64_t *serial);

/*
 * Waits until a list showing the record numbered serial, or a later one, is
 * adopted (at most 100 ms, ETIMEDOUT then, and the borrowed images stay
 * until the console is restored); EBUSY when the lease ends meanwhile.
 */
int bcm2711_display_flip_wait(struct bcm2711_display *display, const struct bcm2711_flip_owner *owner, uint64_t serial);

/*
 * Records the planes of a commit at once and returns the record's number
 * (the state's number when nothing was recorded) and the adopted number,
 * without waiting.  On success the state takes the reference of every
 * recorded change's hold; ENOSPC when the planes would exceed the output's
 * bandwidth or the overlays' limits, EAGAIN when the record could not be
 * made for now (every place for replaced images is taken, or other records
 * kept coming; asked again a refresh later it may go), and then nothing
 * changed.
 */
int bcm2711_display_flip_commit(struct bcm2711_display *display, const struct bcm2711_flip_owner *owner, struct bcm2711_flip_change *changes, uint32_t count, uint64_t *serial, uint64_t *adopted);

/*
 * Waits until the record numbered serial is adopted (GPU_DISPLAY_WAIT): at
 * most timeout ticks, interruptibly; EAGAIN with no time and no adoption.
 * A timeout leaves nothing uncertain.  Reports the adopted number and the
 * time of the last adoption.
 */
int bcm2711_display_flip_wait_number(struct bcm2711_display *display, const struct bcm2711_flip_owner *owner, uint64_t serial, uint64_t timeout, uint64_t *adopted, uint64_t *adopted_ticks);

/* Records a full-screen opaque frame of the driver's own and waits for its adoption. */
int bcm2711_display_flip_present(struct bcm2711_display *display, const struct drv_bcm2711_boot_screen *frame);

/* Records an unscaled frame of the driver's own over the console and waits for its adoption. */
int bcm2711_display_flip_compose(struct bcm2711_display *display, const struct drv_bcm2711_boot_screen *frame, uint32_t x, uint32_t y, bool premultiplied);

/*
 * Records the cursor and shows it from a coming refresh boundary without
 * waiting.  The image must stay unchanged while
 * bcm2711_display_flip_cursor_named says it is named.
 */
int bcm2711_display_flip_cursor(struct bcm2711_display *display, const struct bcm2711_flip_owner *owner, const struct bcm2711_flip_cursor *cursor);

/* Tells whether a list the hardware may read or the recorded cursor names a cursor image. */
bool bcm2711_display_flip_cursor_named(struct bcm2711_display *display, uint32_t physical);

/* How a frame's storage is named: not at all, only by lists the hardware may read, or by the recorded primary. */
#define BCM2711_FLIP_FRAME_FREE		0U
#define BCM2711_FLIP_FRAME_LISTED	1U
#define BCM2711_FLIP_FRAME_RECORDED	2U
unsigned bcm2711_display_flip_frame_use(struct bcm2711_display *display, uint64_t physical, uint64_t bytes);

/* Waits, at most 100 ms, until no list the hardware may read names the storage. */
int bcm2711_display_flip_wait_unlisted(struct bcm2711_display *display, const struct bcm2711_flip_owner *owner, uint64_t physical, uint64_t bytes);

/* Lets go of the borrowed images whose replacement has been adopted; thread context only. */
void bcm2711_display_flip_reap(struct bcm2711_display *display);

/* Only confirmed boot-console adoption releases buffers after uncertain DMA. */
int bcm2711_display_flip_restore(struct bcm2711_display *display);
void bcm2711_display_flip_snapshot(struct bcm2711_display *display, struct bcm2711_flip_status *status);

/*
 * Tells whether the hardware shows the boot console list as it was and nothing
 * else is pending: the list confirmed, no record waiting for adoption, no
 * borrowed image held or retiring, and no uncertain DMA.
 */
bool bcm2711_display_flip_console_shown(struct bcm2711_display *display);

/* Only the selected PV service calls this, with flip.guard held after W1C. */
void bcm2711_display_flip_vblank_locked(struct bcm2711_display *display, uint32_t current);

#endif
