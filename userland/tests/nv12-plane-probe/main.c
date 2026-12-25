/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The NV12 plane probe: shows an NV12 picture of its own on a display's
 * first overlay through the display interface directly (GPU_DISPLAY_COMMIT,
 * no libvulkan and no compositor), below and above the primary, and checks
 * the shapes the display refuses.  It is for a display that stacks an
 * overlay below the primary (GPU_DISPLAY_OVERLAY_BELOW) and shows NV12 on
 * its first overlay without advertising it (the Raspberry Pi 5 while its
 * overlays do not scale yet).  Run it as root or a member of video, with no
 * compositor holding the display.
 *
 * The primary is a slate frame with a transparent 1280x720 hole at
 * (320,180), a white 4-pixel frame around it and a 50% white band across
 * the hole's lower part (premultiplied BGRA).  The picture is 75% colour
 * bars over a grey ramp with a red block at its top left, BT.709 limited
 * range, its CbCr rows right after its Y rows.  The cases:
 *
 *   1. the primary alone
 *   2. the picture below the primary, at its own size in the hole
 *   3. sixty refreshes of the picture alone, two pictures in turn
 *   4. sixty refreshes of the primary alone, two primaries in turn (the
 *      band moves), the picture kept below
 *   5. the picture above the primary
 *   6. the refused shapes: the second overlay, an odd source, a scaled
 *      RGB32 image, a picture shrunk to a seventeenth, a row of 8192
 *      bytes, a source under 16 pixels, NV12 on the primary; and a row of
 *      8160 bytes, which is shown
 *   7. the picture hidden, the display released
 *
 * Each check is a line "PLANE ok|NG <what> (<values>)"; the last line is
 * "PLANE PASS" or "PLANE FAIL".  Each shown case holds the screen for
 * --hold-ms (default 3000) so that it can be looked at.
 *
 *   nv12-plane-probe [--node=/dev/gpuN] [--hold-ms=N]
 *
 * With --scale=SWxSH:DWxDH+X+Y the cases are replaced by a measurement of
 * a scaled picture: the primary with its hole and frame at DWxDH+X+Y and,
 * below it, a SWxSH picture of the same card scaled into the hole.  After
 * the first showing has settled, a commit without a new image asks a
 * kernel built for it to measure how far the composition runs ahead of the
 * scan-out; two pictures of the same card are then shown in turn for
 * --seconds (default 10), each adoption's time taken; a second such commit
 * measures again and the picture is hidden.  --load=N runs N processes
 * that copy memory without end meanwhile, and --no-picture shows the
 * primary alone (two primaries in turn).  The result is one line
 * "SCALE <source> <destination> load=N turns=N applied=N adopted=N
 * mean_us=N max_us=N missed=N copied_MiBps=N" (missed counts the intervals
 * longer than one and a half refreshes); a refused commit is a line
 * "SCALE error <stage> errno=N".
 *
 *   nv12-plane-probe --scale=SWxSH:DWxDH+X+Y [--no-picture] [--load=N]
 *       [--seconds=N] [--node=/dev/gpuN]
 *
 * With --pictures the plane is shown to a person instead: a set of named
 * pictures, each with a line saying what to look for.  The primary has a
 * frame around the hole, RGB swatches of the card's bar colours next to the
 * bars and a half-white band; the card below (BT.709 limited) has the
 * colour bars, 1-pixel patterns, a mark in each corner, a 1-pixel white and
 * black ring at its edge and a moving line; anything outside the source
 * rectangle is pink, which must never show.  A line on standard input moves
 * on: an empty one to the next picture, "b" back, "q" ends, a name jumps to
 * it.  --hold-ms=N moves on by itself after N milliseconds instead.
 * --picture=NAME shows one picture, --list prints the names and what to
 * look for.
 *
 *   nv12-plane-probe --pictures | --picture=NAME | --list
 *       [--hold-ms=N] [--node=/dev/gpuN]
 *
 * With --cached the NV12 pictures of any of these are written through this
 * process's own cached mapping of their blobs instead of the kernel's copy,
 * with no cache maintenance of its own: the display's commit cleans a newly
 * shown cached picture, and anything wrong on the screen is a cache line that
 * did not reach RAM.
 */

#include <uapi/gpu.h>
#include <uapi/gpu-display.h>
#include <uapi/gpu-scanout.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* How many GPU nodes the search for a display tries. */
#define PROBE_NODES		8U

/* The hole the primary leaves for the picture, and where it lies. */
#define PROBE_HOLE_X		320U
#define PROBE_HOLE_Y		180U
#define PROBE_HOLE_W		1280U
#define PROBE_HOLE_H		720U

/* The primary's colours, BGRA with premultiplied alpha. */
#define PROBE_SLATE		0xff303840U
#define PROBE_WHITE		0xffffffffU
#define PROBE_BAND		0x80808080U

/* The refreshes the turn cases last. */
#define PROBE_TURNS		60U

/* The bytes one write copies at most. */
#define PROBE_WRITE_CHUNK	65536U

/* The load processes at most, the bytes each copies at a time, and the default length of the turns. */
#define PROBE_LOADS_MAX		16U
#define PROBE_LOAD_BYTES	((size_t)8U * 1024U * 1024U)
#define PROBE_SECONDS		10U

/* How long the first showing settles before the kernel's measurement. */
#define PROBE_SETTLE_MS		1500U

/* How much longer than asked a load process may run, should the parent be gone. */
#define PROBE_LOAD_SPARE_S	60U

/* The frames of a picture's moving line, how long each shows, and how long a picture stays with no input. */
#define PROBE_FRAMES		8U
#define PROBE_FRAME_MS		100U
#define PROBE_EOF_HOLD_MS	5000U

/* The corner mark's side. */
#define PROBE_MARK		48U

/* The BT.709 limited-range 75% colour bars (Y, Cb, Cr): white, yellow, cyan, green, magenta, red, blue, black. */
static const unsigned char probe_bars[8][3] = {
	{ 180U, 128U, 128U }, { 168U, 44U, 136U }, { 145U, 147U, 44U }, { 133U, 63U, 52U },
	{ 63U, 193U, 204U }, { 51U, 109U, 212U }, { 28U, 212U, 120U }, { 16U, 128U, 128U }
};

/*
 * One image of the display node: its handle and its layout (an NV12
 * picture's CbCr rows follow its Y rows).
 */
struct probe_image {
	uint64_t handle;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t format;
};

/*
 * What the load processes share with the parent: the word that stops them
 * and the bytes each has copied, one writer a slot.
 */
struct probe_load {
	volatile uint32_t stop;
	volatile uint64_t bytes[PROBE_LOADS_MAX];
};

/*
 * One picture shown to a person: its buffer (rows, their pitch and the
 * CbCr rows' offset), the source rectangle of the card inside it, the
 * destination, and what to look for.  band2 adds half-clear colour patches
 * over the card.
 */
struct probe_view {
	const char *name;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t chroma_offset;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_x;
	uint32_t dst_y;
	uint32_t dst_width;
	uint32_t dst_height;
	int band2;
	const char *look;
};

/* One frame of a picture: its blob, written by the CPU, and the scanout import shown. */
struct probe_frame {
	uint64_t blob;
	uint64_t scanout;
};

/*
 * The display, the lease, the plane serials and the images the cases use:
 * the hole the primary leaves (where an overlay shows), the picture's size,
 * and, for the scaled measurement, whether a picture is shown, the load
 * processes and how long the turns last.
 */
struct probe_state {
	int fd;
	struct gpu_display_info info;
	uint64_t lease;
	uint64_t serials[3];
	struct probe_image primaries[2];
	struct probe_image pictures[2];
	struct probe_image wide;
	struct probe_image widest;
	unsigned hold_ms;
	uint32_t hole_x;
	uint32_t hole_y;
	uint32_t hole_width;
	uint32_t hole_height;
	uint32_t source_width;
	uint32_t source_height;
	int scale;
	int picture;
	unsigned loads;
	unsigned seconds;
	int shown;
	int held;
	int input_ended;
	const char *only;
	int cached;
};

/*
 * The pictures of --pictures, on a 1920x1080 output: the shapes of the
 * scaled measurement, then one that crops the source of a buffer with a
 * pitch wider than its rows and CbCr rows away from the Y rows, enlarged,
 * under half-clear patches.
 */
static const struct probe_view probe_views[] = {
	{ "A", 1920U, 1080U, 1920U, 1920U * 1080U, 0U, 0U, 1920U, 1080U, 0U, 0U, 1920U, 1080U, 0,
	  "own size, whole screen: bars equal the swatches, 1-px patterns crisp, the four marks and the rings at the screen edges" },
	{ "B", 1920U, 1080U, 1920U, 1920U * 1080U, 0U, 0U, 1920U, 1080U, 107U, 60U, 1706U, 960U, 0,
	  "shrunk to 1706x960: fills the frame with no gap, marks in the four corners, swatches equal the bars" },
	{ "C", 1920U, 1080U, 1920U, 1920U * 1080U, 0U, 0U, 1920U, 1080U, 320U, 180U, 1280U, 720U, 0,
	  "shrunk to two thirds: no gap to the white frame, marks in the corners, no pink" },
	{ "U", 1280U, 720U, 1280U, 1280U * 720U, 0U, 0U, 1280U, 720U, 0U, 0U, 1920U, 1080U, 0,
	  "enlarged to the whole screen: marks and rings at the screen edges, colours as the swatches" },
	{ "T1", 1920U, 1080U, 1920U, 1920U * 1080U, 0U, 0U, 1920U, 1080U, 320U, 180U, 1278U, 718U, 0,
	  "just under two thirds: no gap, marks in the corners, colours as the swatches" },
	{ "T2", 1920U, 1080U, 1920U, 1920U * 1080U, 0U, 0U, 1920U, 1080U, 480U, 270U, 960U, 540U, 0,
	  "half size: no gap, no tearing of the moving line, colours as the swatches" },
	{ "T3", 1920U, 1080U, 1920U, 1920U * 1080U, 0U, 0U, 1920U, 1080U, 640U, 360U, 640U, 360U, 0,
	  "a third: fills the frame, marks in the corners" },
	{ "M", 1920U, 1080U, 1920U, 1920U * 1080U, 0U, 0U, 1920U, 1080U, 0U, 180U, 1920U, 720U, 0,
	  "full width, two thirds height: no gap above or below, rings at the left and right screen edges" },
	{ "X", 1920U, 1080U, 1920U, 1920U * 1080U, 0U, 0U, 1920U, 1080U, 640U, 0U, 640U, 1080U, 0,
	  "a third of the width, full height: no gap left or right, rings at the top and bottom edges" },
	{ "mix", 1536U, 800U, 2048U, 2048U * 816U, 128U, 64U, 1280U, 720U, 160U, 90U, 1600U, 900U, 1,
	  "a crop of a wider buffer with CbCr rows apart: upright, four marks, no pink; white, red and green patches half through" }
};

/* The RGB values of the card's 75% bars, the primary's swatches (BGRA). */
static const uint32_t probe_swatches[8] = {
	0xffbfbfbfU, 0xffbfbf00U, 0xff00bfbfU, 0xff00bf00U, 0xffbf00bfU, 0xffbf0000U, 0xff0000bfU, 0xff000000U
};

/* The checks that failed. */
static int probe_failed;

static int probe_open(struct probe_state *state, const char *node);
static void probe_check(int passed, const char *what, long long first, long long second);
static int probe_create(struct probe_state *state, uint32_t width, uint32_t height, uint32_t pitch, uint32_t format, struct probe_image *image);
static int probe_write(struct probe_state *state, uint64_t handle, const unsigned char *data, uint64_t bytes);
static int probe_write_picture(struct probe_state *state, uint64_t handle, const unsigned char *data, uint64_t bytes);
static int probe_primary(struct probe_state *state, uint32_t band_y, struct probe_image *image);
static int probe_picture(struct probe_state *state, uint32_t pitch, int turned, struct probe_image *image);
static void probe_plane(struct probe_state *state, struct gpu_display_plane_state *plane, uint32_t index, const struct probe_image *image, uint32_t flags);
static int probe_commit(struct probe_state *state, struct gpu_display_commit *commit, uint32_t count);
static int probe_wait(struct probe_state *state, uint64_t sequence, uint64_t *adopted_ns);
static void probe_cases(struct probe_state *state);
static void probe_refused(struct probe_state *state);
static int probe_shape(struct probe_state *state, const char *text);
static int probe_number(const char **text, char end, uint32_t *number);
static void probe_scale(struct probe_state *state);
static int probe_scale_images(struct probe_state *state);
static void probe_scale_measure(struct probe_state *state);
static void probe_scale_turns(struct probe_state *state, struct probe_load *load);
static unsigned probe_load_start(struct probe_state *state, struct probe_load *load, pid_t *children);
static void probe_load_run(struct probe_load *load, unsigned index, uint64_t deadline_us);
static void probe_load_stop(struct probe_load *load, const pid_t *children, unsigned count);
static uint64_t probe_load_bytes(const struct probe_load *load);
static int probe_blob(struct probe_state *state, uint64_t bytes, uint32_t flags, uint64_t *handle);
static void probe_list_views(void);
static void probe_show_views(struct probe_state *state);
static int probe_view_named(const char *name, unsigned *index);
static int probe_view_show(struct probe_state *state, const struct probe_view *view, struct probe_image *page, struct probe_frame *frames);
static void probe_view_hide(struct probe_state *state, struct probe_frame *frames);
static int probe_view_page(struct probe_state *state, const struct probe_view *view, struct probe_image *page);
static int probe_view_frames(struct probe_state *state, const struct probe_view *view, struct probe_frame *frames);
static void probe_card(unsigned char *data, const struct probe_view *view, unsigned frame);
static void probe_card_sample(const struct probe_view *view, uint32_t x, uint32_t y, unsigned frame, unsigned char *sample);
static int probe_export(struct probe_state *state, const struct probe_view *view, uint64_t blob, uint64_t bytes, uint64_t *scanout);
static void probe_destroy(struct probe_state *state, uint64_t handle);
static int probe_view_commit(struct probe_state *state, const struct probe_view *view, const struct probe_image *page, uint64_t scanout);
static int probe_view_wait(struct probe_state *state, const struct probe_view *view, const struct probe_frame *frames, unsigned *index);
static void probe_sleep_ms(unsigned milliseconds);
static uint64_t probe_now_us(void);

/*
 * Claims the display, makes the images, runs the cases and releases it.
 */
int
main(
	int argc,
	char **argv)
{
	struct probe_state state;
	struct gpu_display_overlay_info overlay;
	struct gpu_display_claim claim;
	struct gpu_display_release release;
	const char *node;
	char path[32];
	unsigned index;
	int status;
	int error;

	/* The node, how long each case holds the screen, and the measurement's shape. */
	memset(&state, 0, sizeof(state));
	node = NULL;
	state.hole_x = PROBE_HOLE_X;
	state.hole_y = PROBE_HOLE_Y;
	state.hole_width = PROBE_HOLE_W;
	state.hole_height = PROBE_HOLE_H;
	state.source_width = PROBE_HOLE_W;
	state.source_height = PROBE_HOLE_H;
	state.picture = 1;
	state.seconds = PROBE_SECONDS;
	state.hold_ms = 0U;
	for (index = 1; index < (unsigned)argc; index++) {
		/* One option. */
		error = 0;
		if (strncmp(argv[index], "--node=", 7) == 0) {
			node = argv[index] + 7;
		} else if (strncmp(argv[index], "--hold-ms=", 10) == 0) {
			state.hold_ms = (unsigned)strtoul(argv[index] + 10, NULL, 10);
			state.held = 1;
		} else if (strcmp(argv[index], "--pictures") == 0) {
			state.shown = 1;
		} else if (strncmp(argv[index], "--picture=", 10) == 0) {
			state.shown = 1;
			state.only = argv[index] + 10;
		} else if (strcmp(argv[index], "--list") == 0) {
			probe_list_views();
			return 0;
		} else if (strncmp(argv[index], "--scale=", 8) == 0) {
			state.scale = 1;
			error = probe_shape(&state, argv[index] + 8);
		} else if (strcmp(argv[index], "--no-picture") == 0) {
			state.picture = 0;
		} else if (strcmp(argv[index], "--cached") == 0) {
			state.cached = 1;
		} else if (strncmp(argv[index], "--load=", 7) == 0) {
			state.loads = (unsigned)strtoul(argv[index] + 7, NULL, 10);
		} else if (strncmp(argv[index], "--seconds=", 10) == 0) {
			state.seconds = (unsigned)strtoul(argv[index] + 10, NULL, 10);
		} else {
			error = EINVAL;
		}

		/* An option unknown or misshapen, or too many loads, ends the run. */
		if (error != 0 || state.loads > PROBE_LOADS_MAX) {
			fprintf(stderr, "usage: nv12-plane-probe [--node=/dev/gpuN] [--hold-ms=N] "
				"[--scale=SWxSH:DWxDH+X+Y [--no-picture] [--load=N] [--seconds=N]] "
				"[--pictures | --picture=NAME | --list] [--cached]\n");
			return 2;
		}
	}

	/* The fixed cases hold each screen for three seconds unless told otherwise. */
	if (!state.held && !state.shown)
		state.hold_ms = 3000U;

	/* The display with overlays: the node named, or the first node that has one. */
	error = ENODEV;
	if (node != NULL) {
		error = probe_open(&state, node);
	} else {
		for (index = 0; index < PROBE_NODES && error != 0; index++) {
			/* Another node, after closing the last one tried. */
			if (state.fd > 0)
				close(state.fd);
			snprintf(path, sizeof(path), "/dev/gpu%u", index);
			error = probe_open(&state, path);
		}
	}
	probe_check(error == 0, "display: one with overlays", error, (long long)state.info.plane_count);
	if (error != 0) {
		printf("PLANE FAIL (%d failed)\n", probe_failed);
		return 1;
	}
	printf("PLANE display id=%u %ux%u refresh=%u planes=%u\n",
	       (unsigned)state.info.display_id, (unsigned)state.info.current_width,
	       (unsigned)state.info.current_height, (unsigned)state.info.refresh_millihz,
	       (unsigned)state.info.plane_count);

	/* The first overlay's report: it stacks below the primary, NV12 not advertised. */
	memset(&overlay, 0, sizeof(overlay));
	overlay.version = GPU_ABI_VERSION;
	overlay.size = sizeof(overlay);
	overlay.display_id = state.info.display_id;
	overlay.plane = 1U;
	overlay.generation = state.info.generation;
	status = ioctl(state.fd, GPU_DISPLAY_OVERLAY_INFO, &overlay);
	probe_check(status == 0 && (overlay.flags & GPU_DISPLAY_OVERLAY_BELOW) != 0U, "overlay info: below the primary", status, (long long)overlay.flags);
	printf("PLANE overlay 1 flags 0x%x formats 0x%x src max %ux%u\n", (unsigned)overlay.flags, (unsigned)overlay.formats,
	       (unsigned)overlay.max_src_width, (unsigned)overlay.max_src_height);

	/* The lease. */
	memset(&claim, 0, sizeof(claim));
	claim.version = GPU_ABI_VERSION;
	claim.size = sizeof(claim);
	claim.display_id = state.info.display_id;
	claim.generation = state.info.generation;
	status = ioctl(state.fd, GPU_DISPLAY_CLAIM, &claim);
	probe_check(status == 0, "claim: the display", status == 0 ? 0 : errno, 0);
	if (status != 0) {
		printf("PLANE FAIL (%d failed)\n", probe_failed);
		return 1;
	}
	state.lease = claim.lease;

	/* The pictures for a person, the scaled measurement, or the fixed cases. */
	if (state.shown) {
		probe_show_views(&state);
	} else if (state.scale) {
		probe_scale(&state);
	} else {
		/* The images: two primaries, two pictures, and pictures with rows of 8160 and 8192 bytes. */
		error = probe_primary(&state, PROBE_HOLE_Y + 560U, &state.primaries[0]);
		if (error == 0)
			error = probe_primary(&state, PROBE_HOLE_Y + 420U, &state.primaries[1]);
		if (error == 0)
			error = probe_picture(&state, PROBE_HOLE_W, 0, &state.pictures[0]);
		if (error == 0)
			error = probe_picture(&state, PROBE_HOLE_W, 1, &state.pictures[1]);
		if (error == 0)
			error = probe_picture(&state, 8160U, 0, &state.wide);
		if (error == 0)
			error = probe_picture(&state, 8192U, 0, &state.widest);
		probe_check(error == 0, "images: two primaries and four pictures", error, 0);

		/* The cases. */
		if (error == 0)
			probe_cases(&state);
	}

	/* The display goes back to the console. */
	memset(&release, 0, sizeof(release));
	release.version = GPU_ABI_VERSION;
	release.size = sizeof(release);
	release.lease = state.lease;
	status = ioctl(state.fd, GPU_DISPLAY_RELEASE, &release);
	probe_check(status == 0, "release: the console back", status == 0 ? 0 : errno, 0);
	close(state.fd);

	/* The verdict. */
	if (probe_failed != 0) {
		printf("PLANE FAIL (%d failed)\n", probe_failed);
		return 1;
	}
	printf("PLANE PASS\n");
	return 0;
}

/* Opens the node and finds its first display with overlays and a mode. */
static int
probe_open(
	struct probe_state *state,
	const char *node)
{
	uint32_t edge;
	int status;

	/* The node, read and write. */
	state->fd = open(node, O_RDWR);
	if (state->fd < 0)
		return errno;

	/* The first display. */
	memset(&state->info, 0, sizeof(state->info));
	state->info.version = GPU_ABI_VERSION;
	state->info.size = sizeof(state->info);
	state->info.index = 0U;
	status = ioctl(state->fd, GPU_DISPLAY_QUERY, &state->info);
	if (status != 0)
		return errno;

	/* It has overlays and a mode at least as large as the hole (and, for the fixed cases, its frame). */
	if ((state->info.flags & GPU_DISPLAY_HAS_OVERLAYS) == 0U || state->info.plane_count < 3U)
		return ENOTSUP;
	edge = 4U;
	if (state->scale || state->shown)
		edge = 0U;
	if (state->info.current_width < state->hole_x + state->hole_width + edge ||
	    state->info.current_height < state->hole_y + state->hole_height + edge)
		return ENOTSUP;
	if (state->shown &&
	    (state->info.current_width < 1920U || state->info.current_height < 1080U))
		return ENOTSUP;

	/* Succeeded: the display is chosen. */
	return 0;
}

/* Prints one check, "PLANE ok|NG <what> (<first> <second>)", and counts a failed one. */
static void
probe_check(
	int passed,
	const char *what,
	long long first,
	long long second)
{
	/* The line, at once, so that a run cut short keeps it. */
	printf("PLANE %s %s (%lld %lld)\n", passed ? "ok" : "NG", what, first, second);
	fflush(stdout);

	/* A failure counts. */
	if (!passed)
		probe_failed++;
}

/* Makes a blob of the node for an image of a layout. */
static int
probe_create(
	struct probe_state *state,
	uint32_t width,
	uint32_t height,
	uint32_t pitch,
	uint32_t format,
	struct probe_image *image)
{
	uint64_t bytes;
	uint64_t handle;
	int error;

	/* The rows, and an NV12 picture's CbCr rows after them, on whole pages. */
	bytes = (uint64_t)pitch * height;
	if (format == GPU_PIXEL_NV12)
		bytes += (uint64_t)pitch * (height / 2U);
	bytes = (bytes + 4095U) & ~(uint64_t)4095U;

	/* The storage. */
	error = probe_blob(state, bytes, GPU_BLOB_MAPPABLE, &handle);
	if (error != 0)
		return error;

	/* Succeeded: the image's handle and layout. */
	image->handle = handle;
	image->width = width;
	image->height = height;
	image->pitch = pitch;
	image->format = format;
	return 0;
}

/* Makes one blob of the node. */
static int
probe_blob(
	struct probe_state *state,
	uint64_t bytes,
	uint32_t flags,
	uint64_t *handle)
{
	struct gpu_blob_create create;
	int status;

	/* The storage. */
	memset(&create, 0, sizeof(create));
	create.version = GPU_ABI_VERSION;
	create.size = sizeof(create);
	create.bytes = bytes;
	create.flags = flags;
	status = ioctl(state->fd, GPU_BLOB_CREATE, &create);
	if (status != 0)
		return errno;

	/* Succeeded: the blob's handle. */
	*handle = create.handle;
	return 0;
}

/* Writes bytes into a blob from its start, a chunk at a time. */
static int
probe_write(
	struct probe_state *state,
	uint64_t handle,
	const unsigned char *data,
	uint64_t bytes)
{
	struct gpu_transfer transfer;
	uint64_t done;
	uint32_t chunk;
	int status;

	/* One write a chunk. */
	for (done = 0; done < bytes; done += chunk) {
		/* The next chunk, or the rest. */
		chunk = PROBE_WRITE_CHUNK;
		if (bytes - done < chunk)
			chunk = (uint32_t)(bytes - done);
		memset(&transfer, 0, sizeof(transfer));
		transfer.version = GPU_ABI_VERSION;
		transfer.size = sizeof(transfer);
		transfer.handle = handle;
		transfer.offset = done;
		transfer.address = (uint64_t)(uintptr_t)(data + done);
		transfer.bytes = chunk;
		status = ioctl(state->fd, GPU_RESOURCE_WRITE, &transfer);
		if (status != 0)
			return errno;
	}

	/* Succeeded: the blob holds the bytes. */
	return 0;
}

/*
 * Writes an NV12 picture into its blob: by the kernel's copy, or with
 * --cached through this process's cached mapping of the blob.
 */
static int
probe_write_picture(
	struct probe_state *state,
	uint64_t handle,
	const unsigned char *data,
	uint64_t bytes)
{
	struct gpu_resource_map map;
	void *pixels;
	int status;

	/* The kernel's copy unless a cached picture was asked for. */
	if (!state->cached) {
		status = probe_write(state, handle, data, bytes);
		return status;
	}

	/* The blob's mapping token and length. */
	memset(&map, 0, sizeof(map));
	map.version = GPU_ABI_VERSION;
	map.size = sizeof(map);
	map.handle = handle;
	status = ioctl(state->fd, GPU_RESOURCE_MAP, &map);
	if (status != 0)
		return errno;
	if (map.bytes < bytes)
		return ERANGE;

	/* The bytes, through the cached view; nothing is cleaned here. */
	pixels = mmap(NULL, (size_t)map.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, state->fd, (off_t)map.offset);
	if (pixels == MAP_FAILED)
		return errno;
	memcpy(pixels, data, (size_t)bytes);
	status = munmap(pixels, (size_t)map.bytes);
	if (status != 0)
		return errno;

	/* Succeeded: the blob's lines hold the picture, dirty in the CPU's caches. */
	return 0;
}

/*
 * Makes a primary: the slate output with the transparent hole, the white
 * frame around it and the half-white band across the hole from band_y.
 */
static int
probe_primary(
	struct probe_state *state,
	uint32_t band_y,
	struct probe_image *image)
{
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t colour;
	uint32_t x;
	uint32_t y;
	int error;

	/* The blob as large as the output. */
	width = state->info.current_width;
	height = state->info.current_height;
	error = probe_create(state, width, height, width * 4U, GPU_PIXEL_BGRA8888, image);
	if (error != 0)
		return error;

	/* Each pixel: slate, the frame, the band, or the hole. */
	pixels = malloc((size_t)width * height * 4U);
	if (pixels == NULL)
		return ENOMEM;
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			/* Outside the frame's outer edge, the slate. */
			colour = PROBE_SLATE;
			if (x + 4U >= state->hole_x && x < state->hole_x + state->hole_width + 4U &&
			    y + 4U >= state->hole_y && y < state->hole_y + state->hole_height + 4U)
				colour = PROBE_WHITE;
			if (x >= state->hole_x && x < state->hole_x + state->hole_width &&
			    y >= state->hole_y && y < state->hole_y + state->hole_height) {
				/* Inside the hole: transparent, but for the band. */
				colour = 0U;
				if (y >= band_y && y < band_y + 40U)
					colour = PROBE_BAND;
			}
			pixels[(size_t)y * width + x] = colour;
		}
	}
	error = probe_write(state, image->handle, (const unsigned char *)pixels, (uint64_t)width * height * 4U);
	free(pixels);
	if (error != 0)
		return error;

	/* Succeeded: the primary holds its picture. */
	return 0;
}

/*
 * Makes a picture-sized NV12 picture with rows of a pitch: the colour bars
 * over a grey ramp, the red block at the top left (turned: the bars in the
 * opposite order and the block at the top right).
 */
static int
probe_picture(
	struct probe_state *state,
	uint32_t pitch,
	int turned,
	struct probe_image *image)
{
	unsigned char *data;
	unsigned char sample[3];
	uint64_t bytes;
	uint32_t width;
	uint32_t height;
	uint32_t chroma;
	uint32_t bar;
	uint32_t x;
	uint32_t y;
	int error;

	/* The blob, the Y rows then the CbCr rows. */
	width = state->source_width;
	height = state->source_height;
	error = probe_create(state, width, height, pitch, GPU_PIXEL_NV12, image);
	if (error != 0)
		return error;
	chroma = pitch * height;
	bytes = (uint64_t)chroma + (uint64_t)pitch * (height / 2U);
	data = calloc(1U, (size_t)bytes);
	if (data == NULL)
		return ENOMEM;

	/* Each 2x2 block's samples: its Y four times, its Cb and Cr once. */
	for (y = 0U; y < height; y += 2U) {
		for (x = 0U; x < width; x += 2U) {
			/* The bars over the top two thirds, the ramp below. */
			bar = x * 8U / width;
			if (turned)
				bar = 7U - bar;
			sample[0] = probe_bars[bar][0];
			sample[1] = probe_bars[bar][1];
			sample[2] = probe_bars[bar][2];
			if (y >= height * 2U / 3U) {
				sample[0] = (unsigned char)(16U + x * 219U / width);
				sample[1] = 128U;
				sample[2] = 128U;
			}

			/* The red block, 128 pixels square, at the top left (top right turned). */
			if (y < 128U && ((!turned && x < 128U) || (turned && x >= width - 128U))) {
				sample[0] = 63U;
				sample[1] = 102U;
				sample[2] = 240U;
			}
			data[(size_t)y * pitch + x] = sample[0];
			data[(size_t)y * pitch + x + 1U] = sample[0];
			data[(size_t)(y + 1U) * pitch + x] = sample[0];
			data[(size_t)(y + 1U) * pitch + x + 1U] = sample[0];
			data[chroma + (size_t)(y / 2U) * pitch + x] = sample[1];
			data[chroma + (size_t)(y / 2U) * pitch + x + 1U] = sample[2];
		}
	}
	error = probe_write_picture(state, image->handle, data, bytes);
	free(data);
	if (error != 0)
		return error;

	/* Succeeded: the picture holds its card. */
	return 0;
}

/*
 * Fills one plane's state: shown with flags (and a new image when one is
 * named), the primary over the whole output, an overlay's whole picture in
 * the hole; hidden when flags is 0.
 */
static void
probe_plane(
	struct probe_state *state,
	struct gpu_display_plane_state *plane,
	uint32_t index,
	const struct probe_image *image,
	uint32_t flags)
{
	/* The plane, its next serial and no fence. */
	memset(plane, 0, sizeof(*plane));
	state->serials[index]++;
	plane->plane = index;
	plane->serial = state->serials[index];
	plane->flags = flags;
	plane->wait_fd = -1;

	/* A hidden plane names nothing. */
	if (flags == 0U)
		return;

	/* The image, when it is new. */
	if (image != NULL) {
		plane->flags |= GPU_DISPLAY_PLANE_IMAGE;
		plane->handle = image->handle;
		plane->width = image->width;
		plane->height = image->height;
		plane->stride = image->pitch;
		plane->format = image->format;
	}

	/* The primary covers the output. */
	if (index == 0U) {
		plane->src_width = state->info.current_width;
		plane->src_height = state->info.current_height;
		plane->dst_width = state->info.current_width;
		plane->dst_height = state->info.current_height;
		return;
	}

	/* An overlay shows the whole picture in the hole. */
	plane->src_width = state->source_width;
	plane->src_height = state->source_height;
	plane->dst_x = state->hole_x;
	plane->dst_y = state->hole_y;
	plane->dst_width = state->hole_width;
	plane->dst_height = state->hole_height;
}

/* Sends a commit of the lease with its first count planes; returns 0 or the errno. */
static int
probe_commit(
	struct probe_state *state,
	struct gpu_display_commit *commit,
	uint32_t count)
{
	uint32_t index;
	int status;

	/* The framing, the lease and no signal; the unused planes have no fence. */
	commit->version = GPU_ABI_VERSION;
	commit->size = sizeof(*commit);
	commit->lease = state->lease;
	commit->generation = state->info.generation;
	commit->count = count;
	commit->signal_fd = -1;
	for (index = count; index < 1U + GPU_DISPLAY_OVERLAY_MAX; index++)
		commit->planes[index].wait_fd = -1;
	status = ioctl(state->fd, GPU_DISPLAY_COMMIT, commit);
	if (status != 0)
		return errno;

	/* Succeeded: the planes are recorded. */
	return 0;
}

/*
 * Waits, at most 100 ms, for the record of a commit to be adopted; returns 0
 * or the errno, and the adoption's time when adopted_ns is named.
 */
static int
probe_wait(
	struct probe_state *state,
	uint64_t sequence,
	uint64_t *adopted_ns)
{
	struct gpu_display_wait wait;
	int status;

	/* The lease's record, waited for. */
	memset(&wait, 0, sizeof(wait));
	wait.version = GPU_ABI_VERSION;
	wait.size = sizeof(wait);
	wait.lease = state->lease;
	wait.sequence = sequence;
	wait.timeout_ns = 100000000U;
	status = ioctl(state->fd, GPU_DISPLAY_WAIT, &wait);
	if (status != 0)
		return errno;

	/* The time the hardware took the record. */
	if (adopted_ns != NULL)
		*adopted_ns = wait.present_time_ns;

	/* Succeeded: the record is shown. */
	return 0;
}

/* Runs the shown cases and the refused shapes. */
static void
probe_cases(
	struct probe_state *state)
{
	struct gpu_display_commit commit;
	uint64_t start;
	uint64_t elapsed;
	unsigned turn;
	unsigned adopted;
	unsigned applied;
	int error;

	/* 1. The primary alone, waited for. */
	memset(&commit, 0, sizeof(commit));
	commit.flags = GPU_DISPLAY_COMMIT_WAIT;
	probe_plane(state, &commit.planes[0], 0U, &state->primaries[0], GPU_DISPLAY_PLANE_SHOWN);
	error = probe_commit(state, &commit, 1U);
	probe_check(error == 0, "1 primary alone", error, (long long)commit.sequence);
	probe_sleep_ms(state->hold_ms);

	/* 2. The picture below the primary, in the hole, waited for. */
	memset(&commit, 0, sizeof(commit));
	commit.flags = GPU_DISPLAY_COMMIT_WAIT;
	probe_plane(state, &commit.planes[0], 0U, NULL, GPU_DISPLAY_PLANE_SHOWN);
	probe_plane(state, &commit.planes[1], 1U, &state->pictures[0], GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
	error = probe_commit(state, &commit, 2U);
	probe_check(error == 0 && commit.planes[1].result == GPU_DISPLAY_PLANE_APPLIED, "2 picture below, in the hole", error, (long long)commit.planes[1].result);
	printf("PLANE look: the bars and the ramp in the hole, the red block at its top left, the band over the ramp, the white frame around\n");
	fflush(stdout);
	probe_sleep_ms(state->hold_ms);

	/* 3. Sixty refreshes of the picture alone, the two pictures in turn, each waited for. */
	adopted = 0;
	applied = 0;
	start = probe_now_us();
	for (turn = 0; turn < PROBE_TURNS; turn++) {
		/* The other picture, below. */
		memset(&commit, 0, sizeof(commit));
		probe_plane(state, &commit.planes[0], 1U, &state->pictures[(turn + 1U) % 2U], GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
		error = probe_commit(state, &commit, 1U);
		if (error != 0)
			break;
		if (commit.planes[0].result == GPU_DISPLAY_PLANE_APPLIED)
			applied++;
		error = probe_wait(state, commit.sequence, NULL);
		if (error == 0)
			adopted++;
	}
	elapsed = probe_now_us() - start;
	probe_check(applied == PROBE_TURNS && adopted == PROBE_TURNS, "3 sixty pictures in turn, each adopted", (long long)applied, (long long)adopted);
	printf("PLANE turn pictures: %u in %llu us, %llu us each\n", PROBE_TURNS, (unsigned long long)elapsed, (unsigned long long)(elapsed / PROBE_TURNS));

	/* 4. Sixty refreshes of the primary alone, the two primaries in turn, the picture kept below. */
	adopted = 0;
	applied = 0;
	start = probe_now_us();
	for (turn = 0; turn < PROBE_TURNS; turn++) {
		/* The other primary. */
		memset(&commit, 0, sizeof(commit));
		probe_plane(state, &commit.planes[0], 0U, &state->primaries[(turn + 1U) % 2U], GPU_DISPLAY_PLANE_SHOWN);
		error = probe_commit(state, &commit, 1U);
		if (error != 0)
			break;
		if (commit.planes[0].result == GPU_DISPLAY_PLANE_APPLIED)
			applied++;
		error = probe_wait(state, commit.sequence, NULL);
		if (error == 0)
			adopted++;
	}
	elapsed = probe_now_us() - start;
	probe_check(applied == PROBE_TURNS && adopted == PROBE_TURNS, "4 sixty primaries in turn over the picture, each adopted", (long long)applied, (long long)adopted);
	printf("PLANE turn primaries: %u in %llu us, %llu us each\n", PROBE_TURNS, (unsigned long long)elapsed, (unsigned long long)(elapsed / PROBE_TURNS));
	printf("PLANE look: the picture still in the hole after the primaries turned\n");
	fflush(stdout);
	probe_sleep_ms(state->hold_ms);

	/* 5. The picture above the primary: over the band and the white frame's inner edge. */
	memset(&commit, 0, sizeof(commit));
	commit.flags = GPU_DISPLAY_COMMIT_WAIT;
	probe_plane(state, &commit.planes[0], 0U, NULL, GPU_DISPLAY_PLANE_SHOWN);
	probe_plane(state, &commit.planes[1], 1U, &state->pictures[0], GPU_DISPLAY_PLANE_SHOWN);
	error = probe_commit(state, &commit, 2U);
	probe_check(error == 0 && commit.planes[1].result == GPU_DISPLAY_PLANE_APPLIED, "5 picture above the primary", error, (long long)commit.planes[1].result);
	printf("PLANE look: the picture with no band over it\n");
	fflush(stdout);
	probe_sleep_ms(state->hold_ms);

	/* 6. The refused shapes, then a row of 8160 bytes shown. */
	probe_refused(state);

	/* 7. The picture hidden, the primary alone again. */
	memset(&commit, 0, sizeof(commit));
	commit.flags = GPU_DISPLAY_COMMIT_WAIT;
	probe_plane(state, &commit.planes[0], 0U, NULL, GPU_DISPLAY_PLANE_SHOWN);
	probe_plane(state, &commit.planes[1], 1U, NULL, 0U);
	error = probe_commit(state, &commit, 2U);
	probe_check(error == 0, "7 picture hidden", error, (long long)commit.planes[1].result);
	probe_sleep_ms(state->hold_ms / 2U);
}

/*
 * Commits the shapes the display refuses, each of which changes nothing,
 * then a picture of 8160-byte rows, which it shows.
 */
static void
probe_refused(
	struct probe_state *state)
{
	struct gpu_display_commit commit;
	int error;

	/* The second overlay has no split pixel memory for NV12. */
	memset(&commit, 0, sizeof(commit));
	probe_plane(state, &commit.planes[0], 2U, &state->pictures[0], GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
	error = probe_commit(state, &commit, 1U);
	probe_check(error == EINVAL, "6 refused: NV12 on the second overlay", error, EINVAL);

	/* A source starting on an odd column. */
	memset(&commit, 0, sizeof(commit));
	probe_plane(state, &commit.planes[0], 1U, &state->pictures[0], GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
	commit.planes[0].src_x = 1U;
	commit.planes[0].src_width = PROBE_HOLE_W - 2U;
	commit.planes[0].dst_width = PROBE_HOLE_W - 2U;
	error = probe_commit(state, &commit, 1U);
	probe_check(error == EINVAL, "6 refused: an odd source column", error, EINVAL);

	/* A scaled RGB32 image: no plane of the lists scales it. */
	memset(&commit, 0, sizeof(commit));
	probe_plane(state, &commit.planes[0], 1U, &state->primaries[1], GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
	commit.planes[0].dst_width = PROBE_HOLE_W / 2U;
	commit.planes[0].dst_height = PROBE_HOLE_H / 2U;
	error = probe_commit(state, &commit, 1U);
	probe_check(error == ENOSPC, "6 refused: a scaled RGB32 image", error, ENOSPC);

	/* A picture shrunk to a seventeenth, past what the trapezoid goes. */
	memset(&commit, 0, sizeof(commit));
	probe_plane(state, &commit.planes[0], 1U, &state->pictures[0], GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
	commit.planes[0].dst_width = PROBE_HOLE_W / 17U;
	commit.planes[0].dst_height = PROBE_HOLE_H / 17U;
	error = probe_commit(state, &commit, 1U);
	probe_check(error == ENOSPC, "6 refused: a picture shrunk to a seventeenth", error, ENOSPC);

	/* Rows of 8192 bytes, past the split pixel memory. */
	memset(&commit, 0, sizeof(commit));
	probe_plane(state, &commit.planes[0], 1U, &state->widest, GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
	error = probe_commit(state, &commit, 1U);
	probe_check(error == EINVAL, "6 refused: 8192-byte rows", error, EINVAL);

	/* A source under 16 pixels. */
	memset(&commit, 0, sizeof(commit));
	probe_plane(state, &commit.planes[0], 1U, &state->pictures[0], GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
	commit.planes[0].src_width = 8U;
	commit.planes[0].src_height = 8U;
	commit.planes[0].dst_width = 8U;
	commit.planes[0].dst_height = 8U;
	error = probe_commit(state, &commit, 1U);
	probe_check(error == EINVAL, "6 refused: an 8x8 source", error, EINVAL);

	/* NV12 on the primary. */
	memset(&commit, 0, sizeof(commit));
	probe_plane(state, &commit.planes[0], 0U, &state->pictures[0], GPU_DISPLAY_PLANE_SHOWN);
	commit.planes[0].src_width = PROBE_HOLE_W;
	commit.planes[0].src_height = PROBE_HOLE_H;
	error = probe_commit(state, &commit, 1U);
	probe_check(error == EINVAL, "6 refused: NV12 on the primary", error, EINVAL);

	/* Rows of 8160 bytes: shown below, in the hole. */
	memset(&commit, 0, sizeof(commit));
	commit.flags = GPU_DISPLAY_COMMIT_WAIT;
	probe_plane(state, &commit.planes[0], 0U, NULL, GPU_DISPLAY_PLANE_SHOWN);
	probe_plane(state, &commit.planes[1], 1U, &state->wide, GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
	error = probe_commit(state, &commit, 2U);
	probe_check(error == 0 && commit.planes[1].result == GPU_DISPLAY_PLANE_APPLIED, "6 shown: 8160-byte rows below", error, (long long)commit.planes[1].result);
	printf("PLANE look: the same card as case 2 (its rows 8160 bytes apart)\n");
	fflush(stdout);
	probe_sleep_ms(state->hold_ms);
}

/*
 * Reads the measurement's shape, SWxSH:DWxDH+X+Y, into the source size and
 * the hole; returns 0 or EINVAL.
 */
static int
probe_shape(
	struct probe_state *state,
	const char *text)
{
	const char *cursor;
	int error;

	/* The source, the destination, then its place. */
	cursor = text;
	error = probe_number(&cursor, 'x', &state->source_width);
	if (error == 0)
		error = probe_number(&cursor, ':', &state->source_height);
	if (error == 0)
		error = probe_number(&cursor, 'x', &state->hole_width);
	if (error == 0)
		error = probe_number(&cursor, '+', &state->hole_height);
	if (error == 0)
		error = probe_number(&cursor, '+', &state->hole_x);
	if (error == 0)
		error = probe_number(&cursor, '\0', &state->hole_y);
	if (error != 0)
		return error;

	/* An NV12 picture's size is even, and neither side is empty. */
	if ((state->source_width & 1U) != 0U || (state->source_height & 1U) != 0U)
		return EINVAL;
	if (state->source_width == 0U || state->source_height == 0U)
		return EINVAL;
	if (state->hole_width == 0U || state->hole_height == 0U)
		return EINVAL;

	/* Succeeded: the shape is read. */
	return 0;
}

/* Reads one number ending at a character, moving past it; returns 0 or EINVAL. */
static int
probe_number(
	const char **text,
	char end,
	uint32_t *number)
{
	char *stop;
	unsigned long value;

	/* The digits, ending where the shape says. */
	value = strtoul(*text, &stop, 10);
	if (stop == *text || *stop != end || value > 65535UL)
		return EINVAL;

	/* Succeeded: past the end character, or at the string's end. */
	*number = (uint32_t)value;
	*text = stop;
	if (end != '\0')
		(*text)++;
	return 0;
}

/*
 * Runs the scaled measurement: shows the primary and the picture, lets
 * them settle, has the kernel measure, shows the pictures in turn, has it
 * measure again and hides the picture, with the load processes running
 * throughout.
 */
static void
probe_scale(
	struct probe_state *state)
{
	struct gpu_display_commit commit;
	struct probe_load *load;
	pid_t children[PROBE_LOADS_MAX];
	uint32_t count;
	unsigned loads;
	int error;

	/* The images of the page and of the card. */
	error = probe_scale_images(state);
	probe_check(error == 0, "scale: images", error, 0);
	if (error != 0)
		return;

	/* The word and the counts the load processes share with this one. */
	load = mmap(NULL, sizeof(*load), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (load == MAP_FAILED) {
		probe_check(0, "scale: shared memory for the loads", errno, 0);
		return;
	}
	loads = probe_load_start(state, load, children);
	probe_check(loads == state->loads, "scale: load processes", (long long)loads, (long long)state->loads);

	/* The primary with its hole, and the picture below it, waited for. */
	memset(&commit, 0, sizeof(commit));
	commit.flags = GPU_DISPLAY_COMMIT_WAIT;
	probe_plane(state, &commit.planes[0], 0U, &state->primaries[0], GPU_DISPLAY_PLANE_SHOWN);
	count = 1U;
	if (state->picture) {
		probe_plane(state, &commit.planes[1], 1U, &state->pictures[0], GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
		count = 2U;
	}
	error = probe_commit(state, &commit, count);
	if (error != 0) {
		printf("SCALE error show errno=%d\n", error);
		probe_check(0, "scale: shown", error, 0);
		probe_load_stop(load, children, loads);
		return;
	}
	probe_sleep_ms(PROBE_SETTLE_MS);

	/* The first measurement, the turns, then the second measurement. */
	probe_scale_measure(state);
	probe_scale_turns(state, load);
	probe_scale_measure(state);

	/* The picture hidden, the primary kept. */
	if (state->picture) {
		memset(&commit, 0, sizeof(commit));
		commit.flags = GPU_DISPLAY_COMMIT_WAIT;
		probe_plane(state, &commit.planes[0], 0U, NULL, GPU_DISPLAY_PLANE_SHOWN);
		probe_plane(state, &commit.planes[1], 1U, NULL, 0U);
		error = probe_commit(state, &commit, 2U);
		if (error != 0)
			printf("SCALE error hide errno=%d\n", error);
		probe_check(error == 0, "scale: picture hidden", error, 0);
	}

	/* The loads end. */
	probe_load_stop(load, children, loads);
}

/* Makes the two primaries and, when shown, the two pictures of the same card. */
static int
probe_scale_images(
	struct probe_state *state)
{
	uint32_t band;
	int error;

	/* The band three quarters down the hole, in two primaries alike. */
	band = state->hole_y + state->hole_height * 3U / 4U;
	error = probe_primary(state, band, &state->primaries[0]);
	if (error != 0)
		return error;
	error = probe_primary(state, band, &state->primaries[1]);
	if (error != 0)
		return error;

	/* The primary alone needs no picture. */
	if (!state->picture)
		return 0;

	/* Two pictures of one card, so that showing them in turn does not flicker. */
	error = probe_picture(state, state->source_width, 0, &state->pictures[0]);
	if (error != 0)
		return error;
	error = probe_picture(state, state->source_width, 0, &state->pictures[1]);
	if (error != 0)
		return error;

	/* Succeeded: the images hold their pixels. */
	return 0;
}

/* Sends a commit that records nothing new (the primary kept), which a kernel built for it measures at. */
static void
probe_scale_measure(
	struct probe_state *state)
{
	struct gpu_display_commit commit;
	int error;

	/* The primary as it is, waited for. */
	memset(&commit, 0, sizeof(commit));
	commit.flags = GPU_DISPLAY_COMMIT_WAIT;
	probe_plane(state, &commit.planes[0], 0U, NULL, GPU_DISPLAY_PLANE_SHOWN);
	error = probe_commit(state, &commit, 1U);
	if (error != 0)
		printf("SCALE error measure errno=%d\n", error);
	probe_check(error == 0, "scale: measurement commit", error, 0);
}

/*
 * Shows the pictures (or, without a picture, the primaries) in turn for the
 * measurement's length, each waited for, and prints the SCALE line.
 */
static void
probe_scale_turns(
	struct probe_state *state,
	struct probe_load *load)
{
	struct gpu_display_commit commit;
	uint64_t period_us;
	uint64_t start;
	uint64_t end;
	uint64_t elapsed;
	uint64_t copied;
	uint64_t previous;
	uint64_t adopted_ns;
	uint64_t interval;
	uint64_t sum;
	uint64_t longest;
	unsigned intervals;
	unsigned missed;
	unsigned turns;
	unsigned applied;
	unsigned adopted;
	uint32_t result;
	int error;

	/* One refresh in microseconds, from the mode's rate. */
	period_us = 0U;
	if (state->info.refresh_millihz != 0U)
		period_us = 1000000000ULL / state->info.refresh_millihz;

	/* Turns until the time is up, each adoption's time against the last one's. */
	previous = 0U;
	sum = 0U;
	longest = 0U;
	intervals = 0U;
	missed = 0U;
	turns = 0U;
	applied = 0U;
	adopted = 0U;
	copied = probe_load_bytes(load);
	start = probe_now_us();
	end = start + (uint64_t)state->seconds * 1000000U;
	while (probe_now_us() < end) {
		/* The other picture below the hole, or the other primary. */
		memset(&commit, 0, sizeof(commit));
		if (state->picture) {
			probe_plane(state, &commit.planes[0], 1U, &state->pictures[(turns + 1U) % 2U], GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
		} else {
			probe_plane(state, &commit.planes[0], 0U, &state->primaries[(turns + 1U) % 2U], GPU_DISPLAY_PLANE_SHOWN);
		}
		error = probe_commit(state, &commit, 1U);
		if (error != 0) {
			printf("SCALE error turn errno=%d\n", error);
			break;
		}
		turns++;
		result = commit.planes[0].result;
		if (result == GPU_DISPLAY_PLANE_APPLIED)
			applied++;

		/* The adoption; a record not adopted leaves no interval. */
		adopted_ns = 0U;
		error = probe_wait(state, commit.sequence, &adopted_ns);
		if (error != 0) {
			printf("SCALE error wait errno=%d\n", error);
			previous = 0U;
			continue;
		}
		adopted++;
		if (previous != 0U) {
			interval = (adopted_ns - previous) / 1000U;
			sum += interval;
			intervals++;
			if (interval > longest)
				longest = interval;
			if (period_us != 0U && interval * 2U > period_us * 3U)
				missed++;
		}
		previous = adopted_ns;
	}
	elapsed = probe_now_us() - start;
	copied = probe_load_bytes(load) - copied;

	/* The line, at once. */
	printf("SCALE %ux%u %ux%u+%u+%u load=%u turns=%u applied=%u adopted=%u mean_us=%llu max_us=%llu missed=%u copied_MiBps=%llu\n",
	       (unsigned)state->source_width, (unsigned)state->source_height,
	       (unsigned)state->hole_width, (unsigned)state->hole_height, (unsigned)state->hole_x, (unsigned)state->hole_y,
	       state->loads, turns, applied, adopted,
	       (unsigned long long)(intervals == 0U ? 0U : sum / intervals), (unsigned long long)longest, missed,
	       (unsigned long long)(elapsed == 0U ? 0U : (copied / 1024U / 1024U) * 1000000U / elapsed));
	fflush(stdout);
}

/* Starts the load processes and returns how many run. */
static unsigned
probe_load_start(
	struct probe_state *state,
	struct probe_load *load,
	pid_t *children)
{
	uint64_t deadline;
	unsigned index;
	pid_t child;

	/* Each ends by itself past this time, should the parent be gone. */
	deadline = probe_now_us() + (uint64_t)(state->seconds + PROBE_LOAD_SPARE_S) * 1000000U;

	/* The lines already printed are not to be printed again by a child. */
	fflush(stdout);
	for (index = 0; index < state->loads; index++) {
		/* One process a load. */
		child = fork();
		if (child < 0)
			break;
		if (child == 0)
			probe_load_run(load, index, deadline);
		children[index] = child;
	}

	/* Succeeded: the number that runs. */
	return index;
}

/* One load process: copies its memory until it is told to stop, then exits. */
static void
probe_load_run(
	struct probe_load *load,
	unsigned index,
	uint64_t deadline_us)
{
	static void *(*volatile copy)(void *, const void *, size_t) = memcpy;
	unsigned char *source;
	unsigned char *destination;
	uint64_t now;

	/* Two buffers, touched so that they have their pages. */
	source = malloc(PROBE_LOAD_BYTES);
	destination = malloc(PROBE_LOAD_BYTES);
	if (source == NULL || destination == NULL)
		_exit(1);
	memset(source, (int)(index + 1U), PROBE_LOAD_BYTES);
	memset(destination, 0, PROBE_LOAD_BYTES);

	/* Copies, counting, until the stop word or the deadline. */
	while (load->stop == 0U) {
		/* Through a volatile pointer, so that the copy is not removed. */
		(void)copy(destination, source, PROBE_LOAD_BYTES);
		load->bytes[index] += PROBE_LOAD_BYTES;
		now = probe_now_us();
		if (now > deadline_us)
			break;
	}

	/* The buffers go with the process. */
	_exit(0);
}

/* Stops the load processes and waits for each; a failed one is a failed check. */
static void
probe_load_stop(
	struct probe_load *load,
	const pid_t *children,
	unsigned count)
{
	unsigned index;
	pid_t waited;
	int status;

	/* The word they watch. */
	load->stop = 1U;

	/* Each one that was started. */
	for (index = 0; index < count; index++) {
		status = 0;
		waited = waitpid(children[index], &status, 0);
		probe_check(waited == children[index] && WIFEXITED(status) && WEXITSTATUS(status) == 0,
			    "scale: a load process ended well", (long long)index, (long long)status);
	}
}

/* The bytes all the load processes have copied. */
static uint64_t
probe_load_bytes(
	const struct probe_load *load)
{
	uint64_t total;
	unsigned index;

	/* One slot a process; the unused ones stay zero. */
	total = 0U;
	for (index = 0; index < PROBE_LOADS_MAX; index++)
		total += load->bytes[index];

	/* Succeeded: the sum. */
	return total;
}

/* Prints the pictures' names and what to look for. */
static void
probe_list_views(
	void)
{
	unsigned index;

	/* One line a picture. */
	for (index = 0; index < sizeof(probe_views) / sizeof(probe_views[0]); index++)
		printf("%s: %s\n", probe_views[index].name, probe_views[index].look);
}

/*
 * Shows the pictures one after another (or the one named), each until a
 * line on standard input, or its hold time, moves on.
 */
static void
probe_show_views(
	struct probe_state *state)
{
	struct probe_image pages[2];
	struct probe_frame frames[PROBE_FRAMES];
	const struct probe_view *view;
	unsigned count;
	unsigned index;
	unsigned shown;
	int error;

	/* Two primaries as large as the output, written in turn while the other shows. */
	count = sizeof(probe_views) / sizeof(probe_views[0]);
	memset(pages, 0, sizeof(pages));
	error = probe_create(state, state->info.current_width, state->info.current_height, state->info.current_width * 4U, GPU_PIXEL_BGRA8888, &pages[0]);
	if (error == 0)
		error = probe_create(state, state->info.current_width, state->info.current_height, state->info.current_width * 4U, GPU_PIXEL_BGRA8888, &pages[1]);
	probe_check(error == 0, "pictures: primaries", error, 0);
	if (error != 0)
		return;

	/* The first picture, or the one named. */
	index = 0;
	if (state->only != NULL) {
		error = probe_view_named(state->only, &index);
		probe_check(error == 0, "pictures: the name", error, 0);
		if (error != 0)
			return;
	}

	/* Picture after picture, until past the last one or asked to end. */
	shown = 0;
	while (index < count) {
		/* Its name and what to look for, then the picture itself. */
		view = &probe_views[index];
		printf("PICTURE %u/%u %s: %s\n", index + 1U, count, view->name, view->look);
		fflush(stdout);
		error = probe_view_show(state, view, &pages[shown % 2U], frames);
		probe_check(error == 0, "picture shown", error, (long long)index);
		shown++;
		if (error != 0) {
			probe_view_hide(state, frames);
			return;
		}

		/* Animates until moved on, then hides the picture; one picture alone ends here. */
		error = probe_view_wait(state, view, frames, &index);
		probe_view_hide(state, frames);
		if (error != 0 || state->only != NULL)
			break;
	}
}

/* Finds a picture by its name; returns 0 or ENOENT. */
static int
probe_view_named(
	const char *name,
	unsigned *index)
{
	unsigned each;

	/* The first picture of that name. */
	for (each = 0; each < sizeof(probe_views) / sizeof(probe_views[0]); each++) {
		/* A match names it. */
		if (strcmp(probe_views[each].name, name) == 0) {
			*index = each;
			return 0;
		}
	}

	/* No picture has the name. */
	return ENOENT;
}

/* Draws the primary and the frames of one picture and shows the first one. */
static int
probe_view_show(
	struct probe_state *state,
	const struct probe_view *view,
	struct probe_image *page,
	struct probe_frame *frames)
{
	int error;

	/* The primary with its frame, swatches and band, then the card's frames. */
	memset(frames, 0, sizeof(struct probe_frame) * PROBE_FRAMES);
	error = probe_view_page(state, view, page);
	if (error != 0)
		return error;
	error = probe_view_frames(state, view, frames);
	if (error != 0)
		return error;

	/* Both together, waited for. */
	error = probe_view_commit(state, view, page, frames[0].scanout);
	if (error != 0)
		return error;

	/* Once more with no new image: a kernel that measures the planes' timing does so then. */
	error = probe_view_commit(state, view, NULL, 0U);
	if (error != 0)
		return error;

	/* Succeeded: the picture is on the screen. */
	return 0;
}

/* Hides the overlay, keeping the primary, and lets the frames go. */
static void
probe_view_hide(
	struct probe_state *state,
	struct probe_frame *frames)
{
	struct gpu_display_commit commit;
	unsigned frame;
	int error;

	/* The primary as it is and no overlay, waited for, so that no frame is scanned out. */
	memset(&commit, 0, sizeof(commit));
	commit.flags = GPU_DISPLAY_COMMIT_WAIT;
	probe_plane(state, &commit.planes[0], 0U, NULL, GPU_DISPLAY_PLANE_SHOWN);
	probe_plane(state, &commit.planes[1], 1U, NULL, 0U);
	error = probe_commit(state, &commit, 2U);
	if (error != 0)
		printf("PICTURE error hide errno=%d\n", error);

	/* Each frame's import and blob. */
	for (frame = 0; frame < PROBE_FRAMES; frame++) {
		probe_destroy(state, frames[frame].scanout);
		probe_destroy(state, frames[frame].blob);
		frames[frame].scanout = 0;
		frames[frame].blob = 0;
	}
}

/*
 * Draws a picture's primary: the slate output with the white frame around
 * the destination, the hole, the RGB swatches just below the card's bars, a
 * half-white band under them and, for the patches picture, half-clear red
 * and green over the lower part.
 */
static int
probe_view_page(
	struct probe_state *state,
	const struct probe_view *view,
	struct probe_image *page)
{
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t colour;
	uint32_t x;
	uint32_t y;
	uint32_t column;
	uint32_t row;
	int error;

	/* Each pixel: slate, the frame, or inside the hole what covers the card there. */
	width = state->info.current_width;
	height = state->info.current_height;
	pixels = malloc((size_t)width * height * 4U);
	if (pixels == NULL)
		return ENOMEM;
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			/* The frame just outside the destination, on the slate. */
			colour = PROBE_SLATE;
			if (x + 4U >= view->dst_x && x < view->dst_x + view->dst_width + 4U &&
			    y + 4U >= view->dst_y && y < view->dst_y + view->dst_height + 4U)
				colour = PROBE_WHITE;
			if (x >= view->dst_x && x < view->dst_x + view->dst_width &&
			    y >= view->dst_y && y < view->dst_y + view->dst_height) {
				/* In the hole, in sixteenths of its height. */
				colour = 0U;
				column = (x - view->dst_x) * 8U / view->dst_width;
				row = (y - view->dst_y) * 16U / view->dst_height;
				if (row == 7U || row == 8U)
					colour = probe_swatches[column];
				if (row == 9U)
					colour = PROBE_BAND;
				if (view->band2 && row >= 10U && row < 13U && column >= 1U && column < 3U)
					colour = 0x80800000U;
				if (view->band2 && row >= 10U && row < 13U && column >= 5U && column < 7U)
					colour = 0x80008000U;
			}
			pixels[(size_t)y * width + x] = colour;
		}
	}
	error = probe_write(state, page->handle, (const unsigned char *)pixels, (uint64_t)width * height * 4U);
	free(pixels);
	if (error != 0)
		return error;

	/* Succeeded: the primary holds its picture. */
	return 0;
}

/* Makes the frames of a picture: each blob written with the card and imported for scanout. */
static int
probe_view_frames(
	struct probe_state *state,
	const struct probe_view *view,
	struct probe_frame *frames)
{
	unsigned char *data;
	uint64_t bytes;
	unsigned frame;
	int error;

	/* The bytes of one buffer: the Y rows, any gap, the CbCr rows, on whole pages. */
	bytes = (uint64_t)view->chroma_offset + (uint64_t)view->pitch * (view->height / 2U);
	bytes = (bytes + 4095U) & ~(uint64_t)4095U;
	data = calloc(1U, (size_t)bytes);
	if (data == NULL)
		return ENOMEM;

	/* Each frame: a shareable blob, the card with its line, the scanout import. */
	error = 0;
	for (frame = 0; frame < PROBE_FRAMES && error == 0; frame++) {
		error = probe_blob(state, bytes, GPU_BLOB_MAPPABLE | GPU_BLOB_SHAREABLE, &frames[frame].blob);
		if (error != 0)
			break;
		probe_card(data, view, frame);
		error = probe_write_picture(state, frames[frame].blob, data, bytes);
		if (error == 0)
			error = probe_export(state, view, frames[frame].blob, bytes, &frames[frame].scanout);
	}
	free(data);
	if (error != 0)
		return error;

	/* Succeeded: the frames are ready. */
	return 0;
}

/* Fills a buffer with a picture's card (and pink outside the source rectangle) with the line of a frame. */
static void
probe_card(
	unsigned char *data,
	const struct probe_view *view,
	unsigned frame)
{
	unsigned char sample[3];
	uint32_t x;
	uint32_t y;

	/* The whole buffer pink, gap and pitch padding included. */
	memset(data, 78, view->chroma_offset);
	for (y = 0U; y < view->height / 2U; y++) {
		for (x = 0U; x + 1U < view->pitch; x += 2U) {
			data[view->chroma_offset + (size_t)y * view->pitch + x] = 214U;
			data[view->chroma_offset + (size_t)y * view->pitch + x + 1U] = 230U;
		}
	}

	/* The card inside the source rectangle: a Y sample a pixel, a CbCr pair a 2x2 block. */
	for (y = 0U; y < view->src_height; y++) {
		for (x = 0U; x < view->src_width; x++) {
			probe_card_sample(view, x, y, frame, sample);
			data[(size_t)(view->src_y + y) * view->pitch + view->src_x + x] = sample[0];
			if ((x & 1U) == 0U && (y & 1U) == 0U) {
				data[view->chroma_offset + (size_t)((view->src_y + y) / 2U) * view->pitch + view->src_x + x] = sample[1];
				data[view->chroma_offset + (size_t)((view->src_y + y) / 2U) * view->pitch + view->src_x + x + 1U] = sample[2];
			}
		}
	}
}

/*
 * The card's sample at a place of the source rectangle: the colour bars in
 * the upper part, the 1-pixel patterns (vertical lines, horizontal lines, a
 * checker), the moving line below them, the corner marks and the white and
 * black ring at the edge.
 */
static void
probe_card_sample(
	const struct probe_view *view,
	uint32_t x,
	uint32_t y,
	unsigned frame,
	unsigned char *sample)
{
	uint32_t width;
	uint32_t height;
	uint32_t bar;
	uint32_t row;
	uint32_t third;
	uint32_t line;
	uint32_t edge;
	uint32_t bit;

	/* Mid grey, neutral chroma. */
	width = view->src_width;
	height = view->src_height;
	sample[0] = 96U;
	sample[1] = 128U;
	sample[2] = 128U;

	/* The bars in the sixteenths 1 to 6, the swatches' columns. */
	row = y * 16U / height;
	if (row >= 1U && row < 7U) {
		bar = x * 8U / width;
		sample[0] = probe_bars[bar][0];
		sample[1] = probe_bars[bar][1];
		sample[2] = probe_bars[bar][2];
	}

	/* The 1-pixel patterns in the sixteenths 10 to 12, one kind a third. */
	if (row >= 10U && row < 13U) {
		third = x * 3U / width;
		bit = x & 1U;
		if (third == 1U)
			bit = y & 1U;
		if (third == 2U)
			bit = (x ^ y) & 1U;
		sample[0] = 16U;
		if (bit != 0U)
			sample[0] = 235U;
	}

	/* The moving line in the sixteenths 13 and 14. */
	line = width / 16U + frame * (width / PROBE_FRAMES);
	if (row >= 13U && row < 15U && x >= line && x < line + 8U)
		sample[0] = 235U;

	/* The corner marks: red, green, blue and white. */
	if (x < PROBE_MARK && y < PROBE_MARK) {
		sample[0] = 63U;
		sample[1] = 102U;
		sample[2] = 240U;
	} else if (x >= width - PROBE_MARK && y < PROBE_MARK) {
		sample[0] = 173U;
		sample[1] = 42U;
		sample[2] = 26U;
	} else if (x < PROBE_MARK && y >= height - PROBE_MARK) {
		sample[0] = 32U;
		sample[1] = 240U;
		sample[2] = 118U;
	} else if (x >= width - PROBE_MARK && y >= height - PROBE_MARK) {
		sample[0] = 235U;
		sample[1] = 128U;
		sample[2] = 128U;
	}

	/* The ring: the outermost pixel white, the next one black. */
	edge = x;
	if (y < edge)
		edge = y;
	if (width - 1U - x < edge)
		edge = width - 1U - x;
	if (height - 1U - y < edge)
		edge = height - 1U - y;
	if (edge == 0U)
		sample[0] = 235U;
	if (edge == 1U)
		sample[0] = 16U;
}

/* Exports a blob as a linear NV12 picture (BT.709, limited) and imports it for scanout. */
static int
probe_export(
	struct probe_state *state,
	const struct probe_view *view,
	uint64_t blob,
	uint64_t bytes,
	uint64_t *scanout)
{
	struct gpu_resource_export export_request;
	struct gpu_resource_import import_request;
	int status;
	int error;

	/* The capability carrying the picture's description. */
	memset(&export_request, 0, sizeof(export_request));
	export_request.version = GPU_ABI_VERSION;
	export_request.size = sizeof(export_request);
	export_request.handle = blob;
	export_request.flags = GPU_HANDLE_CLOEXEC;
	export_request.fd = -1;
	export_request.image.version = GPU_ABI_VERSION;
	export_request.image.size = sizeof(export_request.image);
	export_request.image.width = view->width;
	export_request.image.height = view->height;
	export_request.image.format = GPU_PIXEL_NV12;
	export_request.image.stride = view->pitch;
	export_request.image.allocation_bytes = bytes;
	export_request.image.usage = 1U;
	export_request.image.tiling = GPU_IMAGE_LINEAR;
	export_request.image.layout_parameter = (view->chroma_offset >> GPU_IMAGE_NV12_UV_OFFSET_SHIFT) |
	    (GPU_IMAGE_NV12_BT709 << GPU_IMAGE_NV12_COLORSPACE_SHIFT);
	status = ioctl(state->fd, GPU_RESOURCE_EXPORT, &export_request);
	if (status != 0)
		return errno;

	/* The import the display shows. */
	memset(&import_request, 0, sizeof(import_request));
	import_request.version = GPU_ABI_VERSION;
	import_request.size = sizeof(import_request);
	import_request.fd = export_request.fd;
	import_request.flags = GPU_IMPORT_SCANOUT;
	status = ioctl(state->fd, GPU_RESOURCE_IMPORT, &import_request);
	error = errno;
	close(export_request.fd);
	if (status != 0)
		return error;

	/* Succeeded: the imported handle. */
	*scanout = import_request.handle;
	return 0;
}

/* Gives back one resource of the node (none for 0). */
static void
probe_destroy(
	struct probe_state *state,
	uint64_t handle)
{
	struct gpu_resource_destroy destroy;
	int status;

	/* Nothing was made. */
	if (handle == 0U)
		return;

	/* The handle goes. */
	memset(&destroy, 0, sizeof(destroy));
	destroy.version = GPU_ABI_VERSION;
	destroy.size = sizeof(destroy);
	destroy.handle = handle;
	status = ioctl(state->fd, GPU_RESOURCE_DESTROY, &destroy);
	if (status != 0)
		printf("PICTURE error destroy errno=%d\n", errno);
}

/*
 * Shows one frame of a picture below the primary (and the primary's new
 * drawing when page is named); a zero scanout keeps the frame shown.
 */
static int
probe_view_commit(
	struct probe_state *state,
	const struct probe_view *view,
	const struct probe_image *page,
	uint64_t scanout)
{
	struct gpu_display_commit commit;
	struct gpu_display_plane_state *plane;
	const struct probe_image *shown;
	struct probe_image image;
	int error;

	/* The primary, with its new drawing when page is named. */
	memset(&commit, 0, sizeof(commit));
	commit.flags = GPU_DISPLAY_COMMIT_WAIT;
	probe_plane(state, &commit.planes[0], 0U, page, GPU_DISPLAY_PLANE_SHOWN);

	/* The frame below it, from the source rectangle to the destination. */
	memset(&image, 0, sizeof(image));
	image.handle = scanout;
	image.width = view->width;
	image.height = view->height;
	image.pitch = view->pitch;
	image.format = GPU_PIXEL_NV12;
	shown = &image;
	if (scanout == 0U)
		shown = NULL;
	plane = &commit.planes[1];
	probe_plane(state, plane, 1U, shown, GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
	plane->src_x = view->src_x;
	plane->src_y = view->src_y;
	plane->src_width = view->src_width;
	plane->src_height = view->src_height;
	plane->dst_x = view->dst_x;
	plane->dst_y = view->dst_y;
	plane->dst_width = view->dst_width;
	plane->dst_height = view->dst_height;

	/* Both at once. */
	error = probe_commit(state, &commit, 2U);
	if (error != 0)
		printf("PICTURE error commit errno=%d\n", error);

	/* Succeeded or refused, as the commit answered. */
	return error;
}

/*
 * Turns the frames until a line or the hold time moves on, and sets the
 * next picture's index (past the last one to end); returns 0 or the errno
 * of a refused frame.
 */
static int
probe_view_wait(
	struct probe_state *state,
	const struct probe_view *view,
	const struct probe_frame *frames,
	unsigned *index)
{
	struct pollfd input;
	char line[64];
	unsigned count;
	unsigned frame;
	uint64_t start;
	uint64_t hold_us;
	ssize_t length;
	int ready;
	int error;

	/* The frames in turn until moved on. */
	count = sizeof(probe_views) / sizeof(probe_views[0]);
	start = probe_now_us();
	frame = 0;
	for (;;) {
		/* The hold time, when one was given or no more input comes. */
		hold_us = (uint64_t)state->hold_ms * 1000U;
		if (hold_us == 0U && state->input_ended)
			hold_us = (uint64_t)PROBE_EOF_HOLD_MS * 1000U;
		if (hold_us != 0U && probe_now_us() - start >= hold_us)
			break;

		/* A line, for at most one frame's time. */
		input.fd = 0;
		input.events = POLLIN;
		input.revents = 0;
		ready = 0;
		if (state->input_ended) {
			probe_sleep_ms(PROBE_FRAME_MS);
		} else {
			ready = poll(&input, 1U, (int)PROBE_FRAME_MS);
		}
		if (ready > 0) {
			length = read(0, line, sizeof(line) - 1U);
			if (length <= 0) {
				state->input_ended = 1;
				continue;
			}
			while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r'))
				length--;
			line[length] = '\0';

			/* "q" ends, "b" goes back, a name jumps, anything else goes on. */
			if (strcmp(line, "q") == 0) {
				*index = count;
				return 0;
			}
			if (strcmp(line, "b") == 0) {
				if (*index > 0U)
					(*index)--;
				return 0;
			}
			error = probe_view_named(line, index);
			if (error == 0)
				return 0;
			break;
		}

		/* The next frame. */
		frame = (frame + 1U) % PROBE_FRAMES;
		error = probe_view_commit(state, view, NULL, frames[frame].scanout);
		if (error != 0)
			return error;
	}

	/* Succeeded: on to the next picture. */
	(*index)++;
	return 0;
}

/* Sleeps for a number of milliseconds. */
static void
probe_sleep_ms(
	unsigned milliseconds)
{
	struct timespec pause;

	/* Seconds and the rest in nanoseconds. */
	pause.tv_sec = milliseconds / 1000U;
	pause.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	(void)nanosleep(&pause, NULL);
}

/* The monotonic time in microseconds. */
static uint64_t
probe_now_us(
	void)
{
	struct timespec now;

	/* The monotonic clock, which never jumps. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000U + (uint64_t)now.tv_nsec / 1000U;
}
