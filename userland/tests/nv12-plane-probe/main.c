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
 *      one, a row of 8192 bytes, a source under 16 pixels, NV12 on the
 *      primary; and a row of 8160 bytes, which is shown
 *   7. the picture hidden, the display released
 *
 * Each check is a line "PLANE ok|NG <what> (<values>)"; the last line is
 * "PLANE PASS" or "PLANE FAIL".  Each shown case holds the screen for
 * --hold-ms (default 3000) so that it can be looked at.
 *
 *   nv12-plane-probe [--node=/dev/gpuN] [--hold-ms=N]
 */

#include <uapi/gpu.h>
#include <uapi/gpu-display.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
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

/* The display, the lease, the plane serials and the images the cases use. */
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
};

/* The checks that failed. */
static int probe_failed;

static int probe_open(struct probe_state *state, const char *node);
static void probe_check(int passed, const char *what, long long first, long long second);
static int probe_create(struct probe_state *state, uint32_t width, uint32_t height, uint32_t pitch, uint32_t format, struct probe_image *image);
static int probe_write(struct probe_state *state, uint64_t handle, const unsigned char *data, uint64_t bytes);
static int probe_primary(struct probe_state *state, uint32_t band_y, struct probe_image *image);
static int probe_picture(struct probe_state *state, uint32_t pitch, int turned, struct probe_image *image);
static void probe_plane(struct probe_state *state, struct gpu_display_plane_state *plane, uint32_t index, const struct probe_image *image, uint32_t flags);
static int probe_commit(struct probe_state *state, struct gpu_display_commit *commit, uint32_t count);
static int probe_wait(struct probe_state *state, uint64_t sequence);
static void probe_cases(struct probe_state *state);
static void probe_refused(struct probe_state *state);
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

	/* The node and how long each case holds the screen. */
	memset(&state, 0, sizeof(state));
	node = NULL;
	state.hold_ms = 3000U;
	for (index = 1; index < (unsigned)argc; index++) {
		/* --node=PATH or --hold-ms=N. */
		if (strncmp(argv[index], "--node=", 7) == 0) {
			node = argv[index] + 7;
		} else if (strncmp(argv[index], "--hold-ms=", 10) == 0) {
			state.hold_ms = (unsigned)strtoul(argv[index] + 10, NULL, 10);
		} else {
			fprintf(stderr, "usage: nv12-plane-probe [--node=/dev/gpuN] [--hold-ms=N]\n");
			return 2;
		}
	}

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

	/* It has overlays and a mode at least as large as the hole and its frame. */
	if ((state->info.flags & GPU_DISPLAY_HAS_OVERLAYS) == 0U || state->info.plane_count < 3U)
		return ENOTSUP;
	if (state->info.current_width < PROBE_HOLE_X + PROBE_HOLE_W + 4U || state->info.current_height < PROBE_HOLE_Y + PROBE_HOLE_H + 4U)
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
	struct gpu_blob_create create;
	uint64_t bytes;
	int status;

	/* The rows, and an NV12 picture's CbCr rows after them, on whole pages. */
	bytes = (uint64_t)pitch * height;
	if (format == GPU_PIXEL_NV12)
		bytes += (uint64_t)pitch * (height / 2U);
	bytes = (bytes + 4095U) & ~(uint64_t)4095U;

	/* The storage. */
	memset(&create, 0, sizeof(create));
	create.version = GPU_ABI_VERSION;
	create.size = sizeof(create);
	create.bytes = bytes;
	create.flags = GPU_BLOB_MAPPABLE;
	status = ioctl(state->fd, GPU_BLOB_CREATE, &create);
	if (status != 0)
		return errno;

	/* Succeeded: the image's handle and layout. */
	image->handle = create.handle;
	image->width = width;
	image->height = height;
	image->pitch = pitch;
	image->format = format;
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
			if (x + 4U >= PROBE_HOLE_X && x < PROBE_HOLE_X + PROBE_HOLE_W + 4U &&
			    y + 4U >= PROBE_HOLE_Y && y < PROBE_HOLE_Y + PROBE_HOLE_H + 4U)
				colour = PROBE_WHITE;
			if (x >= PROBE_HOLE_X && x < PROBE_HOLE_X + PROBE_HOLE_W &&
			    y >= PROBE_HOLE_Y && y < PROBE_HOLE_Y + PROBE_HOLE_H) {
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
 * Makes a hole-sized NV12 picture with rows of a pitch: the colour bars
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
	uint32_t chroma;
	uint32_t bar;
	uint32_t x;
	uint32_t y;
	int error;

	/* The blob, the Y rows then the CbCr rows. */
	error = probe_create(state, PROBE_HOLE_W, PROBE_HOLE_H, pitch, GPU_PIXEL_NV12, image);
	if (error != 0)
		return error;
	chroma = pitch * PROBE_HOLE_H;
	bytes = (uint64_t)chroma + (uint64_t)pitch * (PROBE_HOLE_H / 2U);
	data = calloc(1U, (size_t)bytes);
	if (data == NULL)
		return ENOMEM;

	/* Each 2x2 block's samples: its Y four times, its Cb and Cr once. */
	for (y = 0U; y < PROBE_HOLE_H; y += 2U) {
		for (x = 0U; x < PROBE_HOLE_W; x += 2U) {
			/* The bars over the top two thirds, the ramp below. */
			bar = x * 8U / PROBE_HOLE_W;
			if (turned)
				bar = 7U - bar;
			sample[0] = probe_bars[bar][0];
			sample[1] = probe_bars[bar][1];
			sample[2] = probe_bars[bar][2];
			if (y >= PROBE_HOLE_H * 2U / 3U) {
				sample[0] = (unsigned char)(16U + x * 219U / PROBE_HOLE_W);
				sample[1] = 128U;
				sample[2] = 128U;
			}

			/* The red block, 128 pixels square, at the top left (top right turned). */
			if (y < 128U && ((!turned && x < 128U) || (turned && x >= PROBE_HOLE_W - 128U))) {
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
	error = probe_write(state, image->handle, data, bytes);
	free(data);
	if (error != 0)
		return error;

	/* Succeeded: the picture holds its card. */
	return 0;
}

/*
 * Fills one plane's state: shown with flags (and a new image when one is
 * named), the primary over the whole output, an overlay's picture at its
 * own size in the hole; hidden when flags is 0.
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
	plane->src_width = PROBE_HOLE_W;
	plane->src_height = PROBE_HOLE_H;
	plane->dst_x = PROBE_HOLE_X;
	plane->dst_y = PROBE_HOLE_Y;
	plane->dst_width = PROBE_HOLE_W;
	plane->dst_height = PROBE_HOLE_H;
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

/* Waits, at most 100 ms, for the record of a commit to be adopted; returns 0 or the errno. */
static int
probe_wait(
	struct probe_state *state,
	uint64_t sequence)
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
		error = probe_wait(state, commit.sequence);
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
		error = probe_wait(state, commit.sequence);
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

	/* A scaled picture: not yet. */
	memset(&commit, 0, sizeof(commit));
	probe_plane(state, &commit.planes[0], 1U, &state->pictures[0], GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_BELOW);
	commit.planes[0].dst_x = 0U;
	commit.planes[0].dst_y = 0U;
	commit.planes[0].dst_width = state->info.current_width;
	commit.planes[0].dst_height = state->info.current_height;
	error = probe_commit(state, &commit, 1U);
	probe_check(error == ENOSPC, "6 refused: a scaled picture", error, ENOSPC);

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
