/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the resident output's zero-copy flips (display/
 * present.c, present-direct.h) on a model of the GGTT's display window
 * and of the share references: the check that decides whether a
 * presented frame is scanned out directly or copied (every reason), the
 * description of a frame and the reasons it is copied without a look, the
 * frames bound into the window (a frame bound once, the eviction of the
 * one used longest ago that the plane does not show, a window without
 * room, a frame shown already), the references the bound frames hold and
 * give back, the waits a presentation owes, the log of the way and of the
 * byte order, the timing lines, and the window's end, which copies the
 * frame on the plane into the first panel buffer before the frames go
 * back.  The plane's own flips to a frame (the pitch and the byte order
 * on the register model) are host-xd-picture-test.c's.
 *
 *   sh plan/bugs/BUG-574/run-xd-direct-host-test.sh
 */

#include "host-test.h"

#include "../../display/internal.h"
#include "../../display/present.h"
#include "../../display/present-direct.h"
#include "../../i915.h"
#include "../../ggtt.h"
#include "../../memory.h"

#include <uapi/errno.h>
#include <uapi/gpu.h>
#include <uapi/gpu-display.h>

#include <stdint.h>
#include <string.h>

/* The 5330's panel: 1920x1080 at 7680 bytes a row. */
#define I915_HD_WIDTH			1920U
#define I915_HD_HEIGHT			1080U
#define I915_HD_STRIDE			7680U

/* A frame of the panel's extent fills 2025 pages exactly. */
#define I915_HD_FRAME_PAGES		2025U

/* A wider frame: 2560x1440 at 10240 bytes a row. */
#define I915_HD_WIDE_WIDTH		2560U
#define I915_HD_WIDE_HEIGHT		1440U
#define I915_HD_WIDE_STRIDE		10240U

/* The highest address the GPU reaches on every supported platform (39 bits). */
#define I915_HD_MAX_ADDRESS		((((uint64_t)1) << 39) - 1U)

/* How many session objects the test presents. */
#define I915_HD_OBJECTS			6U

/* The first GGTT page the model binds at, and how far apart its bindings are. */
#define I915_HD_GGTT_FIRST		0x10000U
#define I915_HD_GGTT_STEP		0x1000U

/* The 5330's plane control (enabled, XRGB8888, one arbiter slot) and its R, G, B, X order bit. */
#define I915_HD_CTL			0x94000000U
#define I915_HD_CTL_RGBX		0x00100000U

/*
 * The model of the GGTT's display window: the bindings made and given
 * back, the arguments of the last binding, the page the next one gets,
 * and the failures asked for (fail_once: the next binding finds no room;
 * fail_always: none does).
 */
struct i915_hd_ggtt {
	unsigned binds;
	unsigned unbinds;
	unsigned bound;
	unsigned next_page;
	uint64_t last_phys;
	unsigned last_pages;
	unsigned last_align;
	unsigned last_guard;
	int fail_once;
	int fail_always;
	unsigned flushes;
};

/* The model of the display window, reset by each family. */
static struct i915_hd_ggtt i915_hd_ggtt;

/* The device and the display under test, and the session objects it presents. */
static struct i915_device i915_hd_device;
static struct i915_display i915_hd_display;
static struct i915_gem_object i915_hd_object[I915_HD_OBJECTS];

/* The pixels of the wide frame the window's end copies, and the first panel buffer's. */
static uint32_t i915_hd_wide_pixels[I915_HD_WIDE_STRIDE / 4U * I915_HD_WIDE_HEIGHT];
static uint32_t i915_hd_panel_pixels[I915_HD_STRIDE / 4U * I915_HD_HEIGHT];

static void i915_hd_test_check(void);
static void i915_hd_test_describe(void);
static void i915_hd_test_slots(void);
static void i915_hd_test_waits(void);
static void i915_hd_test_log(void);
static void i915_hd_test_end(void);
static void i915_hd_frame(struct i915_present_direct_frame *frame);
static void i915_hd_refused(const struct i915_present_direct_frame *frame, const char *reason, const char *what);
static void i915_hd_setup(void);
static void i915_hd_request(struct i915_present_direct_request *request, unsigned object);
static struct i915_present_direct_slot *i915_hd_slot_of(unsigned object);

/*
 * Runs the families in order: the check, the description, the bound
 * frames, the waits, the log, and the window's end.
 */
int
main(void)
{
	int status;

	/* The families. */
	i915_hd_test_check();
	i915_hd_test_describe();
	i915_hd_test_slots();
	i915_hd_test_waits();
	i915_hd_test_log();
	i915_hd_test_end();

	/* Reports the tally. */
	status = i915_host_report("xd_direct_host_test");
	if (status != 0)
		return status;

	/* Succeeded: every check passed. */
	return 0;
}

/*
 * Models drv_i915_gt_display_bind_run(): records the binding and gives it
 * the next page, or reports a window without room when asked to.
 */
int
drv_i915_gt_display_bind_run(
	struct i915_gt_mem *gm,
	uint64_t phys,
	unsigned pages,
	unsigned align_pages,
	unsigned guard_pages,
	unsigned *ggtt_page_out)
{
	UNUSED_PARAMETER(gm);

	/* The arguments, for the checks. */
	i915_hd_ggtt.last_phys = phys;
	i915_hd_ggtt.last_pages = pages;
	i915_hd_ggtt.last_align = align_pages;
	i915_hd_ggtt.last_guard = guard_pages;

	/* A window without room, once or always. */
	if (i915_hd_ggtt.fail_always)
		return ENOSPC;
	if (i915_hd_ggtt.fail_once) {
		i915_hd_ggtt.fail_once = 0;
		return ENOSPC;
	}

	/* Succeeded: the binding at the next page. */
	*ggtt_page_out = i915_hd_ggtt.next_page;
	i915_hd_ggtt.next_page += I915_HD_GGTT_STEP;
	i915_hd_ggtt.binds++;
	i915_hd_ggtt.bound++;
	return 0;
}

/* Models drv_i915_gt_display_unbind_run(): counts the binding given back. */
void
drv_i915_gt_display_unbind_run(
	struct i915_gt_mem *gm,
	unsigned ggtt_page,
	unsigned pages,
	unsigned guard_pages)
{
	UNUSED_PARAMETER(gm);
	UNUSED_PARAMETER(ggtt_page);
	UNUSED_PARAMETER(pages);
	UNUSED_PARAMETER(guard_pages);

	/* Succeeded: one binding fewer. */
	i915_hd_ggtt.unbinds++;
	i915_hd_ggtt.bound--;
}

/* Models drv_i915_gem_share_put(): one reference fewer. */
void
drv_i915_gem_share_put(
	struct i915_gem_registry *registry,
	struct i915_gem_object *object)
{
	UNUSED_PARAMETER(registry);

	/* Succeeded: the reference goes. */
	if (object->share_refs != 0U)
		object->share_refs--;
}

/* Models drv_i915_gt_clflush(): counts the flushes. */
void
drv_i915_gt_clflush(
	const volatile void *address,
	size_t bytes)
{
	UNUSED_PARAMETER(address);
	UNUSED_PARAMETER(bytes);

	/* Succeeded: one flush more. */
	i915_hd_ggtt.flushes++;
}

/* The check: the panel's frame in either order, a wider one, and every reason a frame is copied. */
static void
i915_hd_test_check(void)
{
	struct i915_present_direct_frame frame;
	const char *reason;
	unsigned first_page;
	unsigned pages;
	int rgbx;

	/* The panel's own B, G, R, A frame: all 2025 pages, the driver's order. */
	i915_hd_frame(&frame);
	reason = drv_i915_present_direct_check(&frame, I915_HD_WIDTH, I915_HD_HEIGHT, &first_page, &pages, &rgbx);
	i915_host_check(reason == NULL && first_page == 0U && pages == I915_HD_FRAME_PAGES && rgbx == 0,
			"C1: the panel's B, G, R, A frame is scanned out directly, 2025 pages from the first");

	/* The R, G, B, A frame the compositor chooses: the other order. */
	frame.format = GPU_PIXEL_RGBA8888;
	reason = drv_i915_present_direct_check(&frame, I915_HD_WIDTH, I915_HD_HEIGHT, &first_page, &pages, &rgbx);
	i915_host_check(reason == NULL && rgbx == 1, "C2: an R, G, B, A frame is scanned out directly in the R, G, B, X order");

	/* A wider frame at a page's offset: the plane reads its top-left part. */
	i915_hd_frame(&frame);
	frame.width = I915_HD_WIDE_WIDTH;
	frame.height = I915_HD_WIDE_HEIGHT;
	frame.stride = I915_HD_WIDE_STRIDE;
	frame.offset = 3U * I915_PRESENT_DIRECT_PAGE_BYTES;
	frame.bytes = (uint64_t)I915_HD_WIDE_STRIDE * I915_HD_WIDE_HEIGHT + frame.offset;
	reason = drv_i915_present_direct_check(&frame, I915_HD_WIDTH, I915_HD_HEIGHT, &first_page, &pages, &rgbx);
	i915_host_check(reason == NULL && first_page == 3U && pages == (10240U * 1079U + 7680U + 4095U) / 4096U,
			"C3: a wider frame is read from its top-left, from its page on");

	/* The stride limit itself is taken. */
	i915_hd_frame(&frame);
	frame.stride = I915_PRESENT_DIRECT_MAX_STRIDE;
	frame.bytes = (uint64_t)frame.stride * I915_HD_HEIGHT;
	reason = drv_i915_present_direct_check(&frame, I915_HD_WIDTH, I915_HD_HEIGHT, &first_page, &pages, &rgbx);
	i915_host_check(reason == NULL, "C4: a row of 32 KiB is taken");

	/* Ordinary storage. */
	i915_hd_frame(&frame);
	frame.shared = 0;
	i915_hd_refused(&frame, "not-shared", "C5: ordinary storage is copied (not-shared)");

	/* Another format. */
	i915_hd_frame(&frame);
	frame.format = 0x34325258U;
	i915_hd_refused(&frame, "format", "C6: another format is copied (format)");

	/* A frame smaller than the plane, each way. */
	i915_hd_frame(&frame);
	frame.width = 1280U;
	frame.stride = 5120U;
	i915_hd_refused(&frame, "extent", "C7: a narrower frame is copied (extent)");
	i915_hd_frame(&frame);
	frame.height = 720U;
	i915_hd_refused(&frame, "extent", "C8: a shorter frame is copied (extent)");

	/* Rows the plane cannot step. */
	i915_hd_frame(&frame);
	frame.stride = 7616U;
	i915_hd_refused(&frame, "stride-short", "C9: a row shorter than the frame is copied (stride-short)");
	i915_hd_frame(&frame);
	frame.stride = 7700U;
	frame.bytes = (uint64_t)frame.stride * I915_HD_HEIGHT;
	i915_hd_refused(&frame, "stride-align", "C10: a row not of 64-byte units is copied (stride-align)");
	i915_hd_frame(&frame);
	frame.stride = I915_PRESENT_DIRECT_MAX_STRIDE + 64U;
	frame.bytes = (uint64_t)frame.stride * I915_HD_HEIGHT;
	i915_hd_refused(&frame, "stride-max", "C11: a row past 32 KiB is copied (stride-max)");

	/* A start off a page. */
	i915_hd_frame(&frame);
	frame.offset = 64U;
	frame.bytes += 64U;
	i915_hd_refused(&frame, "offset", "C12: a frame off a page of its storage is copied (offset)");
	i915_hd_frame(&frame);
	frame.physical += 0x800U;
	i915_hd_refused(&frame, "address", "C13: storage off a page is copied (address)");

	/* Bytes past the storage. */
	i915_hd_frame(&frame);
	frame.bytes -= 1U;
	i915_hd_refused(&frame, "bounds", "C14: a frame that runs past its storage is copied (bounds)");
	i915_hd_frame(&frame);
	frame.offset = frame.bytes + I915_PRESENT_DIRECT_PAGE_BYTES;
	i915_hd_refused(&frame, "bounds", "C15: an offset past the storage is copied (bounds)");

	/* An address the display does not reach. */
	i915_hd_frame(&frame);
	frame.max_address = frame.physical + (uint64_t)I915_HD_STRIDE * I915_HD_HEIGHT - 2U;
	i915_hd_refused(&frame, "address", "C16: a frame past the display's reach is copied (address)");

	/* A plane without an extent. */
	i915_hd_frame(&frame);
	reason = drv_i915_present_direct_check(&frame, 0U, I915_HD_HEIGHT, &first_page, &pages, &rgbx);
	i915_host_check(reason != NULL && strcmp(reason, "extent") == 0 && pages == 0U, "C17: a plane without an extent reads nothing (extent)");
}

/* The description: the storage behind an alias, the shared mark, and the reasons that need no look. */
static void
i915_hd_test_describe(void)
{
	struct i915_present_direct_request request;
	struct gpu_display_present present;
	struct i915_gem_object alias;

	/* A fresh display and an alias of object 0. */
	i915_hd_setup();
	memset(&alias, 0, sizeof(alias));
	alias.alias_of = &i915_hd_object[0];
	alias.bytes = i915_hd_object[0].bytes;

	/* The panel's frame presented as a shared allocation. */
	memset(&present, 0, sizeof(present));
	present.width = I915_HD_WIDTH;
	present.height = I915_HD_HEIGHT;
	present.stride = I915_HD_STRIDE;
	present.format = GPU_PIXEL_RGBA8888;
	present.offset = 0U;
	present.flags = GPU_DISPLAY_PRESENT_FIFO | GPU_DISPLAY_PRESENT_BLOB;
	drv_i915_present_direct_describe(&i915_hd_display, &request, &alias, &present);
	i915_host_check(request.source == &i915_hd_object[0] && request.frame.physical == (uint64_t)i915_hd_object[0].run.paddr &&
			request.frame.bytes == i915_hd_object[0].bytes && request.frame.shared && request.reason == NULL &&
			request.frame.format == GPU_PIXEL_RGBA8888 && request.frame.max_address != 0U,
			"B1: an imported frame is described by the exported object's backing, shared, with no reason yet");

	/* A frame without the blob mark is not shared. */
	present.flags = GPU_DISPLAY_PRESENT_FIFO;
	drv_i915_present_direct_describe(&i915_hd_display, &request, &i915_hd_object[1], &present);
	i915_host_check(request.source == &i915_hd_object[1] && !request.frame.shared, "B2: a frame without the blob mark is not shared");

	/* A boot that gave zero-copy flips up copies every frame. */
	drv_i915_present_direct_disable(&i915_hd_display, "a zero-copy flip did not latch");
	drv_i915_present_direct_disable(&i915_hd_display, "a second reason");
	present.flags = GPU_DISPLAY_PRESENT_FIFO | GPU_DISPLAY_PRESENT_BLOB;
	drv_i915_present_direct_describe(&i915_hd_display, &request, &i915_hd_object[0], &present);
	i915_host_check(request.reason != NULL && strcmp(request.reason, "given-up") == 0 &&
			strcmp(i915_hd_display.direct.disabled, "a zero-copy flip did not latch") == 0,
			"B3: after a zero-copy flip did not latch every frame is copied (given-up), the first reason kept");
}

/*
 * The frames bound into the display window: a frame bound once and found
 * again, the four slots, the eviction of the one used longest ago that
 * the plane does not show, a window without room, a frame shown already,
 * and the end of a lease.
 */
static void
i915_hd_test_slots(void)
{
	struct i915_present_direct_request request;
	struct i915_present_direct_slot *slot;
	struct i915_present_direct_slot *shown;
	struct i915_xd_backend backend;
	unsigned index;
	unsigned binds;
	int error;

	/* A fresh display: the plane is not lit, so every flip is refused and the frame is copied. */
	i915_hd_setup();

	/* The first frame is bound: 2025 pages, aligned to 256 KiB, guarded by 168 pages, with a reference. */
	i915_hd_request(&request, 0U);
	error = drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	slot = i915_hd_slot_of(0U);
	i915_host_check(error == 0 && !request.shown && request.reason != NULL && strcmp(request.reason, "plane-refused") == 0,
			"S1: a plane that refuses the flip leaves the frame to the copy (plane-refused)");
	i915_host_check(slot != NULL && i915_hd_ggtt.binds == 1U && i915_hd_ggtt.last_pages == I915_HD_FRAME_PAGES &&
			i915_hd_ggtt.last_align == 64U && i915_hd_ggtt.last_guard == 168U &&
			i915_hd_ggtt.last_phys == (uint64_t)i915_hd_object[0].run.paddr &&
			i915_hd_object[0].share_refs == 1U,
			"S2: the frame is bound: its 2025 pages, aligned to 256 KiB, 168 guard pages, one share reference");
	i915_host_check(slot != NULL && slot->surf == I915_HD_GGTT_FIRST * 4096U && slot->stride == I915_HD_STRIDE && slot->rgbx == 0,
			"S3: the slot's surface is its GGTT address, with the frame's pitch and order");

	/* The same frame again is found bound: no second binding or reference. */
	i915_hd_request(&request, 0U);
	error = drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	i915_host_check(error == 0 && i915_hd_ggtt.binds == 1U && i915_hd_object[0].share_refs == 1U, "S4: a frame bound already is found again");

	/* The same pages read in the other order are another slot. */
	i915_hd_request(&request, 0U);
	request.frame.format = GPU_PIXEL_RGBA8888;
	error = drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	i915_host_check(error == 0 && i915_hd_ggtt.binds == 2U && i915_hd_object[0].share_refs == 2U, "S5: the same pages in the other order take another slot");

	/* A flip still armed: nothing is bound or given back. */
	i915_hd_request(&request, 1U);
	error = drv_i915_present_direct_show(&i915_hd_display, &request, 0);
	i915_host_check(error == 0 && strcmp(request.reason, "flip-pending") == 0 && i915_hd_ggtt.binds == 2U && i915_hd_object[1].share_refs == 0U,
			"S6: with a flip still armed the frame is copied (flip-pending), nothing bound");

	/* A frame the check refuses: nothing bound. */
	i915_hd_request(&request, 1U);
	request.frame.height = 720U;
	error = drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	i915_host_check(error == 0 && strcmp(request.reason, "extent") == 0 && i915_hd_ggtt.binds == 2U, "S7: a frame the check refuses is copied with its reason");

	/* The presenting thread's reason: no look at all. */
	i915_hd_request(&request, 1U);
	request.reason = "off";
	error = drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	i915_host_check(error == 0 && strcmp(request.reason, "off") == 0 && i915_hd_ggtt.binds == 2U, "S8: a frame with a reason is copied without a look");

	/* Objects 1 and 2 fill the four slots. */
	for (index = 1U; index < 3U; index++) {
		i915_hd_request(&request, index);
		(void)drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	}
	i915_host_check(i915_hd_ggtt.bound == 4U && i915_hd_object[1].share_refs == 1U && i915_hd_object[2].share_refs == 1U,
			"S9: four frames fill the four slots");

	/* The plane shows object 0's first slot, which was used longest ago; object 1's is the next oldest. */
	shown = i915_hd_slot_of(0U);
	i915_hd_display.direct.shown_surf = shown->surf;
	for (index = 0U; index < I915_PRESENT_DIRECT_SLOTS; index++)
		i915_hd_display.direct.slot[index].used = 10U + index;
	shown->used = 0U;
	slot = i915_hd_slot_of(1U);
	slot->used = 1U;

	/* A fifth frame takes object 1's place, never the shown one's. */
	i915_hd_request(&request, 3U);
	(void)drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	i915_host_check(i915_hd_object[1].share_refs == 0U && i915_hd_object[3].share_refs == 1U && i915_hd_object[0].share_refs == 2U &&
			i915_hd_ggtt.unbinds == 1U && i915_hd_ggtt.bound == 4U && i915_hd_slot_of(1U) == NULL,
			"S10: a fifth frame evicts the slot used longest ago that the plane does not show");

	/* The shown frame presented again: shown, without a flip. */
	i915_hd_request(&request, 0U);
	error = drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	i915_host_check(error == 0 && request.shown && request.reason == NULL && i915_hd_ggtt.binds == 5U,
			"S11: the frame the plane shows is shown again without a flip");

	/* A window without room is emptied of every frame not shown, and the binding tried again. */
	binds = i915_hd_ggtt.binds;
	i915_hd_ggtt.fail_once = 1;
	i915_hd_request(&request, 4U);
	(void)drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	i915_host_check(i915_hd_ggtt.binds == binds + 1U && i915_hd_object[4].share_refs == 1U && i915_hd_object[2].share_refs == 0U &&
			i915_hd_object[3].share_refs == 0U && i915_hd_object[0].share_refs == 1U && i915_hd_ggtt.bound == 2U,
			"S12: a window without room gives back every frame not shown and binds the frame on the second try");

	/* A window that never has room: the frame is copied (ggtt). */
	i915_hd_ggtt.fail_always = 1;
	i915_hd_request(&request, 5U);
	error = drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	i915_hd_ggtt.fail_always = 0;
	i915_host_check(error == 0 && !request.shown && strcmp(request.reason, "ggtt") == 0 && i915_hd_object[5].share_refs == 0U &&
			i915_hd_object[0].share_refs == 1U,
			"S13: a frame the window cannot hold is copied (ggtt), the shown frame kept");

	/* The end of a lease: only the frame the output holds stays bound, and the next frame logs its way. */
	i915_hd_display.direct.path_logged = 1;
	drv_i915_present_hold_released(&i915_hd_device);
	i915_host_check(i915_hd_ggtt.bound == 1U && i915_hd_object[0].share_refs == 1U && i915_hd_object[4].share_refs == 0U &&
			!i915_hd_display.direct.path_logged,
			"S14: a lease's end gives back every frame but the held picture's");

	/* Objects 1 and 2 bound again; a flip still armed has left object 1's frame. */
	for (index = 1U; index < 3U; index++) {
		i915_hd_request(&request, index);
		(void)drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	}
	slot = i915_hd_slot_of(1U);
	i915_hd_display.direct.leaving_surf = slot->surf;
	memset(&backend, 0, sizeof(backend));
	i915_hd_display.xd.pictures.screen[I915_XD_PICTURE_RESIDENT].backend = &backend;
	i915_hd_display.xd.pictures.screen[I915_XD_PICTURE_RESIDENT].flip.armed = 1;
	i915_hd_display.xd.pictures.screen[I915_XD_PICTURE_RESIDENT].flip.pending = 0x02000000U;

	/* A lease's end with that flip still armed keeps the frame the plane may still read. */
	drv_i915_present_hold_released(&i915_hd_device);
	i915_host_check(i915_hd_object[1].share_refs == 1U && i915_hd_object[2].share_refs == 0U && i915_hd_object[0].share_refs == 1U &&
			i915_hd_display.direct.leaving_surf == slot->surf,
			"S15: a frame an unlatched flip left stays bound at a lease's end");

	/* Once the flip latched it goes back. */
	i915_hd_display.xd.pictures.screen[I915_XD_PICTURE_RESIDENT].flip.armed = 0;
	drv_i915_present_hold_released(&i915_hd_device);
	i915_host_check(i915_hd_object[1].share_refs == 0U && i915_hd_display.direct.leaving_surf == 0U && i915_hd_ggtt.bound == 1U,
			"S16: once the flip latched the frame it left goes back");
}

/* The waits a presentation owes: its own zero-copy flip, and a flip that took the plane from one. */
static void
i915_hd_test_waits(void)
{
	struct i915_present_direct_request request;
	int must_wait;

	/* A fresh display. */
	i915_hd_setup();
	i915_hd_request(&request, 0U);

	/* A frame scanned out directly waits for its flip. */
	request.shown = 1;
	must_wait = drv_i915_present_direct_must_wait(&i915_hd_display, &request);
	i915_host_check(must_wait == 1, "W1: a zero-copy frame waits for its own flip");

	/* A copied frame whose flip left a buffer of the driver's does not. */
	request.shown = 0;
	drv_i915_present_direct_left(&i915_hd_display, I915_HD_CTL);
	must_wait = drv_i915_present_direct_must_wait(&i915_hd_display, &request);
	i915_host_check(must_wait == 0 && i915_hd_display.direct.left == 0U, "W2: a copy that left a buffer of the driver's does not wait");

	/* A copied frame whose flip took the plane from a zero-copy frame waits, once. */
	i915_hd_display.direct.shown_surf = 0x01000000U;
	drv_i915_present_direct_left(&i915_hd_display, I915_HD_CTL);
	must_wait = drv_i915_present_direct_must_wait(&i915_hd_display, &request);
	i915_host_check(must_wait == 1 && i915_hd_display.direct.shown_surf == 0U && i915_hd_display.direct.left == 1U &&
			i915_hd_display.direct.leaving_surf == 0x01000000U,
			"W3: a copy that took the plane from a zero-copy frame waits for its flip, which leaves that frame");
	must_wait = drv_i915_present_direct_must_wait(&i915_hd_display, NULL);
	i915_host_check(must_wait == 0, "W4: the next presentation owes no wait for it");

	/* A CPU frame's flip that took the plane from one waits too. */
	i915_hd_display.direct.shown_surf = 0x01000000U;
	drv_i915_present_direct_left(&i915_hd_display, I915_HD_CTL);
	must_wait = drv_i915_present_direct_must_wait(&i915_hd_display, NULL);
	i915_host_check(must_wait == 1, "W5: a CPU frame that took the plane from a zero-copy frame waits for its flip");
}

/* The log: the way of each frame when it changes, its lines in a boot, the byte order once each way, the timing lines. */
static void
i915_hd_test_log(void)
{
	struct i915_present_direct_request request;
	unsigned index;

	/* A fresh display. */
	i915_hd_setup();
	i915_hd_request(&request, 0U);

	/* The first frame's way is logged, the same way again is not. */
	request.shown = 1;
	drv_i915_present_direct_path(&i915_hd_display, &request);
	drv_i915_present_direct_path(&i915_hd_display, &request);
	i915_host_check(i915_hd_display.direct.path_lines == 1U && i915_hd_display.direct.path_reason == NULL, "L1: the first zero-copy frame is logged once");

	/* A change to a copy, with its reason, is logged. */
	request.shown = 0;
	request.reason = "extent";
	drv_i915_present_direct_path(&i915_hd_display, &request);
	i915_host_check(i915_hd_display.direct.path_lines == 2U, "L2: the change to a copied frame is logged");

	/* Changes back and forth stop being logged after 32 lines. */
	for (index = 0U; index < 40U; index++) {
		request.shown = (int)(index & 1U);
		drv_i915_present_direct_path(&i915_hd_display, &request);
	}
	i915_host_check(i915_hd_display.direct.path_lines == 32U, "L3: a boot logs 32 lines of the way at most");

	/* The byte order: the change from the driver's and back, logged once each. */
	i915_hd_display.direct.shown_surf = 0U;
	drv_i915_present_direct_left(&i915_hd_display, I915_HD_CTL | I915_HD_CTL_RGBX);
	i915_host_check(i915_hd_display.direct.ctl_rgbx == 1 && i915_hd_display.direct.order_changed_logged && !i915_hd_display.direct.order_restored_logged,
			"L4: the plane's change to R, G, B, X is logged");
	drv_i915_present_direct_left(&i915_hd_display, I915_HD_CTL);
	i915_host_check(i915_hd_display.direct.ctl_rgbx == 0 && i915_hd_display.direct.order_restored_logged, "L5: its change back is logged");
	drv_i915_present_direct_left(&i915_hd_display, 0U);
	i915_host_check(i915_hd_display.direct.ctl_rgbx == 0, "L6: a flip that wrote no control word changes nothing");

	/* The timing: the first frame alone, then a line every 600 frames with the counts and means. */
	request.shown = 1;
	request.copy_ns = 0U;
	drv_i915_present_direct_time(&i915_hd_display, &request, 9000000U);
	i915_host_check(i915_hd_display.direct.timed_frames == 1U && i915_hd_display.direct.timed == 0U, "L7: the first frame is logged alone");
	for (index = 0U; index < 599U; index++) {
		request.shown = 1;
		if (index < 99U)
			request.shown = 0;
		request.copy_ns = 2000000U;
		drv_i915_present_direct_time(&i915_hd_display, &request, 16000000U);
	}
	i915_host_check(i915_hd_display.direct.timed == 599U && i915_hd_display.direct.timed_direct == 500U &&
			i915_hd_display.direct.copy_ns == 99U * 2000000U,
			"L8: 599 frames are summed: 500 zero-copy, the copies' time over the 99 copied");
	drv_i915_present_direct_time(&i915_hd_display, &request, 16000000U);
	i915_host_check(i915_hd_display.direct.timed == 0U && i915_hd_display.direct.timed_direct == 0U && i915_hd_display.direct.copy_ns == 0U &&
			i915_hd_display.direct.wait_ns == 0U && i915_hd_display.direct.timed_frames == 601U,
			"L9: the 600th frame logs the period and starts a new one");
}

/*
 * The window's end: the frame on the plane is copied into the first
 * panel buffer in the buffer's order, the flip to the buffer is tried
 * (refused here: the panel is not up, so the frame stays bound), and the
 * frames the plane does not show go back; a plane on a buffer of the
 * driver's gives every frame back.
 */
static void
i915_hd_test_end(void)
{
	struct i915_present_direct_request request;
	struct i915_present_direct_slot *slot;
	uint32_t pixel;
	uint32_t expected;
	unsigned x;
	unsigned y;
	int same;

	/* A fresh display; the wide R, G, B, A frame of object 0 and the panel's frame of object 1 bound. */
	i915_hd_setup();
	for (y = 0U; y < I915_HD_WIDE_HEIGHT; y++) {
		for (x = 0U; x < I915_HD_WIDE_STRIDE / 4U; x++)
			i915_hd_wide_pixels[y * (I915_HD_WIDE_STRIDE / 4U) + x] = 0xff000000U | (y << 12) | x;
	}
	i915_hd_object[0].address = i915_hd_wide_pixels;
	i915_hd_object[0].bytes = sizeof(i915_hd_wide_pixels);
	i915_hd_request(&request, 0U);
	request.frame.width = I915_HD_WIDE_WIDTH;
	request.frame.height = I915_HD_WIDE_HEIGHT;
	request.frame.stride = I915_HD_WIDE_STRIDE;
	request.frame.format = GPU_PIXEL_RGBA8888;
	(void)drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	i915_hd_request(&request, 1U);
	(void)drv_i915_present_direct_show(&i915_hd_display, &request, 1);
	slot = i915_hd_slot_of(0U);
	i915_host_check(slot != NULL && slot->rgbx == 1 && slot->stride == I915_HD_WIDE_STRIDE && i915_hd_ggtt.bound == 2U,
			"E1: the wide R, G, B, A frame and the panel's frame are bound");

	/* The plane shows the wide frame when the window ends. */
	i915_hd_display.direct.shown_surf = slot->surf;
	i915_hd_display.resident_front = 0U;
	drv_i915_present_direct_end(&i915_hd_display);

	/* The first panel buffer holds the frame's top-left part in B, G, R, X. */
	same = 1;
	for (y = 0U; y < I915_HD_HEIGHT && same; y++) {
		for (x = 0U; x < I915_HD_WIDTH; x++) {
			pixel = i915_hd_wide_pixels[y * (I915_HD_WIDE_STRIDE / 4U) + x];
			expected = ((pixel & 0xffU) << 16) | (pixel & 0xff00U) | ((pixel >> 16) & 0xffU);
			if (i915_hd_panel_pixels[y * (I915_HD_STRIDE / 4U) + x] != expected) {
				same = 0;
				break;
			}
		}
	}
	i915_host_check(same && i915_hd_ggtt.flushes != 0U, "E2: the window's end copies the frame on the plane into the first buffer, R and B swapped, after a flush");
	i915_host_check(i915_hd_display.resident_front == 1U, "E3: the flip goes to the first buffer");

	/* The panel is not up here, so the flip is refused: the frame on the plane stays bound, the other goes back. */
	i915_host_check(i915_hd_slot_of(0U) != NULL && i915_hd_object[0].share_refs == 1U && i915_hd_object[1].share_refs == 0U &&
			i915_hd_ggtt.bound == 1U,
			"E4: a plane that could not be taken off its frame keeps it bound; the others go back");

	/* A plane on a buffer of the driver's: every frame goes back. */
	i915_hd_display.direct.shown_surf = 0U;
	drv_i915_present_direct_end(&i915_hd_display);
	i915_host_check(i915_hd_ggtt.bound == 0U && i915_hd_object[0].share_refs == 0U && i915_hd_slot_of(0U) == NULL,
			"E5: with the plane on a buffer of the driver's every frame goes back at the window's end");

	/* A new lighting: the plane shows a buffer of the driver's in its order, and the first frame logs its way. */
	i915_hd_display.direct.shown_surf = 0x01000000U;
	i915_hd_display.direct.ctl_rgbx = 1;
	i915_hd_display.direct.path_logged = 1;
	drv_i915_present_direct_begin(&i915_hd_display);
	i915_host_check(i915_hd_display.direct.shown_surf == 0U && i915_hd_display.direct.ctl_rgbx == 0 && !i915_hd_display.direct.path_logged,
			"E6: a new lighting starts on a buffer of the driver's in its order");
}

/* Fills a frame of the panel's extent: shared, B, G, R, A, 7680 bytes a row, page-aligned, reachable. */
static void
i915_hd_frame(
	struct i915_present_direct_frame *frame)
{
	/* The panel's frame. */
	memset(frame, 0, sizeof(*frame));
	frame->width = I915_HD_WIDTH;
	frame->height = I915_HD_HEIGHT;
	frame->stride = I915_HD_STRIDE;
	frame->format = GPU_PIXEL_BGRA8888;
	frame->offset = 0U;
	frame->bytes = (uint64_t)I915_HD_STRIDE * I915_HD_HEIGHT;
	frame->physical = 0x40000000U;
	frame->shared = 1;
	frame->max_address = I915_HD_MAX_ADDRESS;
}

/* Checks that the check refuses a frame for the reason given. */
static void
i915_hd_refused(
	const struct i915_present_direct_frame *frame,
	const char *reason,
	const char *what)
{
	const char *found;
	unsigned first_page;
	unsigned pages;
	int rgbx;
	int same;

	/* The check's answer, and nothing to read. */
	found = drv_i915_present_direct_check(frame, I915_HD_WIDTH, I915_HD_HEIGHT, &first_page, &pages, &rgbx);
	same = 0;
	if (found != NULL && strcmp(found, reason) == 0 && pages == 0U)
		same = 1;

	/* Succeeded: the reason checked. */
	i915_host_check(same, what);
}

/*
 * Starts a fresh display on a fresh device and window model: the panel's
 * 1920x1080 first buffer (not up), and the session objects at physical
 * runs 16 MiB apart, each holding a frame of the panel's extent.
 */
static void
i915_hd_setup(void)
{
	unsigned index;

	/* The model of the window. */
	memset(&i915_hd_ggtt, 0, sizeof(i915_hd_ggtt));
	i915_hd_ggtt.next_page = I915_HD_GGTT_FIRST;

	/* The device and the display. */
	memset(&i915_hd_device, 0, sizeof(i915_hd_device));
	memset(&i915_hd_display, 0, sizeof(i915_hd_display));
	i915_hd_device.display = &i915_hd_display;
	i915_hd_display.device = &i915_hd_device;

	/* The first panel buffer. */
	memset(i915_hd_panel_pixels, 0, sizeof(i915_hd_panel_pixels));
	i915_hd_display.resident_buf[0].width = I915_HD_WIDTH;
	i915_hd_display.resident_buf[0].height = I915_HD_HEIGHT;
	i915_hd_display.resident_buf[0].pitch = I915_HD_STRIDE;
	i915_hd_display.resident_buf[0].cpu = i915_hd_panel_pixels;
	i915_hd_display.resident_buf[0].size = (uint32_t)sizeof(i915_hd_panel_pixels);

	/* The session objects. */
	memset(i915_hd_object, 0, sizeof(i915_hd_object));
	for (index = 0U; index < I915_HD_OBJECTS; index++) {
		i915_hd_object[index].run.paddr = (kern_physaddr_t)(0x40000000U + index * 0x01000000U);
		i915_hd_object[index].bytes = (uint64_t)I915_HD_STRIDE * I915_HD_HEIGHT;
	}
}

/* Describes the panel's B, G, R, A frame in a session object as the presenting thread does. */
static void
i915_hd_request(
	struct i915_present_direct_request *request,
	unsigned object)
{
	struct gpu_display_present present;

	/* The presentation of the frame. */
	memset(&present, 0, sizeof(present));
	present.width = I915_HD_WIDTH;
	present.height = I915_HD_HEIGHT;
	present.stride = I915_HD_STRIDE;
	present.format = GPU_PIXEL_BGRA8888;
	present.flags = GPU_DISPLAY_PRESENT_FIFO | GPU_DISPLAY_PRESENT_BLOB;

	/* Succeeded: described. */
	drv_i915_present_direct_describe(&i915_hd_display, request, &i915_hd_object[object], &present);
}

/* Returns the first bound slot of a session object, or NULL. */
static struct i915_present_direct_slot *
i915_hd_slot_of(
	unsigned object)
{
	unsigned index;

	/* The slots in order. */
	for (index = 0U; index < I915_PRESENT_DIRECT_SLOTS; index++) {
		if (i915_hd_display.direct.slot[index].source == &i915_hd_object[object])
			return &i915_hd_display.direct.slot[index];
	}

	/* Succeeded: none binds it. */
	return NULL;
}
