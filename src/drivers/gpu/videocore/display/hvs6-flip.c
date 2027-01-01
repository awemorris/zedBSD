/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HVS6 display lists made from the recorded plane state (the Raspberry Pi 5).
 *
 * A copy of the Pi 4's display-flip.c with the same functions and contract,
 * which the Pi 5's source list takes instead: the recording, the slots, the
 * adoption and the lease are the same; the plane words are HVS6's, each
 * plane names its own unified-pixel-memory handle, the list pointers are
 * the shown channel's LPTRS and DL, the console list is the driver's copy of
 * the firmware's, and the compositor's clock is left as the firmware
 * set it.  The first overlay may also show an NV12 picture, at its own size
 * or scaled to its destination, and an overlay may lie below the primary
 * (hvs6-planes.h encodes the planes and stacks them).  A scaled RGB32
 * overlay is refused.
 *
 * Values referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_regs.h lines
 * 1350-1407 (the HVS6 plane words) and vc4_plane.c lines 1187-1201,
 * 1736-1960 (an unscaled raster plane on D0).
 *
 * Every change of a plane (the primary frame, the cursor) is recorded under
 * the guard with a new state number and a list made from the whole state is
 * published at once, without waiting: into a free slot when no list is
 * waiting for the hardware, over the waiting list when one is (the hardware
 * takes one complete list or the other), and otherwise at the next adoption,
 * which then carries every change made meanwhile.  The selected pixelvalve's
 * vblank IRQ records which list the hardware took and wakes the waiters.
 * Borrowed images are let go only in thread context, once a list made after
 * their replacement is adopted.
 */
#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/dcache.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/syscall.h>
#include <drivers/kapi/waitq.h>
#include <uapi/errno.h>
#include <uapi/gpu-display.h>

#include "drivers/gpu/videocore/bcm2711-private.h"
#include "drivers/gpu/videocore/buffer.h"
#include "drivers/gpu/videocore/display/hvs6.h"
#include "drivers/gpu/videocore/display/hvs6-planes.h"

/* One unscaled HVS6 plane is eight words; a list ends with one terminator word. */
#define FLIP_PLANE_WORDS 8U
#define FLIP_LIST_END 0x80000000U

/*
 * The console's elements (the firmware's), the primary, the largest plane
 * of each overlay (the first may be an NV12 picture), the cursor and the
 * terminator: the most words a list takes, which one slot holds.
 */
#define FLIP_CONSOLE_MAX_WORDS 64U
#define FLIP_LIST_MAX_WORDS (FLIP_CONSOLE_MAX_WORDS + FLIP_PLANE_WORDS + HVS6_OVERLAY_MAX_WORDS + FLIP_PLANE_WORDS + FLIP_PLANE_WORDS + 1U)
_Static_assert(FLIP_LIST_MAX_WORDS <= BCM2712_HVS_SLOT_WORDS, "the largest list fits a slot");
_Static_assert(BCM2711_FLIP_OVERLAYS == HVS6_OVERLAYS, "the planes' encoder stacks every overlay");

/* The filter kernel's words follow the third slot, inside the driver's own list memory. */
_Static_assert(BCM2712_HVS_CONSOLE_WORDS + BCM2711_FLIP_SLOTS * BCM2712_HVS_SLOT_WORDS + HVS6_FILTER_WORDS <= 768U, "the filter kernel fits the driver's lists");

/* The smallest NV12 source a plane shows, on each axis. */
#define FLIP_NV12_MIN 16U

/* The smallest destination of a scaled picture, and the most it may shrink by, on each axis. */
#define FLIP_SCALED_MIN 16U
#define FLIP_SHRINK_MAX 16U

/* The widest row a plane's unified pixel memory holds, in bytes. */
#define FLIP_PITCH_MAX 16384U

/* The highest address an HVS6 plane names: 40 bits. */
#define FLIP_ADDRESS_END (1ULL << 40)

/*
 * The plane words: valid with eight words, unity, RGBA8888; the opaque and
 * the premultiplied alpha word; the context word the hardware keeps.  An
 * opaque plane adds its version's fixed-alpha bits to the control word (D0)
 * or the alpha word (C0); a premultiplied one uses its pixels' alpha.
 */
#define FLIP_CONTROL_OPAQUE 0x4800c007U
#define FLIP_CONTROL_BLENDED 0x48008007U
#define FLIP_ALPHA_OPAQUE 0x0000fff0U
#define FLIP_ALPHA_PREMULTIPLIED 0x2000fff0U
#define FLIP_CONTEXT 0xc0c0c0c0U

/* How long a recorded state may wait for the hardware to adopt a list showing it. */
#define FLIP_ADOPTION_TICKS kern_ms_to_ticks(100U)

/*
 * The bytes per second the HVS may read for one output's planes: a
 * provisional budget until the Pi measurement (hvs-load) sets it.
 */
#define FLIP_BANDWIDTH_BUDGET 1500000000ULL

/*
 * Whether the first overlay reports NV12 and its scaling, so that a
 * compositor shows a video on it; the commit accepts an NV12 picture either
 * way.
 */
#define FLIP_NV12_ADVERTISED 1

/* How many times a record raises the clock again after a restore lowered it meanwhile. */
#define FLIP_CLOCK_ATTEMPTS 3U

static int check_primary(const struct bcm2711_display *display, const struct bcm2711_flip_primary *primary);
static int encode_plane(const struct drv_bcm2711_boot_screen *extent, const struct drv_bcm2711_boot_screen *frame, uint32_t memory, const struct hvs6_version_words *layout, uint32_t *words);
static const struct hvs6_version_words *version_words(const struct bcm2711_display *display);
static bool console_hidden(const struct bcm2711_display *display, const struct bcm2711_flip_primary *primary, const struct bcm2711_flip_overlay *overlays);
static uint32_t required_clock(const struct bcm2711_display *display, const struct bcm2711_flip_primary *primary, const struct bcm2711_flip_overlay *overlays);
static uint64_t bandwidth_budget(const struct bcm2711_display *display);
static uint64_t read_bandwidth(const struct bcm2711_display *display, const struct bcm2711_flip_primary *primary, const struct bcm2711_flip_overlay *overlays);
static bool picture_load_fits(const struct bcm2711_display *display, const struct bcm2711_flip_primary *primary, const struct bcm2711_flip_overlay *overlays);
static int view_changes_locked(struct bcm2711_display *display, struct bcm2711_flip_change *changes, uint32_t count, struct bcm2711_flip_primary *primary, struct bcm2711_flip_overlay *overlays, uint32_t *retired);
static int check_overlay(const struct bcm2711_display *display, const struct bcm2711_flip_overlay *overlay, uint32_t index);
static int check_picture(const struct bcm2711_display *display, const struct bcm2711_flip_overlay *overlay, uint32_t index);
static void apply_changes_locked(struct bcm2711_display *display, struct bcm2711_flip_change *changes, uint32_t count, const struct bcm2711_flip_primary *primary, const struct bcm2711_flip_overlay *overlays);
static void overlay_view(const struct bcm2711_flip_overlay *overlay, struct hvs6_overlay *view);
static void plane_places(const struct bcm2711_display *display, struct hvs6_plane_places *places);
static void report_overlays(struct bcm2711_display *display);
static bool overlays_hold_locked(const struct bcm2711_display *display);
static bool below_shown(const struct bcm2711_flip_overlay *overlays);
static void log_picture_list(struct bcm2711_display *display, const struct bcm2711_flip_overlay *overlays);
static bool overlay_scaled(const struct bcm2711_flip_overlay *overlay);
static int raise_clock(struct bcm2711_display *display, uint32_t required);
static void lower_clock(struct bcm2711_display *display, uint32_t hz);
static int check_pipeline(struct bcm2711_display *display, bool recovering);
static bool frames_overlap(const struct drv_bcm2711_boot_screen *a, const struct drv_bcm2711_boot_screen *b);
static bool range_overlaps(const struct drv_bcm2711_boot_screen *frame, uint64_t physical, uint64_t bytes);
static int owner_matches_locked(const struct bcm2711_display *display, const struct bcm2711_flip_owner *owner);
static int publish_locked(struct bcm2711_display *display);
static uint32_t write_list_locked(struct bcm2711_display *display, uint32_t slot);
static void publish_list(struct bcm2711_display *display, uint32_t list, bool fresh);
static uint32_t slot_list(const struct bcm2711_display *display, uint32_t slot);
static uint32_t console_list(const struct bcm2711_display *display);
static uint32_t filter_list(const struct bcm2711_display *display);
static uint32_t console_words(const struct bcm2711_display *display, uint32_t *words);
static uint32_t cursor_words(const struct bcm2711_display *display, uint32_t *words);
static void adopt_slot_locked(struct bcm2711_display *display, uint32_t index, uint32_t current);
static int wait_console(struct bcm2711_display *display);

/*
 * Initializes persistent IRQ state before installing source callback owners.
 * The enclosing display is zeroed at discovery and outlives all submissions.
 */
void
bcm2711_display_flip_init(
	struct bcm2711_display *display)
{
	int error;

	/* Initializes once, so repeated IRQ preparation cannot release DMA holds. */
	if (display->flip.initialized)
		return;

	/* The clock requests sleep, so they have a mutex of their own; without it nothing attaches. */
	error = mutex_init(&display->flip.clock_mutex, LOCK_RANK_DEVICE, "bcm2712-display-clock");
	if (error != 0)
		return;

	/* The guard, the adoption waiters and an adopted console list with nothing pending. */
	spin_init(&display->flip.guard, LOCK_RANK_DEVICE, "bcm2712-display");
	waitq_init(&display->flip.adoption_waitq, "bcm2712-display-adoption");
	display->flip.active_list = console_list(display);
	display->flip.active_slot = BCM2711_FLIP_NO_SLOT;
	display->flip.initialized = true;

	/* Succeeded: the private flip state starts with no pending publication. */
	return;
}

/*
 * Attaches flip ownership to the already running, selected boot output.
 * No display register or framebuffer byte is changed by attachment.
 */
int
bcm2711_display_flip_attach(
	struct bcm2711_display *display)
{
	uint32_t filter[HVS6_FILTER_WORDS];
	uint32_t list;
	uint32_t index;
	unsigned long enabled;
	int error;

	/* Refuses attachment until the takeover's actual IRQ/list completion was verified. */
	if (!display->flip.initialized || !display->scanout_started)
		return ENODEV;
	if (display->port >= BCM2711_TIMING_COUNT || display->channel != display->port)
		return EINVAL;

	/* The register window reaches past the last word of the filter kernel, after the third list slot. */
	if (display->compositor.mapped == NULL)
		return ENODEV;
	if (display->compositor.size < BCM2712_HVS_LIST_MEMORY + 4U * (filter_list(display) + HVS6_FILTER_WORDS))
		return ENODEV;
	if (display->timing[display->port].mapped == NULL || display->timing[display->port].size < 0x2cU)
		return ENODEV;

	/*
	 * The polyphase filter kernel every scaled channel reads (an NV12
	 * picture's CbCr channel always is), written once into list memory no
	 * list names yet.
	 */
	hvs6_filter_words(filter);
	list = filter_list(display);
	for (index = 0; index < HVS6_FILTER_WORDS; index++)
		kern_mmio_write32(display->compositor.mapped + BCM2712_HVS_LIST_MEMORY + (list + index) * 4U, filter[index]);
	kern_io_write_barrier();

	/* Claims the boot primary only when no competing display state is present. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	if (display->flip.attached) {
		spin_unlock_irqrestore(&display->flip.guard, enabled);
		return EBUSY;
	}

	/* Confirms exclusive use of the established channel and both list pointers. */
	error = check_pipeline(display, false);
	if (error != 0) {
		spin_unlock_irqrestore(&display->flip.guard, enabled);
		return error;
	}

	/* Publishes permission to submit only after the hardware ownership check. */
	display->flip.attached = true;
	display->flip.core_hz = display->console_core_hz;

	/* What the overlays show. */
	report_overlays(display);

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Succeeded: the caller may submit buffers within the unchanged boot mode. */
	return 0;
}

/*
 * Detaches a registration attempt that never left the confirmed console list.
 * No live or uncertain DMA buffer can be released through this operation.
 */
int
bcm2711_display_flip_detach(
	struct bcm2711_display *display)
{
	unsigned long enabled;
	int error;

	/* Requires the persistent initialized guard before observing attachment. */
	if (!display->flip.initialized)
		return ENODEV;

	/* Withdraws ownership only when no record, recovery or borrowed DMA exists. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	if (display->flip.uncertain ||
	    display->flip.restoring ||
	    display->flip.primary.hold != NULL ||
	    display->flip.retiring_count != 0 ||
	    overlays_hold_locked(display)) {
		spin_unlock_irqrestore(&display->flip.guard, enabled);
		return EBUSY;
	}

	/* A current console pointer alone cannot prove no pending list will replace it. */
	error = check_pipeline(display, false);
	if (error != 0 || display->flip.active_list != console_list(display)) {
		spin_unlock_irqrestore(&display->flip.guard, enabled);
		return EBUSY;
	}

	/* No hardware reference is withdrawn; the console keeps its existing list. */
	display->flip.attached = false;

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Succeeded: an unpublished device owner may unwind its private buffers. */
	return 0;
}

/*
 * Gives the planes to a new lease.
 *
 * The caller holds the display device's controller mutex and has restored
 * the console, so no list names anything; the cursor starts hidden.
 */
void
bcm2711_display_flip_own(
	struct bcm2711_display *display,
	const struct bcm2711_flip_owner *owner)
{
	unsigned long enabled;

	/* Later records are checked against this copy, without the controller mutex. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	display->flip.owner = owner->session;
	display->flip.lease = owner->lease;
	display->flip.revoking = false;
	kern_memset(&display->flip.cursor, 0, sizeof(display->flip.cursor));

	/* The lease's planes start hidden, with serials counted afresh. */
	kern_memset(display->flip.overlays, 0, sizeof(display->flip.overlays));
	kern_memset(display->flip.plane_serials, 0, sizeof(display->flip.plane_serials));

	spin_unlock_irqrestore(&display->flip.guard, enabled);
}

/*
 * Starts ending a lease before its owner takes the controller mutex.
 *
 * From now on the lease's records fail with EBUSY, and every waiter wakes
 * and returns EBUSY, so the console restore does not wait behind them.
 */
int
bcm2711_display_flip_revoke(
	struct bcm2711_display *display,
	const struct bcm2711_flip_owner *owner)
{
	unsigned long enabled;

	/* Only the open holding the lease ends it. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	if (owner->session == NULL ||
	    display->flip.owner != owner->session ||
	    display->flip.lease != owner->lease) {
		spin_unlock_irqrestore(&display->flip.guard, enabled);
		return EINVAL;
	}

	/*
	 * revoking ends the lease for every record and waiter at once; it stays
	 * set until the planes go back to the driver, so a failed restore leaves
	 * the lease unable to show anything until its release is retried.
	 */
	display->flip.revoking = true;
	waitq_wake_all(&display->flip.adoption_waitq);

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Succeeded: the lease is ending. */
	return 0;
}

/* Gives the planes back to the driver once the console list is adopted. */
void
bcm2711_display_flip_disown(
	struct bcm2711_display *display)
{
	unsigned long enabled;

	/* No open owns the planes; the driver's own records may use them again. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	display->flip.owner = NULL;
	display->flip.lease = 0;
	display->flip.revoking = false;

	spin_unlock_irqrestore(&display->flip.guard, enabled);
}

/* Tells whether an owner may change the planes now. */
int
bcm2711_display_flip_owned(
	struct bcm2711_display *display,
	const struct bcm2711_flip_owner *owner)
{
	unsigned long enabled;
	int error;

	/* Nothing owns the planes before the guard exists. */
	if (!display->flip.initialized)
		return ENODEV;

	/* The lease copy is read under the guard, where records check it too. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	error = owner_matches_locked(display, owner);

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Reports another open's lease, an ending one, or none. */
	if (error != 0)
		return error;

	/* Succeeded: the owner may record. */
	return 0;
}

/*
 * Records the primary plane and publishes a list showing it, without waiting.
 *
 * The clock is raised and the caches cleaned first, in this thread; the state
 * is written and the list published under the guard.  The replaced primary's
 * borrowed image waits for the adoption of a list made after this record.
 */
int
bcm2711_display_flip_record(
	struct bcm2711_display *display,
	const struct bcm2711_flip_owner *owner,
	const struct bcm2711_flip_primary *primary,
	uint64_t *serial)
{
	struct bcm2711_flip_overlay overlays[BCM2711_FLIP_OVERLAYS];
	unsigned long enabled;
	uint32_t required;
	uint32_t attempt;
	void *mapping;
	void *console_mapping;
	bool hidden;
	int error;

	/* Rejects unrepresentable geometry before touching ownership or hardware. */
	*serial = 0;
	if (!display->flip.initialized)
		return ENODEV;
	error = check_primary(display, primary);
	if (error != 0)
		return error;

	/* An ending or foreign lease does no clock or cache work; the guard checks again below. */
	error = bcm2711_display_flip_owned(display, owner);
	if (error != 0)
		return error;

	/* Images replaced by adopted lists go first, so the waiting room has space. */
	bcm2711_display_flip_reap(display);

	/* The shown overlays stay in the list with the new primary. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	kern_memcpy(overlays, display->flip.overlays, sizeof(overlays));

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* The frame and, when it shows through, the console are cleaned from this thread. */
	mapping = kern_pmem_to_kernel(primary->frame.physical);
	if (mapping == NULL)
		return EFAULT;
	hidden = console_hidden(display, primary, overlays);
	console_mapping = NULL;
	if (!hidden) {
		/* The lower console may have received newer cached text since the takeover. */
		console_mapping = kern_pmem_to_kernel(display->screen.physical);
		if (console_mapping == NULL)
			return EFAULT;
	}

	/* Computes the clock the new list needs and the cache work outside the guard. */
	required = required_clock(display, primary, overlays);
	for (attempt = 0; attempt < FLIP_CLOCK_ATTEMPTS; attempt++) {
		/* Raises the clock before any list that needs it is written. */
		error = raise_clock(display, required);
		if (error != 0)
			return error;

		/* Publishes the console and frame bytes before the list can name them. */
		if (console_mapping != NULL)
			kern_dcache_clean_range(console_mapping, (size_t)display->screen.size);
		if (!primary->frame.uncached)
			kern_dcache_clean_range(mapping, (size_t)primary->frame.size);
		kern_io_write_barrier();

		/* Checks ownership and the hardware, then records the plane. */
		enabled = spin_lock_irqsave(&display->flip.guard);

		error = owner_matches_locked(display, owner);
		if (error == 0 && !display->flip.attached)
			error = ENODEV;
		if (error == 0 && display->flip.restoring)
			error = EBUSY;
		if (error == 0 && display->flip.uncertain)
			error = EBUSY;
		if (error != 0) {
			spin_unlock_irqrestore(&display->flip.guard, enabled);
			return error;
		}

		/* A restore lowered the clock after it was raised: raise it again. */
		if (display->flip.core_hz < required) {
			spin_unlock_irqrestore(&display->flip.guard, enabled);
			continue;
		}

		/* The replaced image needs a place among those waiting for adoption. */
		if (display->flip.primary.hold != NULL && display->flip.retiring_count >= BCM2711_FLIP_RETIRING) {
			spin_unlock_irqrestore(&display->flip.guard, enabled);
			return EAGAIN;
		}

		/* A list goes out now unless two are out: the hardware must still be ours. */
		if (display->flip.pending_count < 2U && !display->flip.console_pending) {
			error = check_pipeline(display, false);
			if (error != 0) {
				display->flip.uncertain = true;
				waitq_wake_all(&display->flip.adoption_waitq);
				spin_unlock_irqrestore(&display->flip.guard, enabled);
				return error;
			}
		}

		/*
		 * The record's number is the state's next one; the replaced image
		 * waits for the adoption of a list made from this number or later.
		 */
		display->flip.state_serial++;
		if (display->flip.primary.hold != NULL) {
			display->flip.retiring[display->flip.retiring_count].hold = display->flip.primary.hold;
			display->flip.retiring[display->flip.retiring_count].serial = display->flip.state_serial;
			display->flip.retiring_count++;
		}

		/* The new primary is the recorded one, with the caller's reference. */
		display->flip.primary = *primary;
		display->flip.primary.shown = true;
		display->flip.planes_generation++;
		*serial = display->flip.state_serial;

		/* The checked pipeline takes the list now, or the next adoption carries it. */
		(void)publish_locked(display);

		spin_unlock_irqrestore(&display->flip.guard, enabled);

		/* Succeeded: the frame shows from the refresh boundary that adopts a list with it. */
		return 0;
	}

	/* The clock kept going down under this record. */
	return EAGAIN;
}

/*
 * Waits for the adoption of a list made from the record numbered serial or later.
 *
 * The wait holds no lock while it sleeps; the vblank IRQ wakes it.  A
 * timeout leaves the state uncertain: every borrowed image stays until the
 * console is restored, and the lease's later records fail.
 */
int
bcm2711_display_flip_wait(
	struct bcm2711_display *display,
	const struct bcm2711_flip_owner *owner,
	uint64_t serial)
{
	unsigned long enabled;
	uint64_t deadline;
	uint64_t observed;
	uint64_t now;
	int error;

	/* Nothing was recorded before the guard exists. */
	if (!display->flip.initialized)
		return ENODEV;

	/* Sleeps until the adoption, the lease's end, uncertainty or the deadline. */
	deadline = clock_ticks() + FLIP_ADOPTION_TICKS;
	enabled = spin_lock_irqsave(&display->flip.guard);

	for (;;) {
		/* A list showing this record, or a later one, was adopted. */
		if (display->flip.adopted_serial >= serial) {
			error = 0;
			break;
		}

		/* The lease ended, or another open owns the planes now. */
		error = owner_matches_locked(display, owner);
		if (error != 0)
			break;

		/* Another waiter's timeout left every list uncertain. */
		if (display->flip.uncertain) {
			error = ETIMEDOUT;
			break;
		}

		/* The deadline passed: the hardware did not take the list. */
		now = clock_ticks();
		if (now >= deadline) {
			display->flip.uncertain = true;
			waitq_wake_all(&display->flip.adoption_waitq);
			error = ETIMEDOUT;
			break;
		}

		/* Sleeps until the IRQ or a revocation wakes the queue, or until the deadline. */
		observed = waitq_sequence(&display->flip.adoption_waitq);
		(void)waitq_sleep(&display->flip.adoption_waitq, &display->flip.guard, observed, deadline, 0U);
	}

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Images the adoption no longer shows go now, in this thread. */
	bcm2711_display_flip_reap(display);

	/* Reports the timeout, uncertainty or the lease's end. */
	if (error != 0)
		return error;

	/* Succeeded: the hardware shows this record or a later one. */
	return 0;
}

/*
 * Records the planes of a commit at once and publishes a list showing them, without waiting.
 *
 * The new state is checked against a view taken under the guard; the clock
 * is raised outside it; the view is applied only while no other primary or
 * overlay record came between (a cursor record may).
 */
int
bcm2711_display_flip_commit(
	struct bcm2711_display *display,
	const struct bcm2711_flip_owner *owner,
	struct bcm2711_flip_change *changes,
	uint32_t count,
	uint64_t *serial,
	uint64_t *adopted)
{
	struct bcm2711_flip_primary primary;
	struct bcm2711_flip_overlay overlays[BCM2711_FLIP_OVERLAYS];
	unsigned long enabled;
	uint64_t generation;
	uint64_t bandwidth;
	uint64_t budget;
	uint32_t required;
	uint32_t retired;
	uint32_t attempt;
	uint32_t index;
	bool recorded;
	bool picture_log;
	void *mapping;
	int error;

	/* Nothing is recorded before the guard exists, or for a lease that is not the owner's. */
	*serial = 0;
	*adopted = 0;
	if (!display->flip.initialized)
		return ENODEV;
	if (count == 0 || count > BCM2711_FLIP_PLANES)
		return EINVAL;
	error = bcm2711_display_flip_owned(display, owner);
	if (error != 0)
		return error;

	/* Images replaced by adopted lists go first, so the waiting room has space. */
	bcm2711_display_flip_reap(display);

	/* Checks, raises the clock, then applies; another plane record in between starts it again. */
	for (attempt = 0; attempt < FLIP_CLOCK_ATTEMPTS; attempt++) {
		/* The new state of every plane, from the recorded one and the changes. */
		enabled = spin_lock_irqsave(&display->flip.guard);

		error = owner_matches_locked(display, owner);
		if (error == 0 && !display->flip.attached)
			error = ENODEV;
		if (error == 0 && display->flip.restoring)
			error = EBUSY;
		if (error == 0 && display->flip.uncertain)
			error = EBUSY;
		if (error == 0)
			error = view_changes_locked(display, changes, count, &primary, overlays, &retired);
		generation = display->flip.planes_generation;

		spin_unlock_irqrestore(&display->flip.guard, enabled);

		/* Reports a refused lease or plane. */
		if (error != 0)
			return error;

		/* The HVS cannot read more than its budget, nor the clock run faster than its ceiling. */
		bandwidth = read_bandwidth(display, &primary, overlays);
		budget = bandwidth_budget(display);
		if (bandwidth > budget)
			return ENOSPC;
		if (!picture_load_fits(display, &primary, overlays))
			return ENOSPC;
		required = required_clock(display, &primary, overlays);
		if (required > display->max_core_hz)
			return ENOSPC;

		/* Raises the clock before any list that needs it is written. */
		error = raise_clock(display, required);
		if (error != 0)
			return error;

		/*
		 * A new cached image is cleaned from this thread, once: a commit that
		 * keeps the image, and the IRQ's later lists, show the same bytes.
		 */
		for (index = 0; index < count; index++) {
			/* Only a recorded new image. */
			if (!changes[index].recorded || !changes[index].image)
				continue;
			if (changes[index].frame.uncached)
				continue;
			mapping = kern_pmem_to_kernel(changes[index].frame.physical);
			if (mapping == NULL)
				return EFAULT;
			kern_dcache_clean_range(mapping, (size_t)changes[index].frame.size);
		}

		/* The cleaned bytes reach memory before any list names them. */
		kern_io_write_barrier();

		/* Applies the view unless another plane record or a lower clock came between. */
		enabled = spin_lock_irqsave(&display->flip.guard);

		error = owner_matches_locked(display, owner);
		if (error == 0 && !display->flip.attached)
			error = ENODEV;
		if (error == 0 && (display->flip.restoring || display->flip.uncertain))
			error = EBUSY;
		if (error != 0) {
			spin_unlock_irqrestore(&display->flip.guard, enabled);
			return error;
		}

		/* The view is stale, or the clock went down: check again. */
		if (display->flip.planes_generation != generation || display->flip.core_hz < required) {
			spin_unlock_irqrestore(&display->flip.guard, enabled);
			continue;
		}

		/* The replaced images need places among those waiting for adoption. */
		if (display->flip.retiring_count + retired > BCM2711_FLIP_RETIRING) {
			spin_unlock_irqrestore(&display->flip.guard, enabled);
			return EAGAIN;
		}

		/* A list goes out now unless two are out: the hardware must still be ours. */
		if (display->flip.pending_count < 2U && !display->flip.console_pending) {
			error = check_pipeline(display, false);
			if (error != 0) {
				display->flip.uncertain = true;
				waitq_wake_all(&display->flip.adoption_waitq);
				spin_unlock_irqrestore(&display->flip.guard, enabled);
				return error;
			}
		}

		/* Every recorded change gets the state's next number; dropped ones change nothing. */
		recorded = false;
		for (index = 0; index < count; index++) {
			/* One recorded change is enough for a new state. */
			if (changes[index].recorded)
				recorded = true;
		}

		/* A commit with a recorded change is a new state, and a list goes out or waits for an adoption. */
		if (recorded) {
			display->flip.state_serial++;
			apply_changes_locked(display, changes, count, &primary, overlays);
			(void)publish_locked(display);
		}

		/* The first state with an NV12 picture is logged once a boot, after the guard. */
		picture_log = false;
		if (recorded && !display->flip.nv12_logged && overlays[0].shown && overlays[0].frame.format == BCM2711_FLIP_FORMAT_NV12) {
			display->flip.nv12_logged = true;
			picture_log = true;
		}

		/* The record's number (or the state's, when nothing was recorded) and the adopted one. */
		*serial = display->flip.state_serial;
		*adopted = display->flip.adopted_serial;

		spin_unlock_irqrestore(&display->flip.guard, enabled);

		/* The words of the picture's list, for the hardware's first reading of one. */
		if (picture_log)
			log_picture_list(display, overlays);

		/* Succeeded: the planes show from the refresh boundary that adopts a list with them. */
		return 0;
	}

	/* Other plane records kept coming between the check and the record. */
	return EAGAIN;
}

/*
 * Waits until the record numbered serial is adopted (GPU_DISPLAY_WAIT).
 *
 * Unlike a present's own wait, a timeout here is the caller's choice and
 * leaves nothing uncertain.  A signal ends the wait with EINTR.
 */
int
bcm2711_display_flip_wait_number(
	struct bcm2711_display *display,
	const struct bcm2711_flip_owner *owner,
	uint64_t serial,
	uint64_t timeout,
	uint64_t *adopted,
	uint64_t *adopted_ticks)
{
	unsigned long enabled;
	uint64_t deadline;
	uint64_t observed;
	uint64_t now;
	int error;

	/* Nothing was recorded before the guard exists. */
	*adopted = 0;
	*adopted_ticks = 0;
	if (!display->flip.initialized)
		return ENODEV;

	/* The deadline is the first attempt's when the call was interrupted and runs again. */
	error = syscall_restart_deadline_after(timeout, &deadline);
	if (error != 0)
		return error;

	/* Sleeps until the adoption, the lease's end, a signal or the deadline. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	for (;;) {
		/* The lease ended, or another open owns the planes now. */
		error = owner_matches_locked(display, owner);
		if (error != 0)
			break;

		/* The record, or a later one, is adopted. */
		if (display->flip.adopted_serial >= serial)
			break;

		/* No time to wait: the record is not yet adopted. */
		if (timeout == 0) {
			error = EAGAIN;
			break;
		}

		/* The deadline passed. */
		now = clock_ticks();
		if (now >= deadline) {
			error = ETIMEDOUT;
			break;
		}

		/* Sleeps until the IRQ, a revocation or a signal. */
		observed = waitq_sequence(&display->flip.adoption_waitq);
		error = waitq_sleep(&display->flip.adoption_waitq, &display->flip.guard, observed, deadline, WAITQ_INTERRUPTIBLE);
		if (error == EINTR)
			break;
		error = 0;
	}

	/* The adopted number and time the caller reports, whatever the outcome. */
	*adopted = display->flip.adopted_serial;
	*adopted_ticks = display->flip.adopted_ticks;

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Images the adoption no longer shows go now, in this thread. */
	bcm2711_display_flip_reap(display);

	/* Reports the lease's end, a signal or the time running out. */
	if (error != 0)
		return error;

	/* Succeeded: the record is adopted. */
	return 0;
}

/*
 * Presents one buffer of the driver's own over the whole output and waits for it.
 */
int
bcm2711_display_flip_present(
	struct bcm2711_display *display,
	const struct drv_bcm2711_boot_screen *frame)
{
	int error;

	/* An opaque frame at the origin covers the output and hides the console. */
	error = bcm2711_display_flip_compose(display, frame, 0, 0, false);
	if (error != 0)
		return error;

	/* Succeeded: the selected PV observed actual primary adoption. */
	return 0;
}

/*
 * Composes an unscaled frame of the driver's own over the console and waits for its adoption.
 */
int
bcm2711_display_flip_compose(
	struct bcm2711_display *display,
	const struct drv_bcm2711_boot_screen *frame,
	uint32_t x,
	uint32_t y,
	bool premultiplied)
{
	struct bcm2711_flip_primary primary;
	struct bcm2711_flip_owner owner;
	uint64_t serial;
	int error;

	/* Refuses a missing frame before describing it. */
	if (frame == NULL)
		return EINVAL;

	/* The driver's own record: no lease, no borrowed allocation. */
	kern_memset(&primary, 0, sizeof(primary));
	primary.shown = true;
	primary.premultiplied = premultiplied;
	primary.x = x;
	primary.y = y;
	primary.frame = *frame;
	owner.session = NULL;
	owner.lease = 0;

	/* Records the frame and publishes its list. */
	error = bcm2711_display_flip_record(display, &owner, &primary, &serial);
	if (error != 0)
		return error;

	/* Waits for the list's adoption. */
	error = bcm2711_display_flip_wait(display, &owner, serial);
	if (error != 0)
		return error;

	/* Succeeded: a selected-PV frame adopted a list with the frame. */
	return 0;
}

/*
 * Records the cursor and publishes a list with it, without waiting.
 *
 * While two lists are out, the next adoption carries the change; a change
 * that shows nothing new (a hidden cursor hidden again) makes no list.
 */
int
bcm2711_display_flip_cursor(
	struct bcm2711_display *display,
	const struct bcm2711_flip_owner *owner,
	const struct bcm2711_flip_cursor *cursor)
{
	unsigned long enabled;
	int error;

	/* A shown image is small, unscaled and named by its 32-bit physical address. */
	if (!display->flip.initialized)
		return ENODEV;
	if (cursor->shown) {
		if (cursor->width == 0 || cursor->width > 64U || cursor->height == 0 || cursor->height > 64U)
			return EINVAL;
		if (cursor->format > 1U || cursor->pitch < cursor->width * 4U || (cursor->pitch & 3U) != 0)
			return EINVAL;
		if (cursor->physical == 0 || (cursor->physical & 3U) != 0)
			return EINVAL;
		if ((uint64_t)cursor->physical + (uint64_t)cursor->pitch * cursor->height > 0x100000000ULL)
			return EINVAL;
	}

	/* The newest cursor replaces any change not yet in a list. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	error = owner_matches_locked(display, owner);
	if (error == 0 && !display->flip.attached)
		error = ENODEV;
	if (error == 0 && display->flip.restoring)
		error = EBUSY;
	if (error != 0) {
		spin_unlock_irqrestore(&display->flip.guard, enabled);
		return error;
	}

	/* A change of a cursor hidden before and after shows nothing new and makes no list. */
	if (cursor->shown || display->flip.cursor.shown)
		display->flip.state_serial++;

	/* The newest cursor is the recorded one, shown or not. */
	display->flip.cursor = *cursor;

	/* A pipeline that is no longer ours keeps the change recorded and is left to recovery. */
	(void)publish_locked(display);

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Succeeded: the cursor shows from a coming refresh boundary. */
	return 0;
}

/*
 * Tells whether a cursor image may be read by the HVS or by a coming list.
 *
 * It is named while a list the hardware may read shows it or while the
 * recorded cursor (published or not) uses it; any other image may be
 * rewritten at once.
 */
bool
bcm2711_display_flip_cursor_named(
	struct bcm2711_display *display,
	uint32_t physical)
{
	unsigned long enabled;
	uint32_t slot;
	bool named;

	/* Nothing names an image before the guard exists. */
	if (!display->flip.initialized)
		return false;

	/* Lists the hardware may read and the recorded cursor are read together. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	named = false;
	if (display->flip.cursor.physical == physical)
		named = true;
	for (slot = 0; slot < BCM2711_FLIP_SLOTS; slot++) {
		/* Only a list the HVS may still fetch keeps its image. */
		if (display->flip.slots[slot].used && display->flip.slots[slot].cursor_image == physical)
			named = true;
	}

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Succeeded: the answer holds while the caller excludes other cursor changes. */
	return named;
}

/*
 * Tells how a range of storage is named: by the recorded primary (it stays
 * named until a later record), only by lists the hardware may read (an
 * adoption ends that), or not at all.
 */
unsigned
bcm2711_display_flip_frame_use(
	struct bcm2711_display *display,
	uint64_t physical,
	uint64_t bytes)
{
	unsigned long enabled;
	uint32_t slot;
	unsigned use;
	bool overlaps;

	/* Nothing names storage before the guard exists. */
	if (!display->flip.initialized)
		return BCM2711_FLIP_FRAME_FREE;

	/* The recorded primary and the lists are read together. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	use = BCM2711_FLIP_FRAME_FREE;
	for (slot = 0; slot < BCM2711_FLIP_SLOTS; slot++) {
		/* A list the hardware may read keeps its frame until a later adoption. */
		if (!display->flip.slots[slot].used || !display->flip.slots[slot].has_frame)
			continue;
		overlaps = range_overlaps(&display->flip.slots[slot].frame, physical, bytes);
		if (overlaps)
			use = BCM2711_FLIP_FRAME_LISTED;
	}

	/* The recorded primary keeps its frame until a later record replaces it. */
	if (display->flip.primary.shown) {
		overlaps = range_overlaps(&display->flip.primary.frame, physical, bytes);
		if (overlaps)
			use = BCM2711_FLIP_FRAME_RECORDED;
	}

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Succeeded: the answer holds while the caller excludes other records of this storage. */
	return use;
}

/*
 * Waits until no list the hardware may read names a range of storage.
 *
 * The caller has seen it named only by lists, and excludes records naming
 * it; an adoption of a later list ends that.  At most 100 ms.
 */
int
bcm2711_display_flip_wait_unlisted(
	struct bcm2711_display *display,
	const struct bcm2711_flip_owner *owner,
	uint64_t physical,
	uint64_t bytes)
{
	unsigned long enabled;
	uint64_t deadline;
	uint64_t observed;
	uint64_t now;
	uint32_t slot;
	bool listed;
	bool overlaps;
	int error;

	/* Nothing names storage before the guard exists. */
	if (!display->flip.initialized)
		return 0;

	/* Sleeps from adoption to adoption until no list names the storage. */
	deadline = clock_ticks() + FLIP_ADOPTION_TICKS;
	enabled = spin_lock_irqsave(&display->flip.guard);

	for (;;) {
		/* Looks for a list the hardware may read that names the storage. */
		listed = false;
		for (slot = 0; slot < BCM2711_FLIP_SLOTS; slot++) {
			/* Only a used list with a frame can name it. */
			if (!display->flip.slots[slot].used || !display->flip.slots[slot].has_frame)
				continue;
			overlaps = range_overlaps(&display->flip.slots[slot].frame, physical, bytes);
			if (overlaps)
				listed = true;
		}

		/* No list names it: the storage may be written. */
		if (!listed) {
			error = 0;
			break;
		}

		/* The lease ended, or the lists will not move on their own. */
		error = owner_matches_locked(display, owner);
		if (error == 0 && display->flip.uncertain)
			error = EBUSY;
		if (error != 0)
			break;

		/* The hardware did not take a later list in time. */
		now = clock_ticks();
		if (now >= deadline) {
			error = ETIMEDOUT;
			break;
		}

		/* Sleeps until the next adoption or the deadline. */
		observed = waitq_sequence(&display->flip.adoption_waitq);
		(void)waitq_sleep(&display->flip.adoption_waitq, &display->flip.guard, observed, deadline, 0U);
	}

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Reports the lease's end, uncertainty or the timeout. */
	if (error != 0)
		return error;

	/* Succeeded: no list the hardware may read names the storage. */
	return 0;
}

/*
 * Lets go of borrowed images whose replacement has been adopted.
 *
 * Called in thread context only (a release may free the allocation); while
 * the state is uncertain nothing goes, as no adoption can be trusted.
 */
void
bcm2711_display_flip_reap(
	struct bcm2711_display *display)
{
	struct bcm2711_buffer *released[BCM2711_FLIP_RETIRING];
	unsigned long enabled;
	uint32_t count;
	uint32_t index;
	uint32_t kept;

	/* Nothing waits before the guard exists. */
	if (!display->flip.initialized)
		return;

	/* Takes the images whose replacing record is shown by an adopted list. */
	count = 0;
	enabled = spin_lock_irqsave(&display->flip.guard);

	kept = 0;
	for (index = 0; index < display->flip.retiring_count; index++) {
		/* An entry still waiting moves down over the ones taken. */
		if (display->flip.uncertain || display->flip.retiring[index].serial > display->flip.adopted_serial) {
			display->flip.retiring[kept] = display->flip.retiring[index];
			kept++;
			continue;
		}

		/* The replacing record is shown: the image goes. */
		released[count] = display->flip.retiring[index].hold;
		count++;
	}

	/* The entries still waiting are the first kept ones. */
	display->flip.retiring_count = kept;

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Releases each taken image outside the guard. */
	for (index = 0; index < count; index++)
		bcm2711_buffer_release(released[index]);
}

/*
 * Restores the retained boot console without changing mode or routing.
 *
 * Records stop while it runs.  A fresh matching PV interrupt is required even
 * after a late uncertain flip; the console's adoption lets every borrowed
 * image go and lowers the clock again.
 */
int
bcm2711_display_flip_restore(
	struct bcm2711_display *display)
{
	struct bcm2711_buffer *released[BCM2711_FLIP_RETIRING + BCM2711_FLIP_PLANES];
	unsigned long enabled;
	uint32_t count;
	uint32_t index;
	void *mapping;
	int error;

	/* Requires the persistent owner and the existing console CPU mapping. */
	if (!display->flip.initialized)
		return ENODEV;
	mapping = kern_pmem_to_kernel(display->screen.physical);
	if (mapping == NULL)
		return EFAULT;

	/* Stops records and publications while the console is prepared and published. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	if (!display->flip.attached) {
		spin_unlock_irqrestore(&display->flip.guard, enabled);
		return ENODEV;
	}

	/* One restore at a time; the display device's controller mutex makes this the rule. */
	if (display->flip.restoring) {
		spin_unlock_irqrestore(&display->flip.guard, enabled);
		return EBUSY;
	}

	/* restoring keeps records and IRQ publications away until the console is back. */
	display->flip.restoring = true;

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Raises the provider clock before restoring a potentially heavier active list. */
	error = raise_clock(display, display->console_core_hz);
	if (error != 0) {
		enabled = spin_lock_irqsave(&display->flip.guard);
		display->flip.restoring = false;
		spin_unlock_irqrestore(&display->flip.guard, enabled);
		return error;
	}

	/* Makes current console contents visible before reinstating its original list. */
	kern_dcache_clean_range(mapping, (size_t)display->screen.size);
	kern_io_write_barrier();

	/* Allows recovery from uncertain current/next pointers only on this pipeline. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	error = check_pipeline(display, true);
	if (error != 0) {
		display->flip.uncertain = true;
		display->flip.restoring = false;
		waitq_wake_all(&display->flip.adoption_waitq);
		spin_unlock_irqrestore(&display->flip.guard, enabled);
		return error;
	}

	/* The planes go: the primary, the overlays and the cursor are hidden from now on. */
	display->flip.state_serial++;
	display->flip.primary.shown = false;
	for (index = 0; index < BCM2711_FLIP_OVERLAYS; index++)
		display->flip.overlays[index].shown = false;
	kern_memset(&display->flip.cursor, 0, sizeof(display->flip.cursor));
	display->flip.planes_generation++;

	/* Requeues the preserved console list and demands a fresh matching source. */
	display->flip.console_pending = true;
	publish_list(display, console_list(display), true);

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Waits for the console's adoption, which is the only proof every list is gone. */
	error = wait_console(display);
	if (error != 0)
		return error;

	/* Every borrowed image goes: the console list names none. */
	count = 0;
	enabled = spin_lock_irqsave(&display->flip.guard);

	if (display->flip.primary.hold != NULL) {
		released[count] = display->flip.primary.hold;
		count++;
	}

	/* The primary was hidden by the restore and borrows nothing more. */
	kern_memset(&display->flip.primary, 0, sizeof(display->flip.primary));

	/* Neither do the overlays. */
	for (index = 0; index < BCM2711_FLIP_OVERLAYS; index++) {
		/* A hidden overlay's image, if it had one. */
		if (display->flip.overlays[index].hold != NULL) {
			released[count] = display->flip.overlays[index].hold;
			count++;
		}
	}

	/* The overlays are empty for the next lease. */
	kern_memset(display->flip.overlays, 0, sizeof(display->flip.overlays));

	/* Every image waiting for an adoption goes too. */
	for (index = 0; index < display->flip.retiring_count; index++) {
		released[count] = display->flip.retiring[index].hold;
		count++;
	}

	/* Nothing waits any more. */
	display->flip.retiring_count = 0;

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Releases them outside the guard. */
	for (index = 0; index < count; index++)
		bcm2711_buffer_release(released[index]);

	/* Lowers bandwidth only after adoption, while records are still excluded. */
	lower_clock(display, display->console_core_hz);

	/* Records may come again. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	display->flip.restoring = false;

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Succeeded: no caller-provided framebuffer remains retained. */
	return 0;
}

/*
 * Copies the state's progress and what its lists name.
 * An uninitialized display reports an unattached, empty status.
 */
void
bcm2711_display_flip_snapshot(
	struct bcm2711_display *display,
	struct bcm2711_flip_status *status)
{
	unsigned long enabled;

	/* Clears the caller's result without dereferencing an uninitialized guard. */
	kern_memset(status, 0, sizeof(*status));
	if (!display->flip.initialized)
		return;

	/* Copies one coherent observation under the guard. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	status->uncertain = display->flip.uncertain;
	status->active_list = display->flip.active_list;
	status->pending_count = display->flip.pending_count;
	status->retiring_count = display->flip.retiring_count;
	status->frame_sequence = display->flip.frame_sequence;
	status->adopted_serial = display->flip.adopted_serial;
	status->primary = display->flip.primary;

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Succeeded: the caller owns one coherent flip-state observation. */
	return;
}

/*
 * Tells whether the console list is the one the hardware shows now and no
 * record, borrowed image or uncertain restore remains.  An uninitialized
 * display shows nothing.
 */
bool
bcm2711_display_flip_console_shown(
	struct bcm2711_display *display)
{
	unsigned long enabled;
	bool shown;

	/* An uninitialized display has no guard and shows nothing of the driver's. */
	if (!display->flip.initialized)
		return false;

	/* Reads one coherent observation under the guard. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	shown = false;
	if (!display->flip.uncertain &&
	    display->flip.active_list == console_list(display) &&
	    display->flip.pending_count == 0 &&
	    display->flip.primary.hold == NULL &&
	    display->flip.retiring_count == 0 &&
	    !overlays_hold_locked(display))
		shown = true;

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Succeeded: whether the console list is shown as it was. */
	return shown;
}

/*
 * Observes the selected PV's frame with the caller's guard held.
 *
 * The current-list register says which published list the hardware took:
 * it and every older list are settled, its state number is adopted, the
 * waiters wake and changes made meanwhile go out in a new list.  Nothing is
 * released here; the woken threads do that.
 */
void
bcm2711_display_flip_vblank_locked(
	struct bcm2711_display *display,
	uint32_t current)
{
	uint32_t index;
	uint32_t found;
	uint32_t list;

	/* Counts real selected-PV frames independently of submissions and old lists. */
	display->flip.frame_sequence++;
	if (!display->flip.attached)
		return;

	/* The console's adoption retires every list, even after uncertainty. */
	if (display->flip.console_pending && current == console_list(display)) {
		display->flip.console_pending = false;
		display->flip.active_list = console_list(display);
		display->flip.active_slot = BCM2711_FLIP_NO_SLOT;
		display->flip.pending_count = 0;
		for (index = 0; index < BCM2711_FLIP_SLOTS; index++)
			display->flip.slots[index].used = false;
		display->flip.adopted_serial = display->flip.state_serial;
		display->flip.list_serial = display->flip.state_serial;
		display->flip.adopted_ticks = clock_ticks();
		display->flip.uncertain = false;
		waitq_wake_all(&display->flip.adoption_waitq);
		return;
	}

	/* Uncertain lists stay held until the console comes back. */
	if (display->flip.uncertain)
		return;

	/* Finds the published list the hardware took, if it took one. */
	found = display->flip.pending_count;
	for (index = 0; index < display->flip.pending_count; index++) {
		/* The register holds one complete list's address. */
		list = slot_list(display, display->flip.pending[index]);
		if (list == current)
			found = index;
	}

	/* The hardware still shows the adopted list. */
	if (found == display->flip.pending_count)
		return;

	/* Settles the adopted list and every older one, and wakes the waiters. */
	adopt_slot_locked(display, found, current);
	display->flip.adopted_ticks = clock_ticks();
	waitq_wake_all(&display->flip.adoption_waitq);

	/* Changes made while two lists were out go in a list of their own now. */
	(void)publish_locked(display);
}

/* Checks that a primary plane fits the output unscaled, in an encodable buffer away from the console. */
static int
check_primary(
	const struct bcm2711_display *display,
	const struct bcm2711_flip_primary *primary)
{
	struct drv_bcm2711_boot_screen extent;
	uint32_t words[FLIP_PLANE_WORDS];
	const struct drv_bcm2711_boot_screen *frame;
	bool overlap;
	int error;

	/* Refuses any crop, scaling or overflow of the established output. */
	frame = &primary->frame;
	if (primary->x > display->screen.width || frame->width > display->screen.width - primary->x)
		return EINVAL;
	if (primary->y > display->screen.height || frame->height > display->screen.height - primary->y)
		return EINVAL;

	/* Validates the buffer using its unscaled dimensions and native byte order. */
	extent = display->screen;
	extent.width = frame->width;
	extent.height = frame->height;
	error = encode_plane(&extent, frame, BCM2712_UPM_PRIMARY, version_words(display), words);
	if (error != 0)
		return error;

	/* The console is never scanned out from storage that also holds a frame. */
	overlap = frames_overlap(frame, &display->screen);
	if (overlap)
		return EINVAL;

	/* Succeeded: the plane can be encoded into any later list. */
	return 0;
}

/* Generates one independently encoded unscaled RGB32 plane at the origin with fixed alpha. */
static int
encode_plane(
	const struct drv_bcm2711_boot_screen *extent,
	const struct drv_bcm2711_boot_screen *frame,
	uint32_t memory,
	const struct hvs6_version_words *layout,
	uint32_t *words)
{
	uint32_t order;

	/* The plane words of this HVS's version are needed. */
	if (layout == NULL)
		return EINVAL;

	/* Requires the same dimensions with either independently encoded RGB byte order. */
	if (frame->width != extent->width || frame->height != extent->height)
		return EINVAL;
	if (frame->width == 0 || frame->width > 4096U)
		return EINVAL;
	if (frame->height == 0 || frame->height > 4096U)
		return EINVAL;
	if (frame->format > 1U)
		return ENOTSUP;

	/* Bounds every DMA row inside the 40 bits a plane names and the pixel memory a row takes. */
	if ((frame->physical & 3U) != 0 || frame->physical >= FLIP_ADDRESS_END)
		return EINVAL;
	if (frame->size == 0 || frame->size > FLIP_ADDRESS_END - frame->physical)
		return EINVAL;
	if (frame->pitch < frame->width * 4U || frame->pitch > FLIP_PITCH_MAX)
		return EINVAL;
	if ((frame->pitch & 3U) != 0 || (uint64_t)frame->pitch * frame->height > frame->size)
		return EINVAL;

	/* Encodes a fresh eight-word plane: control, position, alpha, size, context, pixel memory with the address's top, the address, the pitch. */
	order = 2;
	if (frame->format == 1)
		order = 3;
	words[0] = FLIP_CONTROL_OPAQUE | layout->opaque_control | (order << 13);
	words[1] = 0;
	words[2] = FLIP_ALPHA_OPAQUE | layout->opaque_alpha;
	words[3] = ((frame->height - 1U) << 16) | (frame->width - 1U);
	words[4] = FLIP_CONTEXT;
	words[5] = memory | (uint32_t)((frame->physical >> 32) & 0xffU);
	words[6] = (uint32_t)frame->physical;
	words[7] = frame->pitch;

	/* Succeeded: the completed words may be copied into an unused list slot. */
	return 0;
}

/*
 * Tells whether the primary leaves the console out of the list: it covers
 * the whole output from the origin and is opaque, or an overlay lies below
 * it.  The primary is then translucent only to show that overlay through
 * the hole it leaves; outside the hole it is opaque, as a compositor that
 * stacks a video below draws it, so the console would never show.  The
 * one decision for the list, its cache work and its bandwidth.
 */
static bool
console_hidden(
	const struct bcm2711_display *display,
	const struct bcm2711_flip_primary *primary,
	const struct bcm2711_flip_overlay *overlays)
{
	bool below;

	/* A hidden primary lets the console through. */
	if (!primary->shown)
		return false;

	/* A primary away from the origin or smaller than the output leaves console pixels. */
	if (primary->x != 0 || primary->y != 0)
		return false;
	if (primary->frame.width != display->screen.width || primary->frame.height != display->screen.height)
		return false;

	/* A whole-output opaque primary hides it. */
	if (!primary->premultiplied)
		return true;

	/* A translucent one hides it only when it shows an overlay below through its hole. */
	below = below_shown(overlays);
	if (below)
		return true;

	/* Succeeded: the driver's own translucent frame lets the console through. */
	return false;
}

/*
 * Reports the compositor clock a list of these planes needs.
 *
 * The Pi 5 leaves the compositor's clock as the firmware set it, so every
 * list needs the console's rate; the read budget alone bounds the planes.
 */
static uint32_t
required_clock(
	const struct bcm2711_display *display,
	const struct bcm2711_flip_primary *primary,
	const struct bcm2711_flip_overlay *overlays)
{
	(void)primary;
	(void)overlays;

	/* Succeeded: the firmware's rate. */
	return display->console_core_hz;
}

/*
 * Tells the bytes per second a commit's planes may read.
 *
 * It is never less than one page over the whole output, which the HVS reads
 * for the console at this mode already: a mode whose page alone passes the
 * provisional budget still shows pages, without room for an overlay.
 */
static uint64_t
bandwidth_budget(
	const struct bcm2711_display *display)
{
	uint64_t page;

	/* One page, four bytes a pixel at the mode's refresh rate. */
	page = (uint64_t)display->screen.width * display->screen.height * 4U;
	page = page * display->refresh_millihz / 1000U;
	if (page > FLIP_BANDWIDTH_BUDGET)
		return page;

	/* Succeeded: the provisional budget. */
	return FLIP_BANDWIDTH_BUDGET;
}

/*
 * Computes the bytes per second the HVS reads for a list of these planes:
 * each shown plane's source pixels every refresh, four bytes each for
 * RGB32 and one and a half for NV12, and a vertically reduced overlay's as
 * many times as its reduction rounded up (it reads that many source rows
 * in one output row's time).
 */
static uint64_t
read_bandwidth(
	const struct bcm2711_display *display,
	const struct bcm2711_flip_primary *primary,
	const struct bcm2711_flip_overlay *overlays)
{
	uint64_t bytes;
	uint64_t pixels;
	uint64_t rows;
	uint32_t index;
	bool hidden;

	/* The primary, and the console when it shows through, four bytes a pixel. */
	bytes = 0;
	if (primary->shown)
		bytes = (uint64_t)primary->frame.width * primary->frame.height * 4U;
	hidden = console_hidden(display, primary, overlays);
	if (!hidden)
		bytes += (uint64_t)display->screen.width * display->screen.height * 4U;

	/* Every shown overlay's source rectangle, times its vertical reduction rounded up. */
	for (index = 0; index < BCM2711_FLIP_OVERLAYS; index++) {
		/* A hidden overlay is not read. */
		if (!overlays[index].shown)
			continue;
		rows = (overlays[index].src_height + overlays[index].dst_height - 1U) / overlays[index].dst_height;
		pixels = (uint64_t)overlays[index].src_width * overlays[index].src_height * rows;
		if (overlays[index].frame.format == BCM2711_FLIP_FORMAT_NV12) {
			/* A Y byte a pixel and a CbCr pair every four. */
			bytes += pixels * 3U / 2U;
		} else {
			/* Four bytes a pixel. */
			bytes += pixels * 4U;
		}
	}

	/* Succeeded: those bytes at the mode's refresh rate. */
	return bytes * display->refresh_millihz / 1000U;
}

/*
 * Tells whether the HVS's clock keeps up with a state that shows an NV12
 * picture on the first overlay; a state without one always does.  The
 * primary, the console when it shows through and the other overlays are
 * unscaled.
 */
static bool
picture_load_fits(
	const struct bcm2711_display *display,
	const struct bcm2711_flip_primary *primary,
	const struct bcm2711_flip_overlay *overlays)
{
	const struct bcm2711_flip_overlay *picture;
	uint64_t pixels;
	uint32_t index;
	bool hidden;
	bool fits;

	/* Only a shown picture is counted. */
	picture = &overlays[0];
	if (!picture->shown || picture->frame.format != BCM2711_FLIP_FORMAT_NV12)
		return true;

	/* The unscaled planes' output pixels. */
	pixels = 0;
	if (primary->shown)
		pixels = (uint64_t)primary->frame.width * primary->frame.height;
	hidden = console_hidden(display, primary, overlays);
	if (!hidden)
		pixels += (uint64_t)display->screen.width * display->screen.height;
	for (index = 1; index < BCM2711_FLIP_OVERLAYS; index++) {
		/* A hidden overlay is not read. */
		if (overlays[index].shown)
			pixels += (uint64_t)overlays[index].dst_width * overlays[index].dst_height;
	}

	/* Succeeded: whether those and the picture fit the clock. */
	fits = hvs6_nv12_load_fits(pixels, picture->dst_width, picture->dst_height,
				   display->refresh_millihz, display->console_core_hz);
	return fits;
}

/*
 * Records the clock a list needs; the firmware's rate is the only one.
 *
 * Refuses a list that would need more than the firmware's rate, which the
 * required clock never reports.
 */
static int
raise_clock(
	struct bcm2711_display *display,
	uint32_t required)
{
	unsigned long enabled;

	/* Refuses bandwidth beyond the firmware's clock. */
	if (required == 0 || required > display->max_core_hz)
		return ENOTSUP;

	/* Publishes the rate for later records. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	display->flip.core_hz = display->max_core_hz;

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Succeeded: the clock already runs at the rate every list needs. */
	return 0;
}

/* Records the console's clock once the console list is adopted; nothing is asked of the firmware. */
static void
lower_clock(
	struct bcm2711_display *display,
	uint32_t hz)
{
	unsigned long enabled;

	/* Publishes the rate. */
	enabled = spin_lock_irqsave(&display->flip.guard);

	display->flip.core_hz = hz;

	spin_unlock_irqrestore(&display->flip.guard, enabled);
}

/*
 * Checks sole ownership and unchanged timing before any list publication.
 *
 * The shown channel must keep the control word it had when the device
 * attached, and its pixel valve must run.  Ordinarily the current list must
 * be one the state knows the hardware may read (the adopted one or a
 * published one) and the next list the newest published; recovery accepts
 * any of this driver's lists on both.
 */
static int
check_pipeline(
	struct bcm2711_display *display,
	bool recovering)
{
	struct bcm2712_display *hvs6;
	volatile uint8_t *hvs;
	volatile uint8_t *pv;
	uint32_t control;
	uint32_t current;
	uint32_t next;
	uint32_t newest;
	uint32_t slot;
	uint32_t index;
	uint32_t list;
	bool known;

	/* Requires the shown channel's control word (enable, size), unchanged since the device attached. */
	hvs6 = bcm2712_display_of(display);
	hvs = display->compositor.mapped;
	pv = display->timing[display->port].mapped;
	control = kern_mmio_read32(hvs + bcm2712_display_register_offset(hvs6, BCM2712_HVS_CTRL0));
	if (control != hvs6->attach_control0)
		return EBUSY;

	/* Requires ongoing pixel flow; a stopped source cannot prove buffer retirement. */
	control = kern_mmio_read32(pv + BCM2712_VALVE_CONTROL);
	if ((control & 1U) == 0)
		return EBUSY;
	control = kern_mmio_read32(pv + BCM2712_VALVE_V_CONTROL);
	if ((control & 1U) == 0)
		return EBUSY;

	/* Recovery may overwrite only our own known lists, never a foreign owner. */
	current = kern_mmio_read32(hvs + bcm2712_display_register_offset(hvs6, BCM2712_HVS_DL)) & BCM2712_HVS_HEAD_MASK;
	next = kern_mmio_read32(hvs + bcm2712_display_register_offset(hvs6, BCM2712_HVS_LPTRS)) & BCM2712_HVS_HEAD_MASK;
	if (recovering) {
		/* The console and the three slots are the only lists this component writes. */
		known = false;
		if (current == console_list(display))
			known = true;
		for (slot = 0; slot < BCM2711_FLIP_SLOTS; slot++) {
			/* A slot's list address. */
			list = slot_list(display, slot);
			if (current == list)
				known = true;
		}

		/* A foreign current list is never overwritten. */
		if (!known)
			return EBUSY;

		/* The next list is ours too. */
		known = false;
		if (next == console_list(display))
			known = true;
		for (slot = 0; slot < BCM2711_FLIP_SLOTS; slot++) {
			/* A slot's list address. */
			list = slot_list(display, slot);
			if (next == list)
				known = true;
		}

		/* A foreign next list is never replaced. */
		if (!known)
			return EBUSY;
	} else {
		/* The hardware shows the adopted list or one published since. */
		known = false;
		if (current == display->flip.active_list)
			known = true;
		for (index = 0; index < display->flip.pending_count; index++) {
			/* A published list the hardware may have taken already. */
			list = slot_list(display, display->flip.pending[index]);
			if (current == list)
				known = true;
		}

		/* Any other current list means another owner wrote the pointers. */
		if (!known)
			return EBUSY;

		/* The next pointer still holds the newest list this component published. */
		newest = display->flip.active_list;
		if (display->flip.pending_count != 0)
			newest = slot_list(display, display->flip.pending[display->flip.pending_count - 1U]);
		if (next != newest)
			return EBUSY;
	}

	/* Succeeded: the list memory and the channel's pointer belong to this owner. */
	return 0;
}

/* Tests two physical intervals for a shared byte. */
static bool
frames_overlap(
	const struct drv_bcm2711_boot_screen *a,
	const struct drv_bcm2711_boot_screen *b)
{
	/* Rejects adjacent intervals only when they share an actual byte. */
	if (a->physical >= b->physical + b->size)
		return false;
	if (b->physical >= a->physical + a->size)
		return false;

	/* Succeeded: both descriptions refer to at least one common DMA byte. */
	return true;
}

/* Tests whether a frame shares a byte with a range of storage. */
static bool
range_overlaps(
	const struct drv_bcm2711_boot_screen *frame,
	uint64_t physical,
	uint64_t bytes)
{
	/* The range ends before the frame, or starts after it. */
	if (physical + bytes <= frame->physical)
		return false;
	if (physical >= frame->physical + frame->size)
		return false;

	/* Succeeded: they share at least one byte. */
	return true;
}

/* Checks an owner against the lease copy; the caller holds the guard. */
static int
owner_matches_locked(
	const struct bcm2711_display *display,
	const struct bcm2711_flip_owner *owner)
{
	/* Another open's lease, a different lease of the same open, or none. */
	if (display->flip.owner != owner->session || display->flip.lease != owner->lease)
		return EBUSY;

	/* A lease being released records nothing more. */
	if (display->flip.revoking)
		return EBUSY;

	/* Succeeded: the owner may change the planes. */
	return 0;
}

/*
 * Publishes a list made from the recorded state, when one can go out.
 *
 * Called with the guard held, by records and by the vblank IRQ.  No list
 * goes out while the state is uncertain, the console is coming back or the
 * newest list already shows the state.  With no list out, the new one goes
 * to a free slot; with one out, the new one replaces it (the hardware takes
 * one complete list or the other); with two out, the change waits for the
 * next adoption.
 */
static int
publish_locked(
	struct bcm2711_display *display)
{
	uint32_t slot;
	uint32_t list;
	bool fresh;
	int error;

	/* Only an attached, certain pipeline outside a restore takes lists. */
	if (!display->flip.attached || display->flip.uncertain || display->flip.restoring)
		return 0;
	if (display->flip.console_pending)
		return 0;

	/* The newest list already shows every record. */
	if (display->flip.list_serial == display->flip.state_serial)
		return 0;

	/* Two lists are out: the next adoption carries the change. */
	if (display->flip.pending_count == 2U)
		return 0;

	/* The channel and the list pointers must still be ours. */
	error = check_pipeline(display, false);
	if (error != 0) {
		display->flip.uncertain = true;
		waitq_wake_all(&display->flip.adoption_waitq);
		return error;
	}

	/* At most two slots are used now (the adopted list and one out), so one is free. */
	for (slot = 0; slot < BCM2711_FLIP_SLOTS; slot++) {
		/* An unused slot's list is never read by the hardware. */
		if (!display->flip.slots[slot].used)
			break;
	}

	/* A fourth list cannot be out: the count above makes this impossible. */
	if (slot == BCM2711_FLIP_SLOTS)
		__builtin_trap();

	/* Writes the whole list, then points the hardware at it. */
	list = write_list_locked(display, slot);
	fresh = true;
	if (display->flip.pending_count != 0) {
		/* A replacement must not drop a vblank the list it replaces may still need. */
		fresh = false;
	}

	/* The hardware follows the pointer at a coming frame start. */
	publish_list(display, list, fresh);

	/* The list is out, the newest, and shows every record so far. */
	display->flip.pending[display->flip.pending_count] = slot;
	display->flip.pending_count++;
	display->flip.list_serial = display->flip.state_serial;

	/* Succeeded: the hardware takes the list at a coming frame start. */
	return 0;
}

/*
 * Writes a list made from the recorded state into an unused slot.
 *
 * The list is, from the bottom, the console (unless the primary hides it),
 * the overlays below the primary, the primary, the overlays above it, the
 * cursor and the terminator (hvs6_list_stack()).  Returns the list's
 * address; the slot records what the list names.
 */
static uint32_t
write_list_locked(
	struct bcm2711_display *display,
	uint32_t slot)
{
	struct drv_bcm2711_boot_screen extent;
	struct bcm2711_flip_primary *primary;
	struct hvs6_list_parts parts;
	struct hvs6_plane_places places;
	struct hvs6_overlay view;
	uint32_t console[FLIP_CONSOLE_MAX_WORDS];
	uint32_t primary_words[FLIP_PLANE_WORDS];
	uint32_t cursor[FLIP_PLANE_WORDS];
	uint32_t words[FLIP_LIST_MAX_WORDS];
	uint32_t count;
	uint32_t index;
	uint32_t list;
	bool hidden;
	int error;

	/* The console below everything, unless the primary hides it. */
	primary = &display->flip.primary;
	kern_memset(&parts, 0, sizeof(parts));
	hidden = console_hidden(display, primary, display->flip.overlays);
	if (!hidden) {
		parts.console = console;
		parts.console_words = console_words(display, console);
	}

	/* The primary at its place, opaque or with premultiplied alpha; it was checked when recorded. */
	if (primary->shown) {
		extent = display->screen;
		extent.width = primary->frame.width;
		extent.height = primary->frame.height;
		error = encode_plane(&extent, &primary->frame, BCM2712_UPM_PRIMARY, version_words(display), primary_words);
		if (error != 0)
			__builtin_trap();
		primary_words[1] = (primary->y << 16) | primary->x;
		if (primary->premultiplied) {
			/* Per-pixel alpha instead of the fixed one, premultiplied. */
			primary_words[0] &= ~(3U << 18);
			primary_words[2] = FLIP_ALPHA_PREMULTIPLIED;
		}
		parts.primary = primary_words;
	}

	/* Each overlay's plane, in plane order, with where it stacks; each was checked when recorded. */
	plane_places(display, &places);
	for (index = 0; index < BCM2711_FLIP_OVERLAYS; index++) {
		/* A hidden overlay adds no words. */
		overlay_view(&display->flip.overlays[index], &view);
		parts.overlay_counts[index] = hvs6_overlay_words(&view, index, &places, parts.overlay_words[index]);
		parts.overlay_below[index] = view.below;
	}

	/* The cursor on top, clipped to the output; it adds nothing when hidden or wholly outside. */
	parts.cursor = cursor;
	parts.cursor_words = cursor_words(display, cursor);

	/* The planes stacked from the bottom, then the terminator. */
	count = hvs6_list_stack(&parts, words);
	words[count] = FLIP_LIST_END;
	count++;

	/* Fresh context words go into the unused slot; the hardware does not read it yet. */
	list = slot_list(display, slot);
	for (index = 0; index < count; index++)
		kern_mmio_write32(display->compositor.mapped + BCM2712_HVS_LIST_MEMORY + (list + index) * 4U, words[index]);

	/* The slot names the frame and the cursor image until a later adoption retires it. */
	display->flip.slots[slot].used = true;
	display->flip.slots[slot].serial = display->flip.state_serial;
	display->flip.slots[slot].has_frame = primary->shown;
	kern_memset(&display->flip.slots[slot].frame, 0, sizeof(display->flip.slots[slot].frame));
	if (primary->shown)
		display->flip.slots[slot].frame = primary->frame;
	display->flip.slots[slot].cursor_image = 0;
	if (parts.cursor_words != 0)
		display->flip.slots[slot].cursor_image = display->flip.cursor.physical;

	/* Succeeded: the complete list waits in its slot. */
	return list;
}

/*
 * Points the shown channel's list pointer at a complete list, with the guard held.
 *
 * A fresh publication (no list of ours out) discards a stale vblank status
 * first; a replacement leaves it, as the list it replaces may have been
 * taken at that very frame start.
 */
static void
publish_list(
	struct bcm2711_display *display,
	uint32_t list,
	bool fresh)
{
	struct bcm2712_display *hvs6;
	uint32_t pointers;
	uint32_t offset;

	/* A fresh publication starts from a quiet vblank source. */
	hvs6 = bcm2712_display_of(display);
	if (fresh)
		kern_mmio_write32(display->timing[display->port].mapped + BCM2712_VALVE_INTSTAT, BCM2712_VALVE_VFP_START);

	/* The complete list precedes the pointer the hardware follows; the pointer's other bits stay. */
	offset = bcm2712_display_register_offset(hvs6, BCM2712_HVS_LPTRS);
	kern_io_write_barrier();
	pointers = kern_mmio_read32(display->compositor.mapped + offset);
	pointers = (pointers & ~BCM2712_HVS_HEAD_MASK) | list;
	kern_mmio_write32(display->compositor.mapped + offset, pointers);
	kern_io_write_barrier();
}

/* Returns a list slot's address in list-memory words: after the console list's area, one after another. */
static uint32_t
slot_list(
	const struct bcm2711_display *display,
	uint32_t slot)
{
	const struct bcm2712_display *hvs6;

	/* The slots follow the console list's area. */
	hvs6 = (const struct bcm2712_display *)(const void *)display;

	/* Succeeded: the slot's first word. */
	return hvs6->own_head + BCM2712_HVS_CONSOLE_WORDS + slot * BCM2712_HVS_SLOT_WORDS;
}

/* Returns the console list's address: the driver's copy of the firmware's list. */
static uint32_t
console_list(
	const struct bcm2711_display *display)
{
	const struct bcm2712_display *hvs6;

	/* The copy the takeover made and the hardware took. */
	hvs6 = (const struct bcm2712_display *)(const void *)display;

	/* Succeeded: its first word. */
	return hvs6->own_head;
}

/* Returns the filter kernel's address in list-memory words: right after the third slot. */
static uint32_t
filter_list(
	const struct bcm2711_display *display)
{
	/* Succeeded: the word after the last slot's. */
	return slot_list(display, BCM2711_FLIP_SLOTS);
}

/*
 * Copies the console's planes (the firmware's elements, with their own
 * pixel memory) from the console list, without its END word; returns the
 * word count.
 */
static uint32_t
console_words(
	const struct bcm2711_display *display,
	uint32_t *words)
{
	const struct bcm2712_display *hvs6;
	uint32_t count;
	uint32_t index;

	/* The console list's words but its END word, at most the room a list keeps for them. */
	hvs6 = (const struct bcm2712_display *)(const void *)display;
	count = hvs6->own_words - 1U;
	if (count > FLIP_CONSOLE_MAX_WORDS)
		__builtin_trap();

	/* Copies them out of the list memory. */
	for (index = 0; index < count; index++)
		words[index] = kern_mmio_read32(display->compositor.mapped + BCM2712_HVS_LIST_MEMORY + (hvs6->own_head + index) * 4U);

	/* Succeeded: the console's planes. */
	return count;
}

/*
 * Encodes the cursor plane clipped to the output, returning its word count (0 when nothing shows).
 *
 * The plane is unscaled with per-pixel premultiplied alpha, like a
 * translucent primary; clipping at the left and top moves the start of the
 * image rather than the plane.
 */
static uint32_t
cursor_words(
	const struct bcm2711_display *display,
	uint32_t *words)
{
	const struct bcm2711_flip_cursor *cursor;
	int64_t x;
	int64_t y;
	int64_t width;
	int64_t height;
	uint32_t offset;
	uint32_t order;

	/* A hidden cursor adds no plane. */
	cursor = &display->flip.cursor;
	if (!cursor->shown)
		return 0;
	x = cursor->x;
	y = cursor->y;
	width = cursor->width;
	height = cursor->height;
	offset = 0;

	/* Columns left of the output are skipped in the image. */
	if (x < 0) {
		if (-x >= width)
			return 0;
		offset += (uint32_t)(-x) * 4U;
		width += x;
		x = 0;
	}

	/* Rows above the output are skipped in the image. */
	if (y < 0) {
		if (-y >= height)
			return 0;
		offset += (uint32_t)(-y) * cursor->pitch;
		height += y;
		y = 0;
	}

	/* Columns and rows beyond the right and bottom are cut off. */
	if (x >= display->screen.width || y >= display->screen.height)
		return 0;
	if (x + width > display->screen.width)
		width = display->screen.width - x;
	if (y + height > display->screen.height)
		height = display->screen.height - y;

	/* The same eight words as a frame plane, at its position, with per-pixel alpha and the cursor's pixel memory. */
	order = 2;
	if (cursor->format == 1)
		order = 3;
	words[0] = FLIP_CONTROL_BLENDED | (order << 13);
	words[1] = ((uint32_t)y << 16) | (uint32_t)x;
	words[2] = FLIP_ALPHA_PREMULTIPLIED;
	words[3] = ((uint32_t)(height - 1) << 16) | (uint32_t)(width - 1);
	words[4] = FLIP_CONTEXT;
	words[5] = BCM2712_UPM_CURSOR;
	words[6] = cursor->physical + offset;
	words[7] = cursor->pitch;

	/* Succeeded: one plane follows the frame's. */
	return FLIP_PLANE_WORDS;
}

/*
 * Settles the published list at pending index found as adopted; the caller holds the guard.
 *
 * The lists older than it (the adopted one and those published before it)
 * can no longer be read, so their slots are free; the record numbers the
 * adopted list shows are adopted.
 */
static void
adopt_slot_locked(
	struct bcm2711_display *display,
	uint32_t found,
	uint32_t current)
{
	uint32_t slot;
	uint32_t index;

	/* The list adopted before and the ones published before this one are gone. */
	if (display->flip.active_slot != BCM2711_FLIP_NO_SLOT)
		display->flip.slots[display->flip.active_slot].used = false;
	for (index = 0; index < found; index++)
		display->flip.slots[display->flip.pending[index]].used = false;

	/* The adopted list is the active one; later published ones stay out. */
	slot = display->flip.pending[found];
	display->flip.active_slot = slot;
	display->flip.active_list = current;
	for (index = found + 1U; index < display->flip.pending_count; index++)
		display->flip.pending[index - found - 1U] = display->flip.pending[index];
	display->flip.pending_count -= found + 1U;

	/* A list is made from the whole state, so every record up to its number is shown or replaced. */
	if (display->flip.slots[slot].serial > display->flip.adopted_serial)
		display->flip.adopted_serial = display->flip.slots[slot].serial;
}

/* Waits for the console list's adoption after a restore published it, at most 100 ms. */
static int
wait_console(
	struct bcm2711_display *display)
{
	unsigned long enabled;
	uint64_t deadline;
	uint64_t observed;
	uint64_t now;
	int error;

	/* Sleeps until the IRQ sees the console adopted, or the deadline. */
	deadline = clock_ticks() + FLIP_ADOPTION_TICKS;
	enabled = spin_lock_irqsave(&display->flip.guard);

	for (;;) {
		/* The console is the current list again. */
		if (!display->flip.console_pending) {
			error = 0;
			break;
		}

		/* The deadline passed: every image stays until a later restore succeeds. */
		now = clock_ticks();
		if (now >= deadline) {
			display->flip.uncertain = true;
			display->flip.restoring = false;
			waitq_wake_all(&display->flip.adoption_waitq);
			error = ETIMEDOUT;
			break;
		}

		/* Sleeps until the next adoption or the deadline. */
		observed = waitq_sequence(&display->flip.adoption_waitq);
		(void)waitq_sleep(&display->flip.adoption_waitq, &display->flip.guard, observed, deadline, 0U);
	}

	spin_unlock_irqrestore(&display->flip.guard, enabled);

	/* Reports the missing adoption. */
	if (error != 0)
		return error;

	/* Succeeded: the hardware shows the console list. */
	return 0;
}

/*
 * Makes the new state of every plane from the recorded one and a commit's changes; the caller holds the guard.
 *
 * A change whose serial is not above its plane's last one is dropped
 * (recorded false) and changes nothing.  retired counts the borrowed images
 * the recorded changes replace or hide.  Nothing of the state changes here.
 */
static int
view_changes_locked(
	struct bcm2711_display *display,
	struct bcm2711_flip_change *changes,
	uint32_t count,
	struct bcm2711_flip_primary *primary,
	struct bcm2711_flip_overlay *overlays,
	uint32_t *retired)
{
	struct bcm2711_flip_change *change;
	struct bcm2711_flip_overlay *overlay;
	struct bcm2711_buffer *old_hold;
	uint32_t index;
	uint32_t shown;
	int error;

	/* Starts from the recorded planes. */
	*primary = display->flip.primary;
	kern_memcpy(overlays, display->flip.overlays, sizeof(display->flip.overlays));
	*retired = 0;

	/* Applies each change to the view, in the order given (each plane once). */
	for (index = 0; index < count; index++) {
		/* A plane this output has. */
		change = &changes[index];
		change->recorded = false;
		if (change->plane >= BCM2711_FLIP_PLANES)
			return EINVAL;

		/* A new image is only for a shown plane. */
		if (change->image && !change->shown)
			return EINVAL;

		/* A serial at or below the plane's last one was overtaken: dropped. */
		if (change->serial <= display->flip.plane_serials[change->plane])
			continue;
		change->recorded = true;

		/* The primary: the whole output, unscaled and opaque, from its new or kept image. */
		if (change->plane == 0) {
			old_hold = primary->hold;
			if (change->shown) {
				/* A kept image needs one recorded before. */
				if (change->image) {
					primary->frame = change->frame;
					primary->hold = change->hold;
				} else if (primary->frame.width == 0) {
					return EINVAL;
				}

				/* The source is the whole image and the destination the whole output. */
				if (change->src_x != 0 || change->src_y != 0 || change->dst_x != 0 || change->dst_y != 0)
					return EINVAL;
				if (change->src_width != primary->frame.width || change->src_height != primary->frame.height)
					return EINVAL;
				if (change->dst_width != display->screen.width || change->dst_height != display->screen.height)
					return EINVAL;
				primary->shown = true;
				primary->premultiplied = false;
				primary->x = 0;
				primary->y = 0;
				error = check_primary(display, primary);
				if (error != 0)
					return error;
			} else {
				/* A hidden primary borrows no image; the console shows. */
				kern_memset(primary, 0, sizeof(*primary));
			}

			/* A new image, or hiding, lets the old one go once adopted. */
			if (old_hold != NULL && (change->image || !change->shown))
				(*retired)++;
			continue;
		}

		/* An overlay: an unscaled part of its new or kept image, inside the output. */
		overlay = &overlays[change->plane - 1U];
		old_hold = overlay->hold;
		if (change->shown) {
			/* A kept image needs one recorded before. */
			if (change->image) {
				overlay->frame = change->frame;
				overlay->chroma_offset = change->chroma_offset;
				overlay->colour = change->colour;
				overlay->full_range = change->full_range;
				overlay->hold = change->hold;
			} else if (overlay->frame.width == 0) {
				return EINVAL;
			}

			/* The overlay's stacking and rectangles, checked against its image and the output. */
			overlay->shown = true;
			overlay->below = change->below;
			overlay->src_x = change->src_x;
			overlay->src_y = change->src_y;
			overlay->src_width = change->src_width;
			overlay->src_height = change->src_height;
			overlay->dst_x = change->dst_x;
			overlay->dst_y = change->dst_y;
			overlay->dst_width = change->dst_width;
			overlay->dst_height = change->dst_height;
			error = check_overlay(display, overlay, change->plane - 1U);
			if (error != 0)
				return error;
		} else {
			/* A hidden overlay borrows no image and keeps none. */
			kern_memset(overlay, 0, sizeof(*overlay));
		}

		/* A new image, or hiding, lets the old one go once adopted. */
		if (old_hold != NULL && (change->image || !change->shown))
			(*retired)++;
	}

	/* An overlay shows over a primary, never over the console alone. */
	shown = 0;
	for (index = 0; index < BCM2711_FLIP_OVERLAYS; index++) {
		/* Counts the shown overlays. */
		if (overlays[index].shown)
			shown++;
	}

	/* A shown overlay needs the primary under it. */
	if (shown != 0 && !primary->shown)
		return EINVAL;

	/* Succeeded: the view is the state the commit would record. */
	return 0;
}

/*
 * Checks that an overlay (index 0 or 1) shows a part of an encodable image,
 * inside the output and within the scaling limits.
 */
static int
check_overlay(
	const struct bcm2711_display *display,
	const struct bcm2711_flip_overlay *overlay,
	uint32_t index)
{
	const struct drv_bcm2711_boot_screen *frame;
	bool overlap;
	bool scaled;
	int error;

	/* An encodable image inside the 40 bits a plane names: RGB32 rows, or an NV12 picture. */
	frame = &overlay->frame;
	if (frame->width == 0 || frame->width > 4096U || frame->height == 0 || frame->height > 4096U)
		return EINVAL;
	if ((frame->physical & 3U) != 0 || frame->physical >= FLIP_ADDRESS_END)
		return EINVAL;
	if (frame->size == 0 || frame->size > FLIP_ADDRESS_END - frame->physical)
		return EINVAL;
	if (frame->format == BCM2711_FLIP_FORMAT_NV12) {
		/* The picture's halves, its pixel memory and its source. */
		error = check_picture(display, overlay, index);
		if (error != 0)
			return error;
	} else if (frame->format <= BCM2711_FLIP_FORMAT_RGBA) {
		/* Aligned four-byte rows inside the image's bytes. */
		if (frame->pitch < frame->width * 4U || frame->pitch > FLIP_PITCH_MAX || (frame->pitch & 3U) != 0)
			return EINVAL;
		if ((uint64_t)frame->pitch * frame->height > frame->size)
			return EINVAL;
	} else {
		/* No other format. */
		return EINVAL;
	}

	/* The console is never scanned out from storage that also holds a frame. */
	overlap = frames_overlap(frame, &display->screen);
	if (overlap)
		return EINVAL;

	/* The source rectangle lies inside the image. */
	if (overlay->src_width == 0 || overlay->src_height == 0)
		return EINVAL;
	if (overlay->src_x > frame->width || overlay->src_width > frame->width - overlay->src_x)
		return EINVAL;
	if (overlay->src_y > frame->height || overlay->src_height > frame->height - overlay->src_y)
		return EINVAL;

	/* The destination rectangle lies inside the output. */
	if (overlay->dst_width == 0 || overlay->dst_height == 0)
		return EINVAL;
	if (overlay->dst_x > display->screen.width || overlay->dst_width > display->screen.width - overlay->dst_x)
		return EINVAL;
	if (overlay->dst_y > display->screen.height || overlay->dst_height > display->screen.height - overlay->dst_y)
		return EINVAL;

	/* The plane's size fields hold 13 bits, its position 12. */
	if (overlay->dst_width > 8191U || overlay->dst_height > 8191U)
		return ENOSPC;
	if (overlay->dst_x > 4095U || overlay->dst_y > 4095U)
		return ENOSPC;

	/* Of the scaled planes, the HVS6 lists encode only an NV12 picture's. */
	scaled = overlay_scaled(overlay);
	if (scaled && frame->format != BCM2711_FLIP_FORMAT_NV12)
		return ENOSPC;

	/* A scaled destination is not too small, nor shrunk further than the trapezoid goes. */
	if (scaled) {
		if (overlay->dst_width < FLIP_SCALED_MIN || overlay->dst_height < FLIP_SCALED_MIN)
			return ENOSPC;
		if (overlay->src_width > FLIP_SHRINK_MAX * overlay->dst_width)
			return ENOSPC;
		if (overlay->src_height > FLIP_SHRINK_MAX * overlay->dst_height)
			return ENOSPC;
	}

	/* Succeeded: the overlay can be encoded into any later list. */
	return 0;
}

/*
 * Checks an NV12 picture an overlay shows: only the first overlay, whose
 * pixel memory is split between the two halves (so a row is at most
 * HVS6_NV12_PITCH_MAX bytes); rows of at least the width, on four bytes;
 * the CbCr rows after the Y rows and inside the image's bytes; a source of
 * even place and size, at least FLIP_NV12_MIN on each axis, so a CbCr pair
 * is never split; and a CbCr line that fits the overlay's part of the line
 * buffer.  ENOSPC on an HVS version whose words are not known, on an HVS
 * whose colour tables could not be loaded, and for a full-range or BT.2020
 * picture, whose conversion is not loaded.
 */
static int
check_picture(
	const struct bcm2711_display *display,
	const struct bcm2711_flip_overlay *overlay,
	uint32_t index)
{
	const struct bcm2712_display *hvs6;
	const struct drv_bcm2711_boot_screen *frame;
	const struct hvs6_version_words *layout;
	uint32_t lines;

	/* The first overlay's split pixel memory, and rows that fit it. */
	frame = &overlay->frame;
	if (index != 0)
		return EINVAL;

	/* A version whose words are known, and a picture the loaded conversion shows right. */
	hvs6 = (const struct bcm2712_display *)(const void *)display;
	layout = hvs6_version_words(hvs6->version);
	if (layout == NULL || !hvs6->colour_bt709)
		return ENOSPC;
	if (overlay->full_range || overlay->colour == HVS6_COLOUR_BT2020)
		return ENOSPC;
	if (frame->pitch < frame->width || frame->pitch > HVS6_NV12_PITCH_MAX || (frame->pitch & 3U) != 0)
		return EINVAL;

	/* The CbCr rows after the Y rows, every row inside the image's bytes. */
	if ((overlay->chroma_offset & 3U) != 0 || overlay->chroma_offset < (uint64_t)frame->pitch * frame->height)
		return EINVAL;
	if ((uint64_t)overlay->chroma_offset + (uint64_t)frame->pitch * (frame->height / 2U) > frame->size)
		return EINVAL;

	/* A source of even place and size, never too small. */
	if (((overlay->src_x | overlay->src_y | overlay->src_width | overlay->src_height) & 1U) != 0)
		return EINVAL;
	if (overlay->src_width < FLIP_NV12_MIN || overlay->src_height < FLIP_NV12_MIN)
		return EINVAL;

	/* The CbCr channel's lines in the overlay's part of the line buffer. */
	lines = hvs6_nv12_line_buffer_words(overlay->src_width);
	if (lines > HVS6_LINE_BUFFER_REGION)
		return ENOSPC;

	/* Succeeded: the picture can be encoded. */
	return 0;
}

/*
 * Records a checked commit view as the state; the caller holds the guard and has advanced the state's number.
 *
 * Each recorded change's plane takes its new state and serial; a replaced
 * or hidden borrowed image waits for the adoption of a list made from this
 * number or later.
 */
static void
apply_changes_locked(
	struct bcm2711_display *display,
	struct bcm2711_flip_change *changes,
	uint32_t count,
	const struct bcm2711_flip_primary *primary,
	const struct bcm2711_flip_overlay *overlays)
{
	struct bcm2711_buffer *old_hold;
	uint32_t index;
	uint32_t plane;

	/* Moves the replaced images to the waiting room and the plane serials forward. */
	for (index = 0; index < count; index++) {
		/* A dropped change leaves its plane alone. */
		if (!changes[index].recorded)
			continue;
		plane = changes[index].plane;
		old_hold = display->flip.primary.hold;
		if (plane != 0)
			old_hold = display->flip.overlays[plane - 1U].hold;
		if (old_hold != NULL && (changes[index].image || !changes[index].shown)) {
			display->flip.retiring[display->flip.retiring_count].hold = old_hold;
			display->flip.retiring[display->flip.retiring_count].serial = display->flip.state_serial;
			display->flip.retiring_count++;
		}

		/* The plane's serial: later commits with a serial at or below it are dropped. */
		display->flip.plane_serials[plane] = changes[index].serial;
	}

	/* The view is the state now; another commit's view taken before is stale. */
	display->flip.primary = *primary;
	kern_memcpy(display->flip.overlays, overlays, sizeof(display->flip.overlays));
	display->flip.planes_generation++;
}

/* Describes a recorded overlay as the planes' encoder reads it. */
static void
overlay_view(
	const struct bcm2711_flip_overlay *overlay,
	struct hvs6_overlay *view)
{
	/* The stacking, the image and its halves, and the rectangles. */
	view->shown = overlay->shown;
	view->below = overlay->below;
	view->format = HVS6_FORMAT_BGRA;
	if (overlay->frame.format == BCM2711_FLIP_FORMAT_RGBA)
		view->format = HVS6_FORMAT_RGBA;
	if (overlay->frame.format == BCM2711_FLIP_FORMAT_NV12)
		view->format = HVS6_FORMAT_NV12;
	view->physical = overlay->frame.physical;
	view->pitch = overlay->frame.pitch;
	view->chroma_offset = overlay->chroma_offset;
	view->colour = overlay->colour;
	view->full_range = overlay->full_range;
	view->src_x = overlay->src_x;
	view->src_y = overlay->src_y;
	view->src_width = overlay->src_width;
	view->src_height = overlay->src_height;
	view->dst_x = overlay->dst_x;
	view->dst_y = overlay->dst_y;
	view->dst_width = overlay->dst_width;
	view->dst_height = overlay->dst_height;
}

/* Names the plane words of this display's HVS version. */
static const struct hvs6_version_words *
version_words(
	const struct bcm2711_display *display)
{
	const struct bcm2712_display *hvs6;
	const struct hvs6_version_words *layout;

	/* The version was read from the hardware when the display was found. */
	hvs6 = (const struct bcm2712_display *)(const void *)display;
	layout = hvs6_version_words(hvs6->version);

	/* Succeeded: the version's row, or NULL. */
	return layout;
}

/*
 * Sets what the overlays report: RGB32 at its own size (a scaled one is
 * refused), below the primary as well as above.  The first overlay can also
 * show NV12 scaled to its destination; it reports it, and that only NV12
 * scales, when the HVS's version has its words, the colour conversion holds
 * BT.709, and a page with a 1920x1080 picture fits the output's bandwidth
 * and the HVS's clock.
 */
static void
report_overlays(
	struct bcm2711_display *display)
{
	const struct bcm2712_display *hvs6;
	uint32_t index;
	uint32_t width;
	uint32_t height;
	bool fits;
	bool able;

	/* RGB32 on both, unscaled. */
	for (index = 0; index < BCM2711_FLIP_OVERLAYS; index++) {
		display->overlay_formats[index] = GPU_DISPLAY_FORMAT_BGRA8888 | GPU_DISPLAY_FORMAT_RGBA8888;
		display->overlay_scaling[index] = 0;
	}
	display->overlay_max_src_width = 4096U;
	display->overlay_below = true;

	/* Whether the first overlay could show video here. */
	hvs6 = (const struct bcm2712_display *)(const void *)display;
	fits = hvs6_nv12_fits(display->screen.width, display->screen.height, display->refresh_millihz,
			      FLIP_BANDWIDTH_BUDGET, display->console_core_hz);
	able = false;
	if (hvs6_version_words(hvs6->version) != NULL && hvs6->colour_bt709 && fits)
		able = true;

	/* The largest source it could take: what a page leaves of the bandwidth. */
	width = 0;
	height = 0;
	if (able)
		(void)hvs6_nv12_largest(display->screen.width, display->screen.height, display->refresh_millihz,
					FLIP_BANDWIDTH_BUDGET, &width, &height);
	display->overlay_nv12_max_width = width;
	display->overlay_nv12_max_height = height;
	kern_logf_debug(KERN_LOG_CLASS_VIDEOCORE,
			"hvs6: core clock %u Hz%s; NV12 %s on this output, sources up to %ux%u\n",
			display->console_core_hz, hvs6->core_hz_assumed ? " (assumed)" : "",
			able ? "possible" : "not possible", width, height);

	/* The report, once it is turned on. */
	if (FLIP_NV12_ADVERTISED != 0 && able) {
		display->overlay_formats[0] |= GPU_DISPLAY_FORMAT_NV12;
		display->overlay_scaling[0] = GPU_DISPLAY_OVERLAY_SCALE_UP | GPU_DISPLAY_OVERLAY_SCALE_DOWN_X |
		    GPU_DISPLAY_OVERLAY_SCALE_DOWN_Y | GPU_DISPLAY_OVERLAY_SCALE_NV12_ONLY;
	}
}

/* Tells whether a recorded overlay still borrows an image; the caller holds the guard. */
static bool
overlays_hold_locked(
	const struct bcm2711_display *display)
{
	uint32_t index;

	/* Any overlay's hold. */
	for (index = 0; index < BCM2711_FLIP_OVERLAYS; index++) {
		/* One is enough. */
		if (display->flip.overlays[index].hold != NULL)
			return true;
	}

	/* No overlay holds anything. */
	return false;
}

/*
 * Names the places the overlays' planes use: each overlay's own pixel
 * memory for RGB32, the first overlay's part of the line buffer (its first
 * half) and the filter kernel's list word.
 */
static void
plane_places(
	const struct bcm2711_display *display,
	struct hvs6_plane_places *places)
{
	const struct bcm2712_display *hvs6;

	/* The pixel memory, the line buffer and the kernel. */
	places->rgb_memory[0] = BCM2712_UPM_OVERLAY0;
	places->rgb_memory[1] = BCM2712_UPM_OVERLAY1;
	places->line_buffer = 0;
	places->filter = filter_list(display);
	hvs6 = (const struct bcm2712_display *)(const void *)display;
	places->layout = hvs6_version_words(hvs6->version);
}

/* Tells whether a shown overlay of a state lies below the primary. */
static bool
below_shown(
	const struct bcm2711_flip_overlay *overlays)
{
	uint32_t index;

	/* Looks for a shown overlay stacked below. */
	for (index = 0; index < BCM2711_FLIP_OVERLAYS; index++) {
		/* Only a shown one counts. */
		if (overlays[index].shown && overlays[index].below)
			return true;
	}

	/* Succeeded: none lies below. */
	return false;
}

/*
 * Logs the words of the first NV12 picture's plane a commit recorded, and
 * where the picture lies, so the hardware's reading of it can be checked
 * against the encoding; thread context, no lock held.
 */
static void
log_picture_list(
	struct bcm2711_display *display,
	const struct bcm2711_flip_overlay *overlays)
{
	struct hvs6_plane_places places;
	struct hvs6_overlay view;
	uint32_t words[HVS6_OVERLAY_MAX_WORDS];
	uint32_t count;
	uint32_t index;

	/* The first overlay's plane as the lists encode it. */
	plane_places(display, &places);
	overlay_view(&overlays[0], &view);
	count = hvs6_overlay_words(&view, 0, &places, words);

	/* The picture, then its words, four to a line. */
	kern_logf_debug(KERN_LOG_CLASS_VIDEOCORE,
			"hvs6: nv12 plane %ux%u pitch %u cbcr +%u colour %u full %u below %u at %u,%u size %ux%u words %u\n",
			view.src_width, view.src_height, view.pitch, view.chroma_offset, view.colour,
			view.full_range ? 1U : 0U, view.below ? 1U : 0U, view.dst_x, view.dst_y,
			view.dst_width, view.dst_height, count);
	for (index = 0; index < count; index += 4U) {
		/* Four words, or the last ones. */
		kern_logf_debug(KERN_LOG_CLASS_VIDEOCORE,
				"hvs6: nv12 word %2u: %08x %08x %08x %08x\n", index,
				words[index],
				index + 1U < count ? words[index + 1U] : 0U,
				index + 2U < count ? words[index + 2U] : 0U,
				index + 3U < count ? words[index + 3U] : 0U);
	}
}

/* Tells whether an overlay is shown at another size than its source. */
static bool
overlay_scaled(
	const struct bcm2711_flip_overlay *overlay)
{
	/* A different width or height. */
	if (overlay->src_width != overlay->dst_width)
		return true;
	if (overlay->src_height != overlay->dst_height)
		return true;

	/* Succeeded: unscaled. */
	return false;
}
