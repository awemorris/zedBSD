/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the resident output's ungated presentation
 * (display/display.c's operations, display/present.c's lease, wait and
 * adoption): the table declares the ungated presentation with its
 * adoption wait; a claim changes the cursor's copy of the lease under the
 * lease mutex, and the cursor takes the new lease and refuses the old one;
 * the output's count does not go back at a claim; the adoption follows
 * the armed flip's live surface at the vblank, the waits' latches and the
 * records, and a flip of an ended lease that latches after the next claim
 * adopts no number of the new lease; the wait answers from the adoption
 * (EAGAIN for a zero timeout, ETIMEDOUT, a latch, a stuck flip); the
 * adoption wait answers at once; a firmware HDMI output left in another
 * mode goes back to the firmware's mode when no lease holds it, and a mode
 * that did not light goes back to the one before it, failing the lease.
 * Nothing here presents a frame (the
 * worker is not modelled): the presentations' records are made with the
 * calls present.c makes.
 *
 *   sh plan/ws411/tests/s02/run-lease-host-test.sh
 */

#include "host-test.h"

#include "../../display/internal.h"
#include "../../display/display.h"
#include "../../display/present.h"
#include "../../i915.h"
#include "../../session.h"

#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-display.h>
#include <kern/pmem.h>
#include <uapi/errno.h>
#include <uapi/gpu.h>
#include <uapi/gpu-display.h>

#include <stdint.h>
#include <string.h>

/* The resident output's identity without the hotplug path (display.c). */
#define I915_HL_DISPLAY_ID		1U
#define I915_HL_GENERATION		1U

/* Two surfaces a flip may arm, and another plane's flag bits in a live surface. */
#define I915_HL_SURF_A			0x00a00000U
#define I915_HL_SURF_B			0x00b40000U
#define I915_HL_LIVE_BITS		0x00000005U

/* The device, its display, the two sessions and the bound operations. */
static struct i915_device i915_hl_device;
static struct i915_display i915_hl_display;
static struct i915_session i915_hl_session[2];
static struct drv_gpu_ops i915_hl_ops;

/* What the mutex hook saw: the cursor mutex taken, and the lease mutex held each time. */
static unsigned i915_hl_cursor_taken;
static unsigned i915_hl_cursor_under_lease;

/* The live surface the register model answers, and how many times it was read. */
static uint32_t i915_hl_live;
static unsigned i915_hl_reads;

static void i915_hl_setup(void);
static void i915_hl_test_table(void);
static void i915_hl_test_claim(void);
static void i915_hl_test_adoption(void);
static void i915_hl_test_wait(void);
static void i915_hl_test_vblank(void);
static void i915_hl_test_mode_back(void);
static void i915_hl_hdmi_output(struct i915_display_output *output, uint16_t width, uint16_t height, int clock_khz, uint16_t htotal, uint16_t vtotal);
static uint64_t i915_hl_claim(unsigned session, int *error);
static int i915_hl_release(unsigned session, uint64_t lease);
static int i915_hl_cursor(unsigned session, uint64_t lease);
static int i915_hl_wait(unsigned session, uint64_t lease, uint64_t sequence, uint64_t timeout_ns, uint64_t *completed);
static void i915_hl_present(uint64_t armed_surf);
static void i915_hl_mutex_hook(struct mutex *mutex);
static uint32_t i915_hl_read(void *context, uint32_t offset);

/* Runs the families in order. */
int
main(void)
{
	int status;

	/* The device with a lit resident output on pipe A. */
	i915_hl_setup();

	/* The families. */
	i915_hl_test_table();
	i915_hl_test_claim();
	i915_hl_test_adoption();
	i915_hl_test_wait();
	i915_hl_test_vblank();
	i915_hl_test_mode_back();

	/* Reports the tally. */
	status = i915_host_report("host_xd_lease_test");
	if (status != 0)
		return status;

	/* Succeeded: every check passed. */
	return 0;
}

/* Makes the device and its display and binds the display's operations. */
static void
i915_hl_setup(void)
{
	struct i915_xd_io_hooks hooks;

	/* The device and the display know each other; the display has a panel. */
	i915_hl_device.display = &i915_hl_display;
	i915_hl_display.device = &i915_hl_device;
	i915_hl_display.rctx.lcd = &i915_hl_display.rlcd;

	/* The display's registers read the model's live surface. */
	memset(&hooks, 0, sizeof(hooks));
	hooks.read = i915_hl_read;
	drv_i915_xd_io_set_hooks(&i915_hl_display.xd.io, &hooks);

	/* The operations the node offers. */
	drv_i915_display_bind_ops(&i915_hl_device, &i915_hl_ops);
}

/* L1-L3: the table declares the ungated presentation and its adoption wait, the commit and the overlay. */
static void
i915_hl_test_table(void)
{
	const struct drv_gpu_display_ops *ops;

	ops = i915_hl_ops.display;
	i915_host_check(ops != NULL, "L1: the resident node binds display operations");
	if (ops == NULL)
		return;
	i915_host_check((ops->flags & DRV_GPU_DISPLAY_UNGATED) != 0U && ops->adoption_wait != NULL,
	    "L2: presentation is ungated, with its adoption wait (the core's rule: both or neither)");
	i915_host_check(ops->commit != NULL && ops->overlay_info != NULL && (ops->flags & DRV_GPU_DISPLAY_PLANE_BELOW) != 0U &&
	    ops->cursor_set != NULL,
	    "L3: the commit and the overlay's limits, a picture below the primary; the cursor's three operations are there");
}

/*
 * L4-L10: a claim moves the cursor's copy of the lease under the lease
 * mutex; the new lease's cursor is taken, the old one's refused; the
 * output's count goes on across leases.
 */
static void
i915_hl_test_claim(void)
{
	struct i915_resident_display *rd;
	uint64_t first;
	uint64_t second;
	int error;

	rd = &i915_hl_display.rd;

	/* The first claim, watched by the mutex hook. */
	i915_host_mutex_hook = i915_hl_mutex_hook;
	first = i915_hl_claim(0U, &error);
	i915_host_mutex_hook = NULL;
	i915_host_check(error == 0 && first != 0U, "L4: the first claim gives a lease");
	i915_host_check(i915_hl_cursor_taken != 0U && i915_hl_cursor_under_lease == i915_hl_cursor_taken,
	    "L5: the claim changes the cursor's copy of the lease under the lease mutex");

	/* The holder's cursor is checked (no image yet: EINVAL, past the lease check); the other session's is refused. */
	i915_host_check(i915_hl_cursor(0U, first) == EINVAL, "L6: the holder's cursor passes the lease check at once");
	i915_host_check(i915_hl_cursor(1U, first) == EBUSY, "L7: another session's cursor on the lease is refused");

	/* Three presentations on the first lease. */
	i915_hl_present(0U);
	i915_hl_present(0U);
	i915_hl_present(0U);
	i915_host_check(rd->sequence == 3U && rd->lease_frames == 3U, "L8: three presentations: the output's count and the lease's are 3");

	/* The release, then a second claim by the other session. */
	error = i915_hl_release(0U, first);
	i915_host_check(error == 0, "L9: the lease is released");
	second = i915_hl_claim(1U, &error);
	i915_host_check(error == 0 && second != first && rd->sequence == 3U && rd->lease_frames == 0U,
	    "L10: a new claim keeps the output's count (3) and starts the lease's (0)");
	i915_host_check(i915_hl_cursor(0U, first) == EBUSY && i915_hl_cursor(1U, second) == EINVAL,
	    "L11: after the claim the old lease's cursor is refused and the new one's passes");

	/* The second lease stays for the next families. */
}

/*
 * L12-L17: the adoption: a record without an armed flip adopts at once,
 * an armed one at its live surface or a wait's latch, never back, and a
 * flip of an ended lease adopts no number of the new lease.
 */
static void
i915_hl_test_adoption(void)
{
	struct i915_resident_display *rd;
	int moved;

	rd = &i915_hl_display.rd;

	/* The first lease's three records adopted at once (no armed flip). */
	i915_host_check(drv_i915_present_adopt_read(rd) == 3U && !drv_i915_present_adopt_pending(rd),
	    "L12: records without an armed flip are adopted at once");

	/* A record with an armed flip waits for its surface. */
	drv_i915_present_adopt_note(rd, 4U, 1, I915_HL_SURF_A);
	i915_host_check(drv_i915_present_adopt_read(rd) == 3U && drv_i915_present_adopt_pending(rd),
	    "L13: an armed record is not adopted before its latch");
	moved = drv_i915_present_adopt_live(rd, I915_HL_SURF_B);
	i915_host_check(!moved && drv_i915_present_adopt_read(rd) == 3U, "L14: another live surface adopts nothing");
	moved = drv_i915_present_adopt_live(rd, I915_HL_SURF_A | I915_HL_LIVE_BITS);
	i915_host_check(moved && drv_i915_present_adopt_read(rd) == 4U, "L15: the armed surface live adopts the armed number");

	/*
	 * An armed flip of a lease that ends latches after the next claim's
	 * first record is armed: the old surface adopts nothing past the
	 * old number (the count went on, so the new number is higher).
	 */
	drv_i915_present_adopt_note(rd, 5U, 1, I915_HL_SURF_B);
	drv_i915_present_adopt_note(rd, 6U, 1, I915_HL_SURF_A);
	moved = drv_i915_present_adopt_live(rd, I915_HL_SURF_B);
	i915_host_check(!moved && drv_i915_present_adopt_read(rd) == 4U,
	    "L16: an older flip's surface does not adopt the newer armed number");
	drv_i915_present_adopt_latched(rd);
	i915_host_check(drv_i915_present_adopt_read(rd) == 6U, "L17: a wait's latch adopts the armed number");
	drv_i915_present_adopt_note(rd, 7U, 0, 0U);
	drv_i915_present_adopt_latched(rd);
	i915_host_check(drv_i915_present_adopt_read(rd) == 7U, "L18: a later latch never moves the adoption back");

	/* The count for the next families: the output gave 7 numbers, the second lease none yet. */
	rd->sequence = 7U;
}

/*
 * L19-L27: the wait: an adopted number at once, a zero timeout EAGAIN, a
 * short timeout ETIMEDOUT, a long one the latch, a stuck flip EIO; the
 * lease's checks; and the adoption wait.
 */
static void
i915_hl_test_wait(void)
{
	struct i915_resident_display *rd;
	struct i915_xd_picture *pic;
	const struct drv_gpu_display_ops *ops;
	uint64_t completed;
	uint64_t sequence;
	uint64_t adopted;
	uint64_t lease;
	int error;

	rd = &i915_hl_display.rd;
	ops = i915_hl_ops.display;
	lease = rd->lease;
	pic = &i915_hl_display.xd.pictures.screen[I915_XD_PICTURE_RESIDENT];

	/* Before the lease's first presentation. */
	error = i915_hl_wait(1U, lease, 7U, 0U, &completed);
	i915_host_check(error == EAGAIN, "L19: a wait before the lease's first presentation is EAGAIN");

	/* The lease's first presentation, armed and not latched. */
	i915_hl_present(I915_HL_SURF_B);
	i915_host_check(rd->sequence == 8U && rd->lease_frames == 1U, "L20: the lease's first presentation is the output's number 8");

	/* An adopted number at once; the armed one not with a zero timeout; one never given; another lease. */
	error = i915_hl_wait(1U, lease, 7U, 0U, &completed);
	i915_host_check(error == 0 && completed == 7U, "L21: an adopted number is answered at once (completed 7)");
	error = i915_hl_wait(1U, lease, 8U, 0U, &completed);
	i915_host_check(error == EAGAIN, "L22: an armed number with a zero timeout is EAGAIN, without a register read");
	error = i915_hl_wait(1U, lease, 9U, 0U, &completed);
	i915_host_check(error == EINVAL, "L23: a number the output never gave is EINVAL");
	error = i915_hl_wait(0U, lease, 7U, 0U, &completed);
	i915_host_check(error == EINVAL, "L24: another session's wait on the lease is EINVAL");

	/* A short timeout runs out (no vblank adopts it); a long one waits for the latch. */
	error = i915_hl_wait(1U, lease, 8U, 3000000U, &completed);
	i915_host_check(error == ETIMEDOUT, "L25: a 3 ms timeout without the latch is ETIMEDOUT");
	pic->flip.stuck = 1;
	error = i915_hl_wait(1U, lease, 8U, 500000000U, &completed);
	i915_host_check(error == EIO && drv_i915_present_adopt_read(rd) == 7U, "L26: a stuck flip is EIO and adopts nothing");
	pic->flip.stuck = 0;
	error = i915_hl_wait(1U, lease, 8U, 500000000U, &completed);
	i915_host_check(error == 0 && completed == 8U, "L27: a long timeout's latch adopts the number (completed 8)");

	/* The adoption wait answers at once with the number kept and the adoption. */
	sequence = 8U;
	adopted = 0U;
	error = ops->adoption_wait(&i915_hl_device, &i915_hl_session[1], lease, &sequence, &adopted);
	i915_host_check(error == 0 && sequence == 8U && adopted == 8U, "L28: the adoption wait answers at once (8, adopted 8)");
	error = ops->adoption_wait(&i915_hl_device, &i915_hl_session[0], lease, &sequence, &adopted);
	i915_host_check(error == EBUSY, "L29: the adoption wait on a lease not the session's is EBUSY");
	error = ops->adoption_wait(&i915_hl_device, &i915_hl_session[1], lease, &sequence, NULL);
	i915_host_check(error == 0, "L30: the adoption wait without an adopted output (a present's)");
}

/*
 * L31-L34: the vblank: nothing is read without an armed number, nor on
 * another pipe; on the resident pipe the armed surface live adopts it.
 */
static void
i915_hl_test_vblank(void)
{
	struct i915_resident_display *rd;
	struct i915_xd_picture *pic;

	rd = &i915_hl_display.rd;
	pic = &i915_hl_display.xd.pictures.screen[I915_XD_PICTURE_RESIDENT];
	pic->config.pipe = 0U;
	i915_hl_display.resident_up = 1;

	/* Nothing armed past the adoption. */
	i915_hl_reads = 0U;
	drv_i915_present_vblank(&i915_hl_display, 0U);
	i915_host_check(i915_hl_reads == 0U, "L31: a vblank with nothing armed reads no register");

	/* An armed number: another pipe's vblank reads nothing. */
	drv_i915_present_adopt_note(rd, 9U, 1, I915_HL_SURF_A);
	drv_i915_present_vblank(&i915_hl_display, 1U);
	i915_host_check(i915_hl_reads == 0U && drv_i915_present_adopt_read(rd) == 8U, "L32: another pipe's vblank reads nothing");

	/* The resident pipe's vblank before the latch, then at it. */
	i915_hl_live = I915_HL_SURF_B;
	drv_i915_present_vblank(&i915_hl_display, 0U);
	i915_host_check(i915_hl_reads == 1U && drv_i915_present_adopt_read(rd) == 8U, "L33: the vblank before the latch adopts nothing");
	i915_hl_live = I915_HL_SURF_A;
	drv_i915_present_vblank(&i915_hl_display, 0U);
	i915_host_check(i915_hl_reads == 2U && drv_i915_present_adopt_read(rd) == 9U, "L34: the vblank that latched adopts the armed number");

	/* The panel down again. */
	i915_hl_display.resident_up = 0;
}

/* Makes an HDMI output of a mode on connector 1. */
static void
i915_hl_hdmi_output(
	struct i915_display_output *output,
	uint16_t width,
	uint16_t height,
	int clock_khz,
	uint16_t htotal,
	uint16_t vtotal)
{
	/* An HDMI output on a connector, in the mode's size, clock and totals. */
	memset(output, 0, sizeof(*output));
	output->kind = I915_OUTPUT_KIND_HDMI;
	output->has_connector = 1;
	output->connector = 1U;
	output->mode.hdisplay = width;
	output->mode.vdisplay = height;
	output->mode.clock_khz = clock_khz;
	output->mode.htotal = htotal;
	output->mode.vtotal = vtotal;
}

/* M1-M5: a changed mode goes back, to the firmware's without a lease, or to the one before it. */
static void
i915_hl_test_mode_back(void)
{
	struct i915_display_output before;
	uint64_t lease;
	unsigned session;
	int error;

	/* The lease an earlier family left held ends. */
	for (session = 0U; session < 2U; session++) {
		if (i915_hl_display.rd.owner == &i915_hl_session[session])
			(void)i915_hl_release(session, i915_hl_display.rd.lease);
	}

	/* The firmware's HDMI output at 4K60, shown now at 1080p60, no lease held: 4K comes back. */
	i915_hl_hdmi_output(&i915_hl_display.gop_output, 3840U, 2160U, 594000, 4400U, 2250U);
	i915_hl_hdmi_output(&i915_hl_display.output, 1920U, 1080U, 148500, 2200U, 1125U);
	drv_i915_display_output_back(&i915_hl_device);
	i915_host_check(i915_hl_display.output.mode.hdisplay == 3840U, "M1: without a lease the firmware's mode comes back");

	/* A lease held keeps the changed mode. */
	lease = i915_hl_claim(0U, &error);
	i915_host_check(error == 0, "M2: the lease is claimed");
	i915_hl_hdmi_output(&i915_hl_display.output, 1920U, 1080U, 148500, 2200U, 1125U);
	drv_i915_display_output_back(&i915_hl_device);
	i915_host_check(i915_hl_display.output.mode.hdisplay == 1920U, "M2: a held lease keeps its mode");
	(void)i915_hl_release(0U, lease);

	/* The panel's output is left alone. */
	memset(&i915_hl_display.gop_output, 0, sizeof(i915_hl_display.gop_output));
	memset(&i915_hl_display.output, 0, sizeof(i915_hl_display.output));
	i915_hl_display.output.mode.hdisplay = 1920U;
	drv_i915_display_output_back(&i915_hl_device);
	i915_host_check(i915_hl_display.output.mode.hdisplay == 1920U, "M3: the panel is not changed back");

	/* A mode that did not light goes back to the one before it, and the lease fails. */
	i915_hl_hdmi_output(&before, 1920U, 1080U, 148500, 2200U, 1125U);
	i915_hl_hdmi_output(&i915_hl_display.output, 3840U, 2160U, 594000, 4400U, 2250U);
	i915_hl_display.retime_from = before;
	i915_hl_display.retimed = 1;
	drv_i915_display_output_retime_back(&i915_hl_device);
	i915_host_check(i915_hl_display.output.mode.hdisplay == 1920U && i915_hl_display.retimed == 0 &&
	    i915_hl_display.window.lease_failed == 1, "M4: the mode before comes back and the lease fails");

	/* The next claim's lease lights an output again. */
	lease = i915_hl_claim(0U, &error);
	i915_host_check(error == 0 && i915_hl_display.window.lease_failed == 0 && i915_hl_display.retimed == 0,
	    "M5: the next claim clears the failure");
	(void)i915_hl_release(0U, lease);
}

/* Claims the resident output for a session; returns the lease (0 on failure, with the error). */
static uint64_t
i915_hl_claim(
	unsigned session,
	int *error)
{
	struct gpu_display_claim claim;

	memset(&claim, 0, sizeof(claim));
	claim.version = GPU_ABI_VERSION;
	claim.size = sizeof(claim);
	claim.display_id = I915_HL_DISPLAY_ID;
	claim.generation = I915_HL_GENERATION;
	*error = i915_hl_ops.display->claim(&i915_hl_device, &i915_hl_session[session], &claim);
	if (*error != 0)
		return 0U;
	return claim.lease;
}

/* Releases a session's lease. */
static int
i915_hl_release(
	unsigned session,
	uint64_t lease)
{
	struct gpu_display_release release;

	memset(&release, 0, sizeof(release));
	release.version = GPU_ABI_VERSION;
	release.size = sizeof(release);
	release.lease = lease;
	return i915_hl_ops.display->release(&i915_hl_device, &i915_hl_session[session], &release);
}

/* Moves a session's cursor on a lease (EBUSY: not its lease; EINVAL: no image yet). */
static int
i915_hl_cursor(
	unsigned session,
	uint64_t lease)
{
	struct gpu_display_cursor_move move;

	memset(&move, 0, sizeof(move));
	move.version = GPU_ABI_VERSION;
	move.size = sizeof(move);
	move.lease = lease;
	move.generation = I915_HL_GENERATION;
	return i915_hl_ops.display->cursor_move(&i915_hl_device, &i915_hl_session[session], &move);
}

/* Waits on a lease for a number with a timeout. */
static int
i915_hl_wait(
	unsigned session,
	uint64_t lease,
	uint64_t sequence,
	uint64_t timeout_ns,
	uint64_t *completed)
{
	struct gpu_display_wait wait;
	int error;

	memset(&wait, 0, sizeof(wait));
	wait.version = GPU_ABI_VERSION;
	wait.size = sizeof(wait);
	wait.lease = lease;
	wait.sequence = sequence;
	wait.timeout_ns = timeout_ns;
	error = i915_hl_ops.display->wait(&i915_hl_device, &i915_hl_session[session], &wait);
	*completed = wait.completed_sequence;
	return error;
}

/*
 * Records a completed presentation as present.c does after the worker
 * showed it: the output's and the lease's counts, and the adoption (armed
 * with the surface when one is given).
 */
static void
i915_hl_present(
	uint64_t armed_surf)
{
	struct i915_resident_display *rd;

	rd = &i915_hl_display.rd;
	rd->active = 0;
	rd->sequence++;
	rd->lease_frames++;
	drv_i915_present_adopt_note(rd, rd->sequence, armed_surf != 0U, (uint32_t)armed_surf);
}

/* Counts each take of the cursor's mutex, and those with the lease mutex held. */
static void
i915_hl_mutex_hook(
	struct mutex *mutex)
{
	if (mutex != &i915_hl_display.cursor.mutex)
		return;

	i915_hl_cursor_taken++;
	if (i915_hl_display.rd.mutex.locked != 0U)
		i915_hl_cursor_under_lease++;
}

/* The register model: the plane's live surface, counted. */
static uint32_t
i915_hl_read(
	void *context,
	uint32_t offset)
{
	(void)context;
	(void)offset;
	i915_hl_reads++;
	return i915_hl_live;
}

/*
 * Stand-ins the binding of the operations links but this test never
 * reaches: the boot framebuffer's memory (a node without a panel) and the
 * core's event publication (the hotplug path).
 */
int
kern_pmem_alloc_limited(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	struct kern_pmem *run)
{
	(void)size;
	(void)alignment;
	(void)max_address;
	(void)boundary;
	(void)run;
	i915_host_check(0, "the boot framebuffer is not allocated in this test");
	return ENOMEM;
}

int
kern_pmem_free(
	struct kern_pmem *run)
{
	(void)run;
	return 0;
}

void
drv_gpu_display_changed(
	struct drv_gpu_device *device,
	uint64_t sequence)
{
	(void)device;
	(void)sequence;
}
