/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPEGFX graphics pipeline: off-screen surfaces, bitmap cache,
 * capability negotiation, bitmap codec bridge, and frame compositing.
 */

#include "gfx-surface.h"
#include "rdp.h"

#include <stdlib.h>
#include <string.h>

/* MS-RDPEGFX PDU command identifiers. */
#define GFX_CMD_WIRE_TO_SURFACE_1		0x0001U
#define GFX_CMD_WIRE_TO_SURFACE_2		0x0002U
#define GFX_CMD_DELETE_ENCODING_CONTEXT		0x0003U
#define GFX_CMD_SOLIDFILL			0x0004U
#define GFX_CMD_SURFACE_TO_SURFACE		0x0005U
#define GFX_CMD_SURFACE_TO_CACHE		0x0006U
#define GFX_CMD_CACHE_TO_SURFACE		0x0007U
#define GFX_CMD_EVICT_CACHE_ENTRY		0x0008U
#define GFX_CMD_CREATE_SURFACE			0x0009U
#define GFX_CMD_DELETE_SURFACE			0x000AU
#define GFX_CMD_START_FRAME			0x000BU
#define GFX_CMD_END_FRAME			0x000CU
#define GFX_CMD_FRAME_ACKNOWLEDGE		0x000DU
#define GFX_CMD_RESET_GRAPHICS			0x000EU
#define GFX_CMD_MAP_SURFACE_TO_OUTPUT		0x000FU
#define GFX_CMD_CACHE_IMPORT_REPLY		0x0011U
#define GFX_CMD_CAPS_ADVERTISE			0x0012U
#define GFX_CMD_CAPS_CONFIRM			0x0013U
#define GFX_CMD_MAP_SURFACE_TO_WINDOW		0x0015U
#define GFX_CMD_MAP_SURFACE_TO_SCALED_OUTPUT	0x0017U
#define GFX_CMD_MAP_SURFACE_TO_SCALED_WINDOW	0x0018U

/* Capability versions and flags advertised by this pipeline. */
#define GFX_CAPVERSION_8			0x00080004U
#define GFX_CAPVERSION_81			0x00080105U
#define GFX_CAPS_FLAG_THINCLIENT		0x00000001U
#define GFX_CAPS_FLAG_SMALL_CACHE		0x00000002U
#define GFX_CAPS_FLAG_AVC420_ENABLED		0x00000010U

/* Bitmap codec identifiers supported in WIRE_TO_SURFACE_1. */
#define GFX_CODEC_UNCOMPRESSED			0x0000U
#define GFX_CODEC_CAVIDEO			0x0003U
#define GFX_CODEC_CLEARCODEC			0x0008U
#define GFX_CODEC_PLANAR			0x000AU
#define GFX_CODEC_AVC420			0x000BU

/* Pipeline resource and work limits. */
#define GFX_MAX_SURFACES			256U
#define GFX_SURFACE_MIN_DIM			1U
#define GFX_SURFACE_MAX_DIM			8192U
#define GFX_MAX_SURFACE_BYTES			(256U * 1024U * 1024U)
#define GFX_OUTPUT_MIN_DIM			200U
#define GFX_OUTPUT_MAX_DIM			8192U
#define GFX_MAX_MONITORS			16U
#define GFX_CACHE_SLOTS				4096U
#define GFX_MAX_CACHE_BYTES			(16U * 1024U * 1024U)
#define GFX_MAX_AVC_RECTS			4096U
#define GFX_MAX_MSG_PIXELS			((uint64_t)1U << 30)

/* Opaque black pixel in 0xAARRGGBB format. */
#define GFX_OPAQUE_BLACK			0xFF000000U

/*
 * One off-screen drawing surface owned by the graphics pipeline.
 *
 * Surfaces are kept sorted by id so lookup uses binary search and frame
 * compositing iterates mapped surfaces in ascending surface-ID order.
 */
struct gfx_surface {
	uint16_t id;
	uint16_t width;
	uint16_t height;
	uint32_t *pixels;
	size_t byte_size;
	int mapped;
	uint32_t origin_x;
	uint32_t origin_y;
	int dirty_valid;
	struct rdp_gfx_rect dirty;
	int ever_presented;
};

/*
 * One entry in the 4,096-slot bitmap cache (wire slot 1..4096 stored at slot - 1).
 */
struct gfx_cache_entry {
	int present;
	uint64_t key;
	uint16_t width;
	uint16_t height;
	uint32_t *pixels;
	size_t byte_size;
};

/*
 * State of one MS-RDPEGFX client graphics pipeline.
 *
 * Owns all off-screen surfaces, the bitmap cache, the output framebuffer,
 * and the per-message pixel write counter.
 */
struct rdp_gfx {
	struct rdp_gfx_ops ops;
	struct rdp_gfx_codecs codecs;
	void *user;
	uint32_t confirmed_version;
	uint32_t unsupported_codec;
	uint16_t last_command;
	uint32_t *output;
	uint32_t output_width;
	uint32_t output_height;
	struct gfx_surface surfaces[GFX_MAX_SURFACES];
	size_t surface_count;
	size_t surface_bytes;
	struct gfx_cache_entry *cache;
	size_t cache_bytes;
	uint32_t *avc_work;
	size_t avc_work_pixels;
	int in_frame;
	uint32_t current_frame_id;
	uint32_t total_frames_decoded;
	uint64_t msg_pixels;
	uint32_t surfaces_created;
	uint32_t last_surface_width;
	uint32_t last_surface_height;
	uint64_t pictures[RDP_COUNT_CODECS];
	uint64_t pixels[RDP_COUNT_CODECS];
};

static uint16_t read_u16_le(const uint8_t *p);
static int32_t read_i16_le(const uint8_t *p);
static uint32_t read_u32_le(const uint8_t *p);
static uint64_t read_u64_le(const uint8_t *p);
static void write_u16_le(uint8_t *p, uint16_t value);
static void write_u32_le(uint8_t *p, uint32_t value);
static int charge_pixels(struct rdp_gfx *gfx, uint64_t count);
static void fill_pixels_black(uint32_t *pixels, size_t count);
static void mark_surface_dirty(struct gfx_surface *surface, uint16_t left, uint16_t top, uint16_t right, uint16_t bottom);
static int find_surface_index(const struct rdp_gfx *gfx, uint16_t id, size_t *out_index);
static struct gfx_surface *find_surface(struct rdp_gfx *gfx, uint16_t id);
static int clip_blit_to_surface(uint32_t dst_w, uint32_t dst_h, uint32_t src_w, uint32_t src_h, int32_t dst_x, int32_t dst_y, uint32_t *src_off_x, uint32_t *src_off_y, uint32_t *out_dx, uint32_t *out_dy, uint32_t *out_w, uint32_t *out_h);
static int ensure_avc_work(struct rdp_gfx *gfx, size_t pixel_count);
static int decode_avc420(struct rdp_gfx *gfx, struct gfx_surface *surface, const uint8_t *bmp, size_t bmp_len);
static int handle_wire_to_surface_1(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_wire_to_surface_2(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_solidfill(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_surface_to_surface(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_surface_to_cache(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_cache_to_surface(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_evict_cache_entry(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_create_surface(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_delete_surface(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_start_frame(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int clip_surface_rect_to_output(const struct gfx_surface *surface, uint16_t rect_left, uint16_t rect_top, uint16_t rect_right, uint16_t rect_bottom, uint32_t clip_left, uint32_t clip_top, uint32_t clip_right, uint32_t clip_bottom, uint32_t *out_sx, uint32_t *out_sy, uint16_t *out_left, uint16_t *out_top, uint16_t *out_right, uint16_t *out_bottom);
static int handle_end_frame(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_reset_graphics(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_map_to_output(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int handle_caps_confirm(struct rdp_gfx *gfx, const uint8_t *body, size_t body_len);
static int dispatch_pdu(struct rdp_gfx *gfx, uint16_t cmd_id, const uint8_t *body, size_t body_len);

/*
 * Allocates a graphics pipeline context with the supplied callbacks and codecs.
 *
 * Returns NULL when ops is missing or when memory cannot be allocated.
 */
struct rdp_gfx *
rdp_gfx_new(
	const struct rdp_gfx_ops *ops,
	const struct rdp_gfx_codecs *codecs,
	void *user)
{
	struct rdp_gfx *gfx;

	/* Requires an operations table for the pipeline owner. */
	if (ops == NULL)
		return NULL;

	/* Allocates the zero-initialized pipeline state object. */
	gfx = (struct rdp_gfx *)calloc(1U, sizeof(*gfx));
	if (gfx == NULL)
		return NULL;

	/* Allocates the 4,096-slot bitmap cache table. */
	gfx->cache = (struct gfx_cache_entry *)calloc(GFX_CACHE_SLOTS,
						      sizeof(*gfx->cache));
	if (gfx->cache == NULL) {
		free(gfx);
		return NULL;
	}

	/* Records owner callbacks, optional bitmap codecs, and opaque context. */
	gfx->ops = *ops;
	if (codecs != NULL)
		gfx->codecs = *codecs;

	/* Keeps the context handed back to the callbacks. */
	gfx->user = user;

	/* Succeeded: pipeline context is ready. */
	return gfx;
}

/*
 * Releases a graphics pipeline context, its surfaces, cache, and output buffer.
 */
void
rdp_gfx_free(
	struct rdp_gfx *gfx)
{
	size_t i;

	/* Ignores a NULL handle so callers can clean up unconditionally. */
	if (gfx == NULL)
		return;

	/* Notifies the owner to release AVC decoders and frees every surface. */
	for (i = 0U; i < gfx->surface_count; i++) {
		if (gfx->ops.avc_release != NULL)
			gfx->ops.avc_release(gfx->user, gfx->surfaces[i].id);

		/* Releases the pixel storage for this surface. */
		free(gfx->surfaces[i].pixels);
	}

	/* Releases every occupied bitmap cache entry and the slot table. */
	if (gfx->cache != NULL) {
		for (i = 0U; i < GFX_CACHE_SLOTS; i++)
			free(gfx->cache[i].pixels);

		/* Frees the slot descriptor array itself. */
		free(gfx->cache);
	}

	/* Releases the AVC scratch buffer, output framebuffer, and pipeline object. */
	free(gfx->avc_work);
	free(gfx->output);
	free(gfx);
}

/*
 * Sends the client's capability advertisement PDU (versions 8.1 and 8.0).
 *
 * Offers 8.1 with THINCLIENT, SMALL_CACHE, and AVC420_ENABLED when an AVC
 * callback is present, or THINCLIENT alone when AVC is absent, plus 8.0 with
 * THINCLIENT.
 */
int
rdp_gfx_advertise(
	struct rdp_gfx *gfx)
{
	uint8_t pdu[34];
	uint32_t flags_81;
	int error;

	/* Requires a valid pipeline handle and send callback. */
	if (gfx == NULL || gfx->ops.send == NULL)
		return RDP_ERR_INVAL;

	/* Selects the valid 8.1 capability flag combination for AVC availability. */
	if (gfx->ops.avc != NULL) {
		flags_81 = GFX_CAPS_FLAG_THINCLIENT |
			   GFX_CAPS_FLAG_SMALL_CACHE |
			   GFX_CAPS_FLAG_AVC420_ENABLED;
	} else {
		flags_81 = GFX_CAPS_FLAG_THINCLIENT;
	}

	/* Writes the 8-byte RDPGFX_HEADER and 2-byte capsSetCount (2 sets). */
	write_u16_le(pdu + 0U, GFX_CMD_CAPS_ADVERTISE);
	write_u16_le(pdu + 2U, 0U);
	write_u32_le(pdu + 4U, (uint32_t)sizeof(pdu));
	write_u16_le(pdu + 8U, 2U);

	/* Writes capability set 1: version 8.1. */
	write_u32_le(pdu + 10U, GFX_CAPVERSION_81);
	write_u32_le(pdu + 14U, 4U);
	write_u32_le(pdu + 18U, flags_81);

	/* Writes capability set 2: version 8.0 with THINCLIENT. */
	write_u32_le(pdu + 22U, GFX_CAPVERSION_8);
	write_u32_le(pdu + 26U, 4U);
	write_u32_le(pdu + 30U, GFX_CAPS_FLAG_THINCLIENT);

	/* Transmits the encoded capability advertisement PDU. */
	error = gfx->ops.send(gfx->user, pdu, sizeof(pdu));
	if (error != RDP_OK)
		return error;

	/* Succeeded: capability advertisement sent. */
	return RDP_OK;
}

/*
 * Processes one expanded message containing zero or more graphics PDUs.
 *
 * Enforces framing boundaries and the per-message pixel write cap across all
 * PDUs in the message.
 */
int
rdp_gfx_feed(
	struct rdp_gfx *gfx,
	const uint8_t *data,
	size_t len)
{
	size_t offset;
	uint16_t cmd_id;
	uint32_t pdu_len;
	int error;

	/* Rejects missing pipeline handles or NULL buffers with nonzero length. */
	if (gfx == NULL)
		return RDP_ERR_INVAL;

	/* Rejects a NULL data pointer when a nonzero message length is given. */
	if (data == NULL && len > 0U)
		return RDP_ERR_INVAL;

	/* Resets the per-message pixel write counter before parsing PDUs. */
	gfx->msg_pixels = 0U;
	gfx->last_command = 0U;

	/* Iterates over every concatenated RDPGFX_HEADER-framed PDU in the message. */
	offset = 0U;
	while (offset < len) {
		/* Requires a complete 8-byte header at the start of each PDU. */
		if (len - offset < 8U)
			return RDP_ERR_PROTO;

		/* Reads cmdId and pduLength (ignoring the reserved flags field). */
		cmd_id = read_u16_le(data + offset);
		pdu_len = read_u32_le(data + offset + 4U);
		gfx->last_command = cmd_id;

		/* Validates that pduLength covers its header and stays within the message. */
		if (pdu_len < 8U || (size_t)pdu_len > len - offset)
			return RDP_ERR_PROTO;

		/* Dispatches the PDU body (trailing unused bytes are ignored). */
		error = dispatch_pdu(gfx,
				     cmd_id,
				     data + offset + 8U,
				     (size_t)pdu_len - 8U);
		if (error != RDP_OK)
			return error;

		/* Advances to the next PDU in the message. */
		offset += (size_t)pdu_len;
	}

	/* Succeeded: all PDUs in the message were processed. */
	return RDP_OK;
}

/*
 * Returns the unsupported codec identifier that ended the pipeline, or 0.
 */
uint32_t
rdp_gfx_unsupported_codec(
	const struct rdp_gfx *gfx)
{
	/* Returns zero when called with a NULL pipeline handle. */
	if (gfx == NULL)
		return 0U;

	/* Succeeded: returns the recorded unsupported codec identifier. */
	return gfx->unsupported_codec;
}

/*
 * Returns the capability version the server confirmed, or 0.
 *
 * A NULL pipeline has no confirmed version either.
 */
uint32_t
rdp_gfx_confirmed_version(
	const struct rdp_gfx *gfx)
{
	/* Returns zero when called with a NULL pipeline handle. */
	if (gfx == NULL)
		return 0U;

	/* Succeeded: returns the version of the last CAPS_CONFIRM. */
	return gfx->confirmed_version;
}

/*
 * Returns the command identifier of the last PDU read, or 0.
 *
 * It names the PDU a message was refused at; 0 when none was read.
 */
uint16_t
rdp_gfx_last_command(
	const struct rdp_gfx *gfx)
{
	/* Returns zero when called with a NULL pipeline handle. */
	if (gfx == NULL)
		return 0U;

	/* Succeeded: returns the last command identifier. */
	return gfx->last_command;
}

/*
 * Adds this pipeline's frames, surfaces and codec counts to *statistics, and
 * writes its capability version and its sizes where it has them.
 *
 * A NULL pipeline or result changes nothing.
 */
void
rdp_gfx_statistics(
	const struct rdp_gfx *gfx,
	struct rdp_client_statistics *statistics)
{
	uint32_t codec;

	/* Ignores a missing pipeline so that the caller can ask unconditionally. */
	if (gfx == NULL || statistics == NULL)
		return;

	/* Adds what happens again on a new channel to what earlier ones counted. */
	statistics->frames += gfx->total_frames_decoded;
	statistics->surfaces_created += gfx->surfaces_created;
	for (codec = 0U; codec < RDP_COUNT_CODECS; codec++) {
		statistics->pictures[codec] += gfx->pictures[codec];
		statistics->pixels[codec] += gfx->pixels[codec];
	}

	/* The agreed capabilities and the last sizes replace earlier ones. */
	if (gfx->confirmed_version != 0U)
		statistics->caps_version = gfx->confirmed_version;

	/* Keeps the output size of a context that has one. */
	if (gfx->output_width != 0U) {
		statistics->output_width = gfx->output_width;
		statistics->output_height = gfx->output_height;
	}

	/* Keeps the surface size of a context that created a surface. */
	if (gfx->surfaces_created != 0U) {
		statistics->surface_width = gfx->last_surface_width;
		statistics->surface_height = gfx->last_surface_height;
	}
}

/* Reads a 16-bit little-endian unsigned integer. */
static uint16_t
read_u16_le(
	const uint8_t *p)
{
	uint16_t value;

	/* Assembles the two bytes in little-endian order. */
	value = (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));

	/* Succeeded: returns the decoded 16-bit value. */
	return value;
}

/* Reads a 16-bit little-endian two's-complement signed integer as int32_t. */
static int32_t
read_i16_le(
	const uint8_t *p)
{
	uint16_t raw;
	int32_t value;

	/* Decodes the raw 16-bit wire value first. */
	raw = read_u16_le(p);

	/* Sign-extends bit 15 without implementation-defined narrowing casts. */
	if (raw >= 0x8000U) {
		value = (int32_t)raw - 65536;
	} else {
		value = (int32_t)raw;
	}

	/* Succeeded: returns the signed coordinate. */
	return value;
}

/* Reads a 32-bit little-endian unsigned integer. */
static uint32_t
read_u32_le(
	const uint8_t *p)
{
	uint32_t value;

	/* Assembles the four bytes in little-endian order. */
	value = (uint32_t)p[0] |
		((uint32_t)p[1] << 8) |
		((uint32_t)p[2] << 16) |
		((uint32_t)p[3] << 24);

	/* Succeeded: returns the decoded 32-bit value. */
	return value;
}

/* Reads a 64-bit little-endian unsigned integer. */
static uint64_t
read_u64_le(
	const uint8_t *p)
{
	uint64_t lo;
	uint64_t hi;
	uint64_t value;

	/* Assembles the low and high 32-bit halves in little-endian order. */
	lo = (uint64_t)read_u32_le(p);
	hi = (uint64_t)read_u32_le(p + 4U);
	value = lo | (hi << 32);

	/* Succeeded: returns the decoded 64-bit value. */
	return value;
}

/* Writes a 16-bit unsigned integer in little-endian order. */
static void
write_u16_le(
	uint8_t *p,
	uint16_t value)
{
	/* Stores low byte followed by high byte. */
	p[0] = (uint8_t)(value & 0xFFU);
	p[1] = (uint8_t)((value >> 8) & 0xFFU);
}

/* Writes a 32-bit unsigned integer in little-endian order. */
static void
write_u32_le(
	uint8_t *p,
	uint32_t value)
{
	/* Stores four bytes from least-significant to most-significant. */
	p[0] = (uint8_t)(value & 0xFFU);
	p[1] = (uint8_t)((value >> 8) & 0xFFU);
	p[2] = (uint8_t)((value >> 16) & 0xFFU);
	p[3] = (uint8_t)((value >> 24) & 0xFFU);
}

/* Charges count pixel writes against the 2^30 per-message work budget. */
static int
charge_pixels(
	struct rdp_gfx *gfx,
	uint64_t count)
{
	/* Rejects work that would push this message past 2^30 written pixels. */
	if (count > GFX_MAX_MSG_PIXELS - gfx->msg_pixels)
		return RDP_ERR_PROTO;

	/* Records the pixel count before the caller performs the writes. */
	gfx->msg_pixels += count;

	/* Succeeded: pixel writes fit within the per-message budget. */
	return RDP_OK;
}

/* Fills count pixels with opaque black (0xFF000000). */
static void
fill_pixels_black(
	uint32_t *pixels,
	size_t count)
{
	size_t i;

	/* Sets every pixel to opaque black with alpha 0xFF. */
	for (i = 0U; i < count; i++)
		pixels[i] = GFX_OPAQUE_BLACK;
}

/* Expands a surface's dirty bounding rectangle to cover [left, right) x [top, bottom). */
static void
mark_surface_dirty(
	struct gfx_surface *surface,
	uint16_t left,
	uint16_t top,
	uint16_t right,
	uint16_t bottom)
{
	/* Ignores empty rectangles. */
	if (left >= right || top >= bottom)
		return;

	/* Initializes the dirty rectangle or unions it with the new region. */
	if (surface->dirty_valid == 0) {
		surface->dirty.left = left;
		surface->dirty.top = top;
		surface->dirty.right = right;
		surface->dirty.bottom = bottom;
		surface->dirty_valid = 1;
	} else {
		if (left < surface->dirty.left)
			surface->dirty.left = left;

		/* Widens the box upward. */
		if (top < surface->dirty.top)
			surface->dirty.top = top;

		/* Widens the box to the right. */
		if (right > surface->dirty.right)
			surface->dirty.right = right;

		/* Widens the box downward. */
		if (bottom > surface->dirty.bottom)
			surface->dirty.bottom = bottom;
	}
}

/* Locates surface id in the sorted surface array, returning 1 if found. */
static int
find_surface_index(
	const struct rdp_gfx *gfx,
	uint16_t id,
	size_t *out_index)
{
	size_t lo;
	size_t hi;
	size_t mid;

	/* Binary-searches the sorted surfaces array for id or its insertion point. */
	lo = 0U;
	hi = gfx->surface_count;
	while (lo < hi) {
		mid = lo + (hi - lo) / 2U;
		if (gfx->surfaces[mid].id < id) {
			lo = mid + 1U;
		} else {
			hi = mid;
		}
	}

	/* Reports the matching index or insertion index to the caller. */
	*out_index = lo;
	if (lo < gfx->surface_count && gfx->surfaces[lo].id == id)
		return 1;

	/* Surface id is not present. */
	return 0;
}

/* Finds an existing surface by id, or returns NULL when absent. */
static struct gfx_surface *
find_surface(
	struct rdp_gfx *gfx,
	uint16_t id)
{
	size_t index;
	int found;

	/* Looks up id in the sorted surface array. */
	found = find_surface_index(gfx, id, &index);
	if (found == 0)
		return NULL;

	/* Succeeded: returns the matching surface descriptor. */
	return &gfx->surfaces[index];
}

/* Clips a source block placed at (dst_x, dst_y) against [0, dst_w) x [0, dst_h). */
static int
clip_blit_to_surface(
	uint32_t dst_w,
	uint32_t dst_h,
	uint32_t src_w,
	uint32_t src_h,
	int32_t dst_x,
	int32_t dst_y,
	uint32_t *src_off_x,
	uint32_t *src_off_y,
	uint32_t *out_dx,
	uint32_t *out_dy,
	uint32_t *out_w,
	uint32_t *out_h)
{
	int32_t x1;
	int32_t y1;
	int32_t cx0;
	int32_t cy0;
	int32_t cx1;
	int32_t cy1;

	/* Rejects zero-area source blocks immediately. */
	if (src_w == 0U || src_h == 0U)
		return 0;

	/* Computes the exclusive destination edges without signed overflow. */
	x1 = dst_x + (int32_t)src_w;
	y1 = dst_y + (int32_t)src_h;

	/* Intersects [dst_x, x1) x [dst_y, y1) with the destination bounds. */
	cx0 = dst_x < 0 ? 0 : dst_x;
	cy0 = dst_y < 0 ? 0 : dst_y;
	cx1 = x1 > (int32_t)dst_w ? (int32_t)dst_w : x1;
	cy1 = y1 > (int32_t)dst_h ? (int32_t)dst_h : y1;

	/* Reports empty when the clipped rectangle has no remaining area. */
	if (cx0 >= cx1 || cy0 >= cy1)
		return 0;

	/* Returns the clipped source offset, destination origin, and extent. */
	*src_off_x = (uint32_t)(cx0 - dst_x);
	*src_off_y = (uint32_t)(cy0 - dst_y);
	*out_dx = (uint32_t)cx0;
	*out_dy = (uint32_t)cy0;
	*out_w = (uint32_t)(cx1 - cx0);
	*out_h = (uint32_t)(cy1 - cy0);

	/* Succeeded: clipped destination rectangle is non-empty. */
	return 1;
}

/* Ensures the reusable AVC420 scratch buffer holds at least pixel_count pixels. */
static int
ensure_avc_work(
	struct rdp_gfx *gfx,
	size_t pixel_count)
{
	uint32_t *buf;

	/* Reuses the existing buffer when it already covers the surface size. */
	if (pixel_count <= gfx->avc_work_pixels)
		return RDP_OK;

	/* Allocates a zero-initialized scratch buffer for the surface dimensions. */
	buf = (uint32_t *)calloc(pixel_count, sizeof(uint32_t));
	if (buf == NULL)
		return RDP_ERR_NOMEM;

	/* Replaces the smaller scratch buffer with the new allocation. */
	free(gfx->avc_work);
	gfx->avc_work = buf;
	gfx->avc_work_pixels = pixel_count;

	/* Succeeded: AVC scratch buffer is ready. */
	return RDP_OK;
}

/* Decodes an RFX_AVC420_BITMAP_STREAM into only the clipped regionRects of surface. */
static int
decode_avc420(
	struct rdp_gfx *gfx,
	struct gfx_surface *surface,
	const uint8_t *bmp,
	size_t bmp_len)
{
	uint32_t num_rects;
	uint32_t i;
	const uint8_t *rect_ptr;
	uint16_t rl;
	uint16_t rt;
	uint16_t rr;
	uint16_t rb;
	uint16_t crr;
	uint16_t crb;
	uint64_t surf_pixels;
	uint64_t rect_pixels;
	uint64_t area;
	uint64_t total_pixels;
	size_t h264_off;
	const uint8_t *h264_data;
	size_t h264_len;
	uint32_t y;
	uint32_t x;
	uint32_t *dst_row;
	const uint32_t *src_row;
	int error;

	/* Reports AVC420 unsupported when no H.264 decoder callback was provided. */
	if (gfx->ops.avc == NULL) {
		gfx->unsupported_codec = GFX_CODEC_AVC420;
		return RDP_ERR_UNSUPPORTED;
	}

	/* Requires the 4-byte numRegionRects count. */
	if (bmp_len < 4U)
		return RDP_ERR_PROTO;

	/* Enforces the 1..4096 region rectangle count limit. */
	num_rects = read_u32_le(bmp + 0U);
	if (num_rects < 1U || num_rects > GFX_MAX_AVC_RECTS)
		return RDP_ERR_PROTO;

	/* Verifies that regionRects (8*n) and quantQualityVals (2*n) fit in bmp. */
	if ((size_t)num_rects * 10U > bmp_len - 4U)
		return RDP_ERR_PROTO;

	/* Validates every region rectangle and totals clipped copy pixels. */
	rect_pixels = 0U;
	for (i = 0U; i < num_rects; i++) {
		rect_ptr = bmp + 4U + (size_t)i * 8U;
		rl = read_u16_le(rect_ptr + 0U);
		rt = read_u16_le(rect_ptr + 2U);
		rr = read_u16_le(rect_ptr + 4U);
		rb = read_u16_le(rect_ptr + 6U);

		/* Rejects inverted region rectangles. */
		if (rl > rr || rt > rb)
			return RDP_ERR_PROTO;

		/* Skips rectangles entirely outside the surface bounds. */
		if (rl >= surface->width || rt >= surface->height)
			continue;

		/* Clips right and bottom to the surface extent. */
		crr = rr > surface->width ? surface->width : rr;
		crb = rb > surface->height ? surface->height : rb;
		area = (uint64_t)(crr - rl) * (uint64_t)(crb - rt);

		/* Guards the accumulated pixel count against exceeding the message cap. */
		if (area > GFX_MAX_MSG_PIXELS - rect_pixels)
			return RDP_ERR_PROTO;

		/* Counts the rectangle's pixels. */
		rect_pixels += area;
	}

	/* Charges the decoded frame plus region copies against the message budget. */
	surf_pixels = (uint64_t)surface->width * (uint64_t)surface->height;
	if (surf_pixels > GFX_MAX_MSG_PIXELS - rect_pixels)
		return RDP_ERR_PROTO;

	/* Adds the frame to the rectangles. */
	total_pixels = surf_pixels + rect_pixels;
	error = charge_pixels(gfx, total_pixels);
	if (error != RDP_OK)
		return error;

	/* Ensures the scratch picture buffer matches the full surface size. */
	error = ensure_avc_work(gfx, (size_t)surf_pixels);
	if (error != RDP_OK)
		return error;

	/*
	 * Pre-populates the scratch buffer with the surface's current pixels inside
	 * the region rectangles so a decoder call that emits no picture leaves the
	 * surface unchanged when the regions are copied back.
	 */
	for (i = 0U; i < num_rects; i++) {
		rect_ptr = bmp + 4U + (size_t)i * 8U;
		rl = read_u16_le(rect_ptr + 0U);
		rt = read_u16_le(rect_ptr + 2U);
		rr = read_u16_le(rect_ptr + 4U);
		rb = read_u16_le(rect_ptr + 6U);

		/* Skips empty or off-surface region rectangles. */
		if (rl >= rr || rt >= rb)
			continue;

		/* Skips a rectangle that starts outside the surface. */
		if (rl >= surface->width || rt >= surface->height)
			continue;

		/* Clips the region rectangle against the surface extent. */
		crr = rr > surface->width ? surface->width : rr;
		crb = rb > surface->height ? surface->height : rb;

		/* Copies existing surface pixels into the scratch buffer for this rect. */
		for (y = (uint32_t)rt; y < (uint32_t)crb; y++) {
			memcpy(gfx->avc_work + (size_t)y * (size_t)surface->width + rl,
			       surface->pixels + (size_t)y * (size_t)surface->width + rl,
			       (size_t)(crr - rl) * sizeof(uint32_t));
		}
	}

	/* Locates the H.264 Annex-B bitstream following metadata and quantizers. */
	h264_off = 4U + (size_t)num_rects * 10U;
	h264_data = bmp + h264_off;
	h264_len = bmp_len - h264_off;

	/* Asks the owner to decode the H.264 picture into the scratch buffer. */
	error = gfx->ops.avc(gfx->user,
			     surface->id,
			     h264_data,
			     h264_len,
			     gfx->avc_work,
			     (size_t)surface->width,
			     (uint32_t)surface->width,
			     (uint32_t)surface->height);
	if (error != RDP_OK)
		return error;

	/* Copies only the clipped region rectangles back into the surface with alpha 0xFF. */
	for (i = 0U; i < num_rects; i++) {
		rect_ptr = bmp + 4U + (size_t)i * 8U;
		rl = read_u16_le(rect_ptr + 0U);
		rt = read_u16_le(rect_ptr + 2U);
		rr = read_u16_le(rect_ptr + 4U);
		rb = read_u16_le(rect_ptr + 6U);

		/* Skips empty or off-surface region rectangles. */
		if (rl >= rr || rt >= rb)
			continue;

		/* Skips a rectangle that starts outside the surface. */
		if (rl >= surface->width || rt >= surface->height)
			continue;

		/* Clips the region rectangle against the surface extent. */
		crr = rr > surface->width ? surface->width : rr;
		crb = rb > surface->height ? surface->height : rb;

		/* Copies decoded pixels back while forcing opaque alpha 0xFF. */
		for (y = (uint32_t)rt; y < (uint32_t)crb; y++) {
			src_row = gfx->avc_work + (size_t)y * (size_t)surface->width;
			dst_row = surface->pixels + (size_t)y * (size_t)surface->width;
			for (x = (uint32_t)rl; x < (uint32_t)crr; x++)
				dst_row[x] = src_row[x] | GFX_OPAQUE_BLACK;
		}

		/* Extends the surface dirty bounds to cover this updated region. */
		mark_surface_dirty(surface, rl, rt, crr, crb);
	}

	/* Succeeded: AVC420 picture applied to the specified regions. */
	return RDP_OK;
}

/* Handles RDPGFX_WIRE_TO_SURFACE_PDU_1 across uncompressed and codec payloads. */
static int
handle_wire_to_surface_1(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint16_t surface_id;
	uint16_t codec_id;
	uint16_t left;
	uint16_t top;
	uint16_t right;
	uint16_t bottom;
	uint32_t bmp_len;
	const uint8_t *bmp;
	struct gfx_surface *surface;
	uint32_t rect_w;
	uint32_t rect_h;
	uint64_t pixel_count;
	uint32_t *dest_origin;
	uint32_t y;
	uint32_t x;
	const uint8_t *src_px;
	uint32_t *dst_row;
	enum rdp_codec_count counted;
	int error;

	/* Requires surfaceId(2), codecId(2), format(1), destRect(8), length(4). */
	if (body_len < 17U)
		return RDP_ERR_PROTO;

	/* Parses the fixed header fields and verifies bitmapDataLength fits. */
	surface_id = read_u16_le(body + 0U);
	codec_id = read_u16_le(body + 2U);
	left = read_u16_le(body + 5U);
	top = read_u16_le(body + 7U);
	right = read_u16_le(body + 9U);
	bottom = read_u16_le(body + 11U);
	bmp_len = read_u32_le(body + 13U);
	if ((size_t)bmp_len > body_len - 17U)
		return RDP_ERR_PROTO;

	/* The bitmap follows the fixed fields. */
	bmp = body + 17U;

	/* Resolves the destination surface. */
	surface = find_surface(gfx, surface_id);
	if (surface == NULL)
		return RDP_ERR_PROTO;

	/* Requires a non-empty destination rectangle that fits inside the surface. */
	if (left >= right || top >= bottom)
		return RDP_ERR_PROTO;

	/* Refuses a rectangle that leaves the surface. */
	if (right > surface->width || bottom > surface->height)
		return RDP_ERR_PROTO;

	/* Computes the rectangle extent and target origin pointer on the surface. */
	rect_w = (uint32_t)(right - left);
	rect_h = (uint32_t)(bottom - top);
	pixel_count = (uint64_t)rect_w * (uint64_t)rect_h;
	dest_origin = surface->pixels + (size_t)top * (size_t)surface->width + left;

	/* Dispatches decoding by codec identifier. */
	switch (codec_id) {
	case GFX_CODEC_UNCOMPRESSED:
		counted = RDP_COUNT_RAW;

		/* Requires exactly width * height * 4 bytes (BGRX, tightly packed). */
		if ((uint64_t)bmp_len != pixel_count * 4U)
			return RDP_ERR_PROTO;

		/* Charges pixel writes against the per-message budget. */
		error = charge_pixels(gfx, pixel_count);
		if (error != RDP_OK)
			return error;

		/* Converts packed BGRX rows into opaque 0xFFRRGGBB pixels. */
		for (y = 0U; y < rect_h; y++) {
			src_px = bmp + (size_t)y * (size_t)rect_w * 4U;
			dst_row = dest_origin + (size_t)y * (size_t)surface->width;
			for (x = 0U; x < rect_w; x++) {
				dst_row[x] = GFX_OPAQUE_BLACK |
					     ((uint32_t)src_px[2] << 16) |
					     ((uint32_t)src_px[1] << 8) |
					     (uint32_t)src_px[0];
				src_px += 4U;
			}
		}

		/* Records the modified rectangle on the destination surface. */
		mark_surface_dirty(surface, left, top, right, bottom);
		break;
	case GFX_CODEC_CAVIDEO:
		counted = RDP_COUNT_RFX;

		/* Fails as unsupported when no RemoteFX decoder was supplied. */
		if (gfx->codecs.rfx == NULL) {
			gfx->unsupported_codec = (uint32_t)codec_id;
			return RDP_ERR_UNSUPPORTED;
		}

		/* Charges pixel writes before invoking the RemoteFX decoder. */
		error = charge_pixels(gfx, pixel_count);
		if (error != RDP_OK)
			return error;

		/* Decodes the RemoteFX bitmap directly into the surface rectangle. */
		error = gfx->codecs.rfx(gfx->codecs.rfx_state,
					bmp,
					(size_t)bmp_len,
					rect_w,
					rect_h,
					dest_origin,
					(size_t)surface->width);
		if (error != RDP_OK)
			return error;

		/* Records the modified rectangle on the destination surface. */
		mark_surface_dirty(surface, left, top, right, bottom);
		break;
	case GFX_CODEC_CLEARCODEC:
		counted = RDP_COUNT_CLEAR;

		/* Fails as unsupported when no ClearCodec decoder was supplied. */
		if (gfx->codecs.clear == NULL) {
			gfx->unsupported_codec = (uint32_t)codec_id;
			return RDP_ERR_UNSUPPORTED;
		}

		/* Charges pixel writes before invoking the ClearCodec decoder. */
		error = charge_pixels(gfx, pixel_count);
		if (error != RDP_OK)
			return error;

		/* Decodes the ClearCodec bitmap directly into the surface rectangle. */
		error = gfx->codecs.clear(gfx->codecs.clear_state,
					  bmp,
					  (size_t)bmp_len,
					  rect_w,
					  rect_h,
					  dest_origin,
					  (size_t)surface->width);
		if (error != RDP_OK)
			return error;

		/* Records the modified rectangle on the destination surface. */
		mark_surface_dirty(surface, left, top, right, bottom);
		break;
	case GFX_CODEC_PLANAR:
		counted = RDP_COUNT_PLANAR;

		/* Fails as unsupported when no Planar decoder was supplied. */
		if (gfx->codecs.planar == NULL) {
			gfx->unsupported_codec = (uint32_t)codec_id;
			return RDP_ERR_UNSUPPORTED;
		}

		/* Charges pixel writes before invoking the Planar decoder. */
		error = charge_pixels(gfx, pixel_count);
		if (error != RDP_OK)
			return error;

		/* Decodes the Planar bitmap directly into the surface rectangle. */
		error = gfx->codecs.planar(bmp,
					   (size_t)bmp_len,
					   rect_w,
					   rect_h,
					   dest_origin,
					   (size_t)surface->width);
		if (error != RDP_OK)
			return error;

		/* Records the modified rectangle on the destination surface. */
		mark_surface_dirty(surface, left, top, right, bottom);
		break;
	case GFX_CODEC_AVC420:
		counted = RDP_COUNT_AVC420;

		/* Decodes the AVC420 stream via the scratch picture and region mask. */
		error = decode_avc420(gfx, surface, bmp, (size_t)bmp_len);
		if (error != RDP_OK)
			return error;

		break;
	default:
		/* Records any other codec identifier and ends the pipeline. */
		gfx->unsupported_codec = (uint32_t)codec_id;
		return RDP_ERR_UNSUPPORTED;
	}

	/* Counts the picture by codec and the pixels of its rectangle. */
	gfx->pictures[counted]++;
	gfx->pixels[counted] += pixel_count;

	/* Succeeded: bitmap decoded into the target surface. */
	return RDP_OK;
}

/* Records the unsupported progressive codec from WIRE_TO_SURFACE_2 and fails. */
static int
handle_wire_to_surface_2(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint16_t codec_id;
	uint32_t bmp_len;

	/* Requires the 13-byte fixed body of RDPGFX_WIRE_TO_SURFACE_PDU_2. */
	if (body_len < 13U)
		return RDP_ERR_PROTO;

	/* Reads codecId and verifies that bitmapDataLength fits in the PDU. */
	codec_id = read_u16_le(body + 2U);
	bmp_len = read_u32_le(body + 9U);
	if ((size_t)bmp_len > body_len - 13U)
		return RDP_ERR_PROTO;

	/* Records the progressive codec identifier so the owner can report it. */
	gfx->unsupported_codec = (uint32_t)codec_id;

	/* Rejects progressive wire-to-surface commands as unsupported. */
	return RDP_ERR_UNSUPPORTED;
}

/* Handles RDPGFX_SOLIDFILL_PDU, filling clipped rectangles with an opaque color. */
static int
handle_solidfill(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint16_t surface_id;
	struct gfx_surface *surface;
	uint32_t color;
	uint16_t rect_count;
	uint16_t i;
	const uint8_t *rect_ptr;
	uint16_t left;
	uint16_t top;
	uint16_t right;
	uint16_t bottom;
	uint16_t cright;
	uint16_t cbottom;
	uint64_t total_pixels;
	uint64_t area;
	uint32_t y;
	uint32_t x;
	uint32_t *row;
	int error;

	/* Requires surfaceId, 4-byte fillPixel, and 2-byte fillRectCount. */
	if (body_len < 8U)
		return RDP_ERR_PROTO;

	/* Reads the target surface, opaque ARGB color, and rectangle count. */
	surface_id = read_u16_le(body + 0U);
	color = GFX_OPAQUE_BLACK |
		((uint32_t)body[4] << 16) |
		((uint32_t)body[3] << 8) |
		(uint32_t)body[2];
	rect_count = read_u16_le(body + 6U);

	/* Verifies that all fillRectCount 8-byte rectangles fit in the body. */
	if ((size_t)rect_count * 8U > body_len - 8U)
		return RDP_ERR_PROTO;

	/* Resolves the destination surface. */
	surface = find_surface(gfx, surface_id);
	if (surface == NULL)
		return RDP_ERR_PROTO;

	/* Validates every rectangle and sums clipped pixel writes before drawing. */
	total_pixels = 0U;
	for (i = 0U; i < rect_count; i++) {
		rect_ptr = body + 8U + (size_t)i * 8U;
		left = read_u16_le(rect_ptr + 0U);
		top = read_u16_le(rect_ptr + 2U);
		right = read_u16_le(rect_ptr + 4U);
		bottom = read_u16_le(rect_ptr + 6U);

		/* Rejects inverted rectangles. */
		if (left > right || top > bottom)
			return RDP_ERR_PROTO;

		/* Skips rectangles entirely outside the surface or with zero area. */
		if (left >= surface->width || top >= surface->height)
			continue;

		/* Clips right and bottom to the surface extent. */
		cright = right > surface->width ? surface->width : right;
		cbottom = bottom > surface->height ? surface->height : bottom;
		area = (uint64_t)(cright - left) * (uint64_t)(cbottom - top);

		/* Prevents overflow while accumulating total fill pixels. */
		if (area > GFX_MAX_MSG_PIXELS - total_pixels)
			return RDP_ERR_PROTO;

		/* Counts the rectangle's pixels. */
		total_pixels += area;
	}

	/* Charges all fill writes against the per-message pixel budget. */
	error = charge_pixels(gfx, total_pixels);
	if (error != RDP_OK)
		return error;

	/* Fills each clipped rectangle and extends the surface dirty bounds. */
	for (i = 0U; i < rect_count; i++) {
		rect_ptr = body + 8U + (size_t)i * 8U;
		left = read_u16_le(rect_ptr + 0U);
		top = read_u16_le(rect_ptr + 2U);
		right = read_u16_le(rect_ptr + 4U);
		bottom = read_u16_le(rect_ptr + 6U);

		/* Skips empty or off-surface rectangles. */
		if (left >= right || top >= bottom)
			continue;

		/* Skips a rectangle that starts outside the surface. */
		if (left >= surface->width || top >= surface->height)
			continue;

		/* Clips right and bottom edges to the surface dimensions. */
		cright = right > surface->width ? surface->width : right;
		cbottom = bottom > surface->height ? surface->height : bottom;

		/* Writes the solid color across every pixel in the clipped region. */
		for (y = (uint32_t)top; y < (uint32_t)cbottom; y++) {
			row = surface->pixels + (size_t)y * (size_t)surface->width;
			for (x = (uint32_t)left; x < (uint32_t)cright; x++)
				row[x] = color;
		}

		/* Records the modified rectangle on the destination surface. */
		mark_surface_dirty(surface, left, top, cright, cbottom);
	}

	/* Succeeded: all solid-fill rectangles applied. */
	return RDP_OK;
}

/* Handles RDPGFX_SURFACE_TO_SURFACE_PDU, preserving source pixels on overlap. */
static int
handle_surface_to_surface(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint16_t src_id;
	uint16_t dst_id;
	struct gfx_surface *src;
	struct gfx_surface *dst;
	uint16_t left;
	uint16_t top;
	uint16_t right;
	uint16_t bottom;
	uint32_t src_w;
	uint32_t src_h;
	uint16_t pt_count;
	uint16_t i;
	const uint8_t *pt_ptr;
	int32_t dst_x;
	int32_t dst_y;
	uint32_t src_off_x;
	uint32_t src_off_y;
	uint32_t dx;
	uint32_t dy;
	uint32_t cw;
	uint32_t ch;
	int non_empty;
	uint64_t total_pixels;
	uint64_t area;
	int need_snapshot;
	uint32_t *snapshot;
	uint32_t y;
	uint32_t row_index;
	uint32_t rsx;
	uint32_t rsy;
	int error;

	/* Requires srcId, dstId, 8-byte rectSrc, and 2-byte destPtsCount. */
	if (body_len < 14U)
		return RDP_ERR_PROTO;

	/* Parses surface identifiers, source rectangle, and point count. */
	src_id = read_u16_le(body + 0U);
	dst_id = read_u16_le(body + 2U);
	left = read_u16_le(body + 4U);
	top = read_u16_le(body + 6U);
	right = read_u16_le(body + 8U);
	bottom = read_u16_le(body + 10U);
	pt_count = read_u16_le(body + 12U);

	/* Verifies that all destPtsCount 4-byte points fit in the body. */
	if ((size_t)pt_count * 4U > body_len - 14U)
		return RDP_ERR_PROTO;

	/* Resolves both source and destination surfaces. */
	src = find_surface(gfx, src_id);
	if (src == NULL)
		return RDP_ERR_PROTO;

	/* Resolves the destination surface. */
	dst = find_surface(gfx, dst_id);
	if (dst == NULL)
		return RDP_ERR_PROTO;

	/* Rejects inverted or out-of-bounds source rectangles. */
	if (left > right || top > bottom)
		return RDP_ERR_PROTO;

	/* Refuses a source rectangle that leaves its surface. */
	if (right > src->width || bottom > src->height)
		return RDP_ERR_PROTO;

	/* Skips work when either the source area or point list is empty. */
	src_w = (uint32_t)(right - left);
	src_h = (uint32_t)(bottom - top);
	if (src_w == 0U || src_h == 0U || pt_count == 0U)
		return RDP_OK;

	/* Sums clipped copy pixels and checks whether multi-target self-overlap occurs. */
	total_pixels = 0U;
	need_snapshot = 0;
	for (i = 0U; i < pt_count; i++) {
		pt_ptr = body + 14U + (size_t)i * 4U;
		dst_x = read_i16_le(pt_ptr + 0U);
		dst_y = read_i16_le(pt_ptr + 2U);

		/* Computes the clipped copy area for this destination point. */
		non_empty = clip_blit_to_surface(dst->width, dst->height,
						 src_w, src_h, dst_x, dst_y,
						 &src_off_x, &src_off_y,
						 &dx, &dy, &cw, &ch);
		if (non_empty == 0)
			continue;

		/* Accumulates pixel writes against the per-message limit. */
		area = (uint64_t)cw * (uint64_t)ch;
		if (area > GFX_MAX_MSG_PIXELS - total_pixels)
			return RDP_ERR_PROTO;

		/* Counts this point's pixels. */
		total_pixels += area;

		/* Detects earlier writes that overwrite rectSrc on the same surface. */
		if (src == dst &&
		    (uint32_t)(i + 1U) < (uint32_t)pt_count &&
		    dx < (uint32_t)right &&
		    dx + cw > (uint32_t)left &&
		    dy < (uint32_t)bottom &&
		    dy + ch > (uint32_t)top) {
			need_snapshot = 1;
		}
	}

	/* Charges all copy writes against the per-message pixel budget. */
	error = charge_pixels(gfx, total_pixels);
	if (error != RDP_OK)
		return error;

	/* Snapshots rectSrc when multiple overlapping self-copies reuse it. */
	snapshot = NULL;
	if (need_snapshot != 0) {
		snapshot = (uint32_t *)malloc((size_t)src_w * (size_t)src_h * sizeof(uint32_t));
		if (snapshot == NULL)
			return RDP_ERR_NOMEM;

		/* Copies the original source rectangle rows before any destination write. */
		for (y = 0U; y < src_h; y++) {
			memcpy(snapshot + (size_t)y * (size_t)src_w,
			       src->pixels + (size_t)(top + y) * (size_t)src->width + left,
			       (size_t)src_w * sizeof(uint32_t));
		}
	}

	/* Performs each clipped surface copy and records dirty destination bounds. */
	for (i = 0U; i < pt_count; i++) {
		pt_ptr = body + 14U + (size_t)i * 4U;
		dst_x = read_i16_le(pt_ptr + 0U);
		dst_y = read_i16_le(pt_ptr + 2U);

		/* Clips the copy against the destination surface dimensions. */
		non_empty = clip_blit_to_surface(dst->width, dst->height,
						 src_w, src_h, dst_x, dst_y,
						 &src_off_x, &src_off_y,
						 &dx, &dy, &cw, &ch);
		if (non_empty == 0)
			continue;

		/* Copies from the snapshot, in-place with overlap safety, or another surface. */
		if (snapshot != NULL) {
			for (y = 0U; y < ch; y++) {
				memcpy(dst->pixels + (size_t)(dy + y) * (size_t)dst->width + dx,
				       snapshot + (size_t)(src_off_y + y) * (size_t)src_w + src_off_x,
				       (size_t)cw * sizeof(uint32_t));
			}
		} else if (src == dst) {
			rsx = (uint32_t)left + src_off_x;
			rsy = (uint32_t)top + src_off_y;

			/* Chooses row order to preserve overlapping source rows on self-copy. */
			if (dy > rsy) {
				for (y = ch; y > 0U; y--) {
					row_index = y - 1U;
					memmove(dst->pixels + (size_t)(dy + row_index) * (size_t)dst->width + dx,
						src->pixels + (size_t)(rsy + row_index) * (size_t)src->width + rsx,
						(size_t)cw * sizeof(uint32_t));
				}
			} else {
				for (y = 0U; y < ch; y++) {
					memmove(dst->pixels + (size_t)(dy + y) * (size_t)dst->width + dx,
						src->pixels + (size_t)(rsy + y) * (size_t)src->width + rsx,
						(size_t)cw * sizeof(uint32_t));
				}
			}
		} else {
			rsx = (uint32_t)left + src_off_x;
			rsy = (uint32_t)top + src_off_y;

			/* Copies rows directly between two distinct surfaces. */
			for (y = 0U; y < ch; y++) {
				memcpy(dst->pixels + (size_t)(dy + y) * (size_t)dst->width + dx,
				       src->pixels + (size_t)(rsy + y) * (size_t)src->width + rsx,
				       (size_t)cw * sizeof(uint32_t));
			}
		}

		/* Records the modified region on the destination surface. */
		mark_surface_dirty(dst,
				   (uint16_t)dx,
				   (uint16_t)dy,
				   (uint16_t)(dx + cw),
				   (uint16_t)(dy + ch));
	}

	/* Releases any temporary snapshot allocation. */
	free(snapshot);

	/* Succeeded: surface-to-surface copy completed. */
	return RDP_OK;
}

/* Handles RDPGFX_SURFACE_TO_CACHE_PDU, storing a surface rectangle in a slot. */
static int
handle_surface_to_cache(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint16_t surface_id;
	uint64_t cache_key;
	uint16_t cache_slot;
	uint16_t left;
	uint16_t top;
	uint16_t right;
	uint16_t bottom;
	uint32_t w;
	uint32_t h;
	struct gfx_surface *src;
	struct gfx_cache_entry *entry;
	size_t old_bytes;
	uint64_t new_bytes64;
	size_t new_bytes;
	uint32_t *new_pixels;
	uint32_t y;
	int error;

	/* Requires surfaceId (2), cacheKey (8), cacheSlot (2), and rectSrc (8). */
	if (body_len < 20U)
		return RDP_ERR_PROTO;

	/* Parses the source surface, cache key, 1-based slot index, and source rect. */
	surface_id = read_u16_le(body + 0U);
	cache_key = read_u64_le(body + 2U);
	cache_slot = read_u16_le(body + 10U);
	left = read_u16_le(body + 12U);
	top = read_u16_le(body + 14U);
	right = read_u16_le(body + 16U);
	bottom = read_u16_le(body + 18U);

	/* Enforces the 1..4096 cache slot range. */
	if (cache_slot < 1U || cache_slot > GFX_CACHE_SLOTS)
		return RDP_ERR_PROTO;

	/* Resolves the source surface. */
	src = find_surface(gfx, surface_id);
	if (src == NULL)
		return RDP_ERR_PROTO;

	/* Rejects inverted or out-of-bounds source rectangles. */
	if (left > right || top > bottom)
		return RDP_ERR_PROTO;

	/* Refuses a source rectangle that leaves its surface. */
	if (right > src->width || bottom > src->height)
		return RDP_ERR_PROTO;

	/* Computes the byte size and enforces the 16 MiB total cache budget. */
	w = (uint32_t)(right - left);
	h = (uint32_t)(bottom - top);
	new_bytes64 = (uint64_t)w * (uint64_t)h * (uint64_t)sizeof(uint32_t);
	entry = &gfx->cache[cache_slot - 1U];
	old_bytes = entry->present != 0 ? entry->byte_size : 0U;
	if (new_bytes64 > (uint64_t)(GFX_MAX_CACHE_BYTES - (gfx->cache_bytes - old_bytes)))
		return RDP_ERR_PROTO;

	/* Charges the cache copy writes against the per-message pixel budget. */
	error = charge_pixels(gfx, (uint64_t)w * (uint64_t)h);
	if (error != RDP_OK)
		return error;

	/* Allocates storage for the cached bitmap before replacing any old entry. */
	new_bytes = (size_t)new_bytes64;
	new_pixels = NULL;
	if (new_bytes > 0U) {
		new_pixels = (uint32_t *)malloc(new_bytes);
		if (new_pixels == NULL)
			return RDP_ERR_NOMEM;

		/* Copies the source rectangle row-by-row into the new cache buffer. */
		for (y = 0U; y < h; y++) {
			memcpy(new_pixels + (size_t)y * (size_t)w,
			       src->pixels + (size_t)(top + y) * (size_t)src->width + left,
			       (size_t)w * sizeof(uint32_t));
		}
	}

	/* Replaces any prior bitmap in this slot and updates total cache usage. */
	free(entry->pixels);
	gfx->cache_bytes = gfx->cache_bytes - old_bytes + new_bytes;
	entry->present = 1;
	entry->key = cache_key;
	entry->width = (uint16_t)w;
	entry->height = (uint16_t)h;
	entry->pixels = new_pixels;
	entry->byte_size = new_bytes;

	/* Succeeded: bitmap stored in cache slot. */
	return RDP_OK;
}

/* Handles RDPGFX_CACHE_TO_SURFACE_PDU, copying a cached bitmap to dest points. */
static int
handle_cache_to_surface(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint16_t cache_slot;
	uint16_t surface_id;
	uint16_t pt_count;
	const struct gfx_cache_entry *entry;
	struct gfx_surface *dst;
	uint16_t i;
	const uint8_t *pt_ptr;
	int32_t dst_x;
	int32_t dst_y;
	uint32_t src_off_x;
	uint32_t src_off_y;
	uint32_t dx;
	uint32_t dy;
	uint32_t cw;
	uint32_t ch;
	int non_empty;
	uint64_t total_pixels;
	uint64_t area;
	uint32_t y;
	int error;

	/* Requires cacheSlot (2), surfaceId (2), and destPtsCount (2). */
	if (body_len < 6U)
		return RDP_ERR_PROTO;

	/* Parses the slot index, target surface identifier, and point count. */
	cache_slot = read_u16_le(body + 0U);
	surface_id = read_u16_le(body + 2U);
	pt_count = read_u16_le(body + 4U);

	/* Verifies that all destPtsCount 4-byte points fit in the body. */
	if ((size_t)pt_count * 4U > body_len - 6U)
		return RDP_ERR_PROTO;

	/* Enforces the 1..4096 cache slot range and requires an occupied slot. */
	if (cache_slot < 1U || cache_slot > GFX_CACHE_SLOTS)
		return RDP_ERR_PROTO;

	/* Looks up the slot, which must hold a bitmap. */
	entry = &gfx->cache[cache_slot - 1U];
	if (entry->present == 0)
		return RDP_ERR_PROTO;

	/* Resolves the destination surface. */
	dst = find_surface(gfx, surface_id);
	if (dst == NULL)
		return RDP_ERR_PROTO;

	/* Skips work when the cached bitmap or point list is empty. */
	if (entry->width == 0U || entry->height == 0U || pt_count == 0U)
		return RDP_OK;

	/* Sums clipped copy pixels across all points before writing. */
	total_pixels = 0U;
	for (i = 0U; i < pt_count; i++) {
		pt_ptr = body + 6U + (size_t)i * 4U;
		dst_x = read_i16_le(pt_ptr + 0U);
		dst_y = read_i16_le(pt_ptr + 2U);

		/* Computes the clipped copy area for this destination point. */
		non_empty = clip_blit_to_surface(dst->width, dst->height,
						 entry->width, entry->height,
						 dst_x, dst_y,
						 &src_off_x, &src_off_y,
						 &dx, &dy, &cw, &ch);
		if (non_empty == 0)
			continue;

		/* Accumulates pixel writes against the per-message limit. */
		area = (uint64_t)cw * (uint64_t)ch;
		if (area > GFX_MAX_MSG_PIXELS - total_pixels)
			return RDP_ERR_PROTO;

		/* Counts this point's pixels. */
		total_pixels += area;
	}

	/* Charges all copy writes against the per-message pixel budget. */
	error = charge_pixels(gfx, total_pixels);
	if (error != RDP_OK)
		return error;

	/* Copies the cached bitmap to every clipped destination point. */
	for (i = 0U; i < pt_count; i++) {
		pt_ptr = body + 6U + (size_t)i * 4U;
		dst_x = read_i16_le(pt_ptr + 0U);
		dst_y = read_i16_le(pt_ptr + 2U);

		/* Clips the destination rectangle against the surface bounds. */
		non_empty = clip_blit_to_surface(dst->width, dst->height,
						 entry->width, entry->height,
						 dst_x, dst_y,
						 &src_off_x, &src_off_y,
						 &dx, &dy, &cw, &ch);
		if (non_empty == 0)
			continue;

		/* Copies rows from the cached entry into the destination surface. */
		for (y = 0U; y < ch; y++) {
			memcpy(dst->pixels + (size_t)(dy + y) * (size_t)dst->width + dx,
			       entry->pixels + (size_t)(src_off_y + y) * (size_t)entry->width + src_off_x,
			       (size_t)cw * sizeof(uint32_t));
		}

		/* Records the modified region on the destination surface. */
		mark_surface_dirty(dst,
				   (uint16_t)dx,
				   (uint16_t)dy,
				   (uint16_t)(dx + cw),
				   (uint16_t)(dy + ch));
	}

	/* Succeeded: cached bitmap copied to surface. */
	return RDP_OK;
}

/* Handles RDPGFX_EVICT_CACHE_ENTRY_PDU, freeing a slot if occupied. */
static int
handle_evict_cache_entry(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint16_t cache_slot;
	struct gfx_cache_entry *entry;

	/* Requires the 2-byte cacheSlot field. */
	if (body_len < 2U)
		return RDP_ERR_PROTO;

	/* Enforces the 1..4096 cache slot range. */
	cache_slot = read_u16_le(body + 0U);
	if (cache_slot < 1U || cache_slot > GFX_CACHE_SLOTS)
		return RDP_ERR_PROTO;

	/* Evicts the slot if occupied, or ignores an already empty slot. */
	entry = &gfx->cache[cache_slot - 1U];
	if (entry->present != 0) {
		free(entry->pixels);
		gfx->cache_bytes -= entry->byte_size;
		memset(entry, 0, sizeof(*entry));
	}

	/* Succeeded: cache entry evicted or already empty. */
	return RDP_OK;
}

/* Handles RDPGFX_CREATE_SURFACE_PDU, creating or replacing an opaque black surface. */
static int
handle_create_surface(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint16_t surface_id;
	uint16_t width;
	uint16_t height;
	size_t index;
	int found;
	size_t old_bytes;
	uint64_t new_bytes64;
	size_t new_bytes;
	uint32_t *pixels;
	struct gfx_surface *surface;

	/* Requires surfaceId (2), width (2), height (2), and pixelFormat (1). */
	if (body_len < 7U)
		return RDP_ERR_PROTO;

	/* Reads surface geometry (pixelFormat is accepted and alpha is always 0xFF). */
	surface_id = read_u16_le(body + 0U);
	width = read_u16_le(body + 2U);
	height = read_u16_le(body + 4U);

	/* Enforces the 1..8192 pixel dimension range per side. */
	if (width < GFX_SURFACE_MIN_DIM || width > GFX_SURFACE_MAX_DIM)
		return RDP_ERR_PROTO;

	/* Refuses a height outside the range. */
	if (height < GFX_SURFACE_MIN_DIM || height > GFX_SURFACE_MAX_DIM)
		return RDP_ERR_PROTO;

	/* Checks surface count and 256 MiB total surface memory caps. */
	found = find_surface_index(gfx, surface_id, &index);
	old_bytes = found != 0 ? gfx->surfaces[index].byte_size : 0U;
	if (found == 0 && gfx->surface_count >= GFX_MAX_SURFACES)
		return RDP_ERR_PROTO;

	/* Keeps the surfaces' memory under its cap. */
	new_bytes64 = (uint64_t)width * (uint64_t)height * (uint64_t)sizeof(uint32_t);
	if (new_bytes64 > (uint64_t)(GFX_MAX_SURFACE_BYTES - (gfx->surface_bytes - old_bytes)))
		return RDP_ERR_PROTO;

	/* Allocates and initializes the new surface pixel storage to opaque black. */
	new_bytes = (size_t)new_bytes64;
	pixels = (uint32_t *)malloc(new_bytes);
	if (pixels == NULL)
		return RDP_ERR_NOMEM;

	/* Fills the new surface. */
	fill_pixels_black(pixels, (size_t)width * (size_t)height);

	/* Replaces an existing surface or inserts a new entry in sorted id order. */
	if (found != 0) {
		if (gfx->ops.avc_release != NULL)
			gfx->ops.avc_release(gfx->user, surface_id);

		/* Releases the previous backing pixels of the replaced surface. */
		free(gfx->surfaces[index].pixels);
		gfx->surface_bytes -= old_bytes;
	} else {
		if (index < gfx->surface_count) {
			memmove(&gfx->surfaces[index + 1U],
				&gfx->surfaces[index],
				(gfx->surface_count - index) * sizeof(gfx->surfaces[0]));
		}

		/* Accounts for the newly inserted surface slot. */
		gfx->surface_count++;
	}

	/* Initializes the surface descriptor with opaque black pixels and no mapping. */
	surface = &gfx->surfaces[index];
	memset(surface, 0, sizeof(*surface));
	surface->id = surface_id;
	surface->width = width;
	surface->height = height;
	surface->pixels = pixels;
	surface->byte_size = new_bytes;
	gfx->surface_bytes += new_bytes;

	/* Counts the surface and keeps its size for the statistics. */
	gfx->surfaces_created++;
	gfx->last_surface_width = width;
	gfx->last_surface_height = height;

	/* Succeeded: surface created. */
	return RDP_OK;
}

/* Handles RDPGFX_DELETE_SURFACE_PDU, freeing a surface and releasing its AVC decoder. */
static int
handle_delete_surface(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint16_t surface_id;
	size_t index;
	int found;

	/* Requires the 2-byte surfaceId field. */
	if (body_len < 2U)
		return RDP_ERR_PROTO;

	/* Ignores requests to delete a surface identifier that does not exist. */
	surface_id = read_u16_le(body + 0U);
	found = find_surface_index(gfx, surface_id, &index);
	if (found == 0)
		return RDP_OK;

	/* Releases the surface's H.264 decoder handle before freeing its pixels. */
	if (gfx->ops.avc_release != NULL)
		gfx->ops.avc_release(gfx->user, surface_id);

	/* Frees the surface pixels and compacts the sorted surface table. */
	free(gfx->surfaces[index].pixels);
	gfx->surface_bytes -= gfx->surfaces[index].byte_size;
	if (index + 1U < gfx->surface_count) {
		memmove(&gfx->surfaces[index],
			&gfx->surfaces[index + 1U],
			(gfx->surface_count - index - 1U) * sizeof(gfx->surfaces[0]));
	}

	/* Forgets the last slot of the table. */
	gfx->surface_count--;

	/* Succeeded: surface removed. */
	return RDP_OK;
}

/* Handles RDPGFX_START_FRAME_PDU, recording the active frame identifier. */
static int
handle_start_frame(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint32_t frame_id;

	/* Requires timestamp (4) and frameId (4). */
	if (body_len < 8U)
		return RDP_ERR_PROTO;

	/* Remembers the logical frame identifier until its matching END_FRAME. */
	frame_id = read_u32_le(body + 4U);
	gfx->in_frame = 1;
	gfx->current_frame_id = frame_id;

	/* Succeeded: frame started. */
	return RDP_OK;
}

/* Clips a surface-space rectangle against an output-space clip box using 64-bit bounds. */
static int
clip_surface_rect_to_output(
	const struct gfx_surface *surface,
	uint16_t rect_left,
	uint16_t rect_top,
	uint16_t rect_right,
	uint16_t rect_bottom,
	uint32_t clip_left,
	uint32_t clip_top,
	uint32_t clip_right,
	uint32_t clip_bottom,
	uint32_t *out_sx,
	uint32_t *out_sy,
	uint16_t *out_left,
	uint16_t *out_top,
	uint16_t *out_right,
	uint16_t *out_bottom)
{
	uint64_t ox0;
	uint64_t oy0;
	uint64_t ox1;
	uint64_t oy1;
	uint64_t cx0;
	uint64_t cy0;
	uint64_t cx1;
	uint64_t cy1;

	/* Rejects empty source rectangles or empty clip boxes. */
	if (rect_left >= rect_right || rect_top >= rect_bottom)
		return 0;

	/* Rejects an empty clip box. */
	if (clip_left >= clip_right || clip_top >= clip_bottom)
		return 0;

	/* Translates surface coordinates into output space without 32-bit wrap. */
	ox0 = (uint64_t)surface->origin_x + (uint64_t)rect_left;
	oy0 = (uint64_t)surface->origin_y + (uint64_t)rect_top;
	ox1 = (uint64_t)surface->origin_x + (uint64_t)rect_right;
	oy1 = (uint64_t)surface->origin_y + (uint64_t)rect_bottom;

	/* Rejects rectangles that do not intersect the output clip box. */
	if (ox0 >= (uint64_t)clip_right || oy0 >= (uint64_t)clip_bottom)
		return 0;

	/* Rejects a rectangle left of or above the clip box. */
	if (ox1 <= (uint64_t)clip_left || oy1 <= (uint64_t)clip_top)
		return 0;

	/* Computes the clipped output bounds and matching source origin. */
	cx0 = ox0 < (uint64_t)clip_left ? (uint64_t)clip_left : ox0;
	cy0 = oy0 < (uint64_t)clip_top ? (uint64_t)clip_top : oy0;
	cx1 = ox1 > (uint64_t)clip_right ? (uint64_t)clip_right : ox1;
	cy1 = oy1 > (uint64_t)clip_bottom ? (uint64_t)clip_bottom : oy1;
	*out_sx = (uint32_t)(cx0 - (uint64_t)surface->origin_x);
	*out_sy = (uint32_t)(cy0 - (uint64_t)surface->origin_y);
	*out_left = (uint16_t)cx0;
	*out_top = (uint16_t)cy0;
	*out_right = (uint16_t)cx1;
	*out_bottom = (uint16_t)cy1;

	/* Succeeded: intersection with the output clip box is non-empty. */
	return 1;
}

/* Handles RDPGFX_END_FRAME_PDU, compositing dirty mapped surfaces and sending ack. */
static int
handle_end_frame(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint32_t frame_id;
	struct rdp_gfx_rect damaged;
	int damaged_valid;
	size_t i;
	struct gfx_surface *surface;
	uint32_t sx;
	uint32_t sy;
	uint16_t ol;
	uint16_t ot;
	uint16_t oright;
	uint16_t obottom;
	int non_empty;
	uint32_t cw;
	uint32_t ch;
	uint32_t y;
	uint8_t ack[20];
	int error;

	/* Requires the 4-byte frameId field. */
	if (body_len < 4U)
		return RDP_ERR_PROTO;

	/* Rejects END_FRAME without an active matching START_FRAME. */
	frame_id = read_u32_le(body + 0U);
	if (gfx->in_frame == 0)
		return RDP_ERR_PROTO;

	/* Refuses the end of another frame. */
	if (frame_id != gfx->current_frame_id)
		return RDP_ERR_PROTO;

	/* Closes the active frame before delivering pixels and acknowledgement. */
	gfx->in_frame = 0;

	/* Computes the output-space bounding rectangle of all dirty mapped surfaces. */
	memset(&damaged, 0, sizeof(damaged));
	damaged_valid = 0;
	if (gfx->output != NULL) {
		for (i = 0U; i < gfx->surface_count; i++) {
			surface = &gfx->surfaces[i];
			if (surface->mapped == 0 || surface->dirty_valid == 0)
				continue;

			/* Clips the surface dirty rectangle against the output framebuffer. */
			non_empty = clip_surface_rect_to_output(surface,
								surface->dirty.left,
								surface->dirty.top,
								surface->dirty.right,
								surface->dirty.bottom,
								0U,
								0U,
								gfx->output_width,
								gfx->output_height,
								&sx,
								&sy,
								&ol,
								&ot,
								&oright,
								&obottom);
			if (non_empty == 0)
				continue;

			/* Unions this surface's clipped damage into the frame damage rect. */
			if (damaged_valid == 0) {
				damaged.left = ol;
				damaged.top = ot;
				damaged.right = oright;
				damaged.bottom = obottom;
				damaged_valid = 1;
			} else {
				if (ol < damaged.left)
					damaged.left = ol;

				/* Widens the damage upward. */
				if (ot < damaged.top)
					damaged.top = ot;

				/* Widens the damage to the right. */
				if (oright > damaged.right)
					damaged.right = oright;

				/* Widens the damage downward. */
				if (obottom > damaged.bottom)
					damaged.bottom = obottom;
			}
		}

		/* Composites mapped surfaces overlapping damaged in ascending id order. */
		if (damaged_valid != 0) {
			for (i = 0U; i < gfx->surface_count; i++) {
				surface = &gfx->surfaces[i];
				if (surface->mapped == 0)
					continue;

				/* Intersects the mapped surface footprint with the damaged box. */
				non_empty = clip_surface_rect_to_output(surface,
									0U,
									0U,
									surface->width,
									surface->height,
									damaged.left,
									damaged.top,
									damaged.right,
									damaged.bottom,
									&sx,
									&sy,
									&ol,
									&ot,
									&oright,
									&obottom);
				if (non_empty == 0)
					continue;

				/* Copies the intersecting rows into the output framebuffer. */
				cw = (uint32_t)(oright - ol);
				ch = (uint32_t)(obottom - ot);
				for (y = 0U; y < ch; y++) {
					memcpy(gfx->output + (size_t)(ot + y) * (size_t)gfx->output_width + ol,
					       surface->pixels + (size_t)(sy + y) * (size_t)surface->width + sx,
					       (size_t)cw * sizeof(uint32_t));
				}
			}
		}

		/* Clears dirty rectangles on mapped surfaces now reflected in output. */
		for (i = 0U; i < gfx->surface_count; i++) {
			surface = &gfx->surfaces[i];
			if (surface->mapped != 0 && surface->dirty_valid != 0) {
				surface->dirty_valid = 0;
				surface->ever_presented = 1;
			}
		}
	}

	/* Delivers the completed output framebuffer and damaged bounds to the owner. */
	if (gfx->ops.frame != NULL) {
		error = gfx->ops.frame(gfx->user,
				       frame_id,
				       gfx->output,
				       (size_t)gfx->output_width,
				       gfx->output_width,
				       gfx->output_height,
				       &damaged);
		if (error != RDP_OK)
			return error;
	}

	/* Counts this decoded frame and sends RDPGFX_FRAME_ACKNOWLEDGE_PDU. */
	gfx->total_frames_decoded++;
	if (gfx->ops.send == NULL)
		return RDP_ERR_INVAL;

	/* Encodes the 20-byte frame acknowledgement with queueDepth = 0. */
	write_u16_le(ack + 0U, GFX_CMD_FRAME_ACKNOWLEDGE);
	write_u16_le(ack + 2U, 0U);
	write_u32_le(ack + 4U, (uint32_t)sizeof(ack));
	write_u32_le(ack + 8U, 0U);
	write_u32_le(ack + 12U, frame_id);
	write_u32_le(ack + 16U, gfx->total_frames_decoded);

	/* Transmits the frame acknowledgement PDU. */
	error = gfx->ops.send(gfx->user, ack, sizeof(ack));
	if (error != RDP_OK)
		return error;

	/* Succeeded: frame composited, delivered, and acknowledged. */
	return RDP_OK;
}

/* Handles RDPGFX_RESET_GRAPHICS_PDU, recreating the black output framebuffer. */
static int
handle_reset_graphics(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint32_t width;
	uint32_t height;
	uint32_t monitor_count;
	size_t pixel_count;
	uint32_t *new_output;
	size_t i;
	int error;

	/* Requires width (4), height (4), and monitorCount (4). */
	if (body_len < 12U)
		return RDP_ERR_PROTO;

	/* Parses the new output dimensions and monitor definition count. */
	width = read_u32_le(body + 0U);
	height = read_u32_le(body + 4U);
	monitor_count = read_u32_le(body + 8U);

	/* Enforces output bounds (200..8192 per side) and monitorCount <= 16. */
	if (width < GFX_OUTPUT_MIN_DIM || width > GFX_OUTPUT_MAX_DIM)
		return RDP_ERR_PROTO;

	/* Refuses a height outside the range. */
	if (height < GFX_OUTPUT_MIN_DIM || height > GFX_OUTPUT_MAX_DIM)
		return RDP_ERR_PROTO;

	/* Refuses more monitors than the protocol allows. */
	if (monitor_count > GFX_MAX_MONITORS)
		return RDP_ERR_PROTO;

	/* Ensures all declared 20-byte monitor definitions fit in the PDU body. */
	if ((size_t)monitor_count * 20U > body_len - 12U)
		return RDP_ERR_PROTO;

	/* Allocates and clears the new output framebuffer to opaque black. */
	pixel_count = (size_t)width * (size_t)height;
	new_output = (uint32_t *)malloc(pixel_count * sizeof(uint32_t));
	if (new_output == NULL)
		return RDP_ERR_NOMEM;

	/* Fills the new framebuffer. */
	fill_pixels_black(new_output, pixel_count);

	/* Installs the new output buffer while keeping existing surfaces and mappings. */
	free(gfx->output);
	gfx->output = new_output;
	gfx->output_width = width;
	gfx->output_height = height;

	/* Marks every mapped surface dirty so the next END_FRAME repaints it in full. */
	for (i = 0U; i < gfx->surface_count; i++) {
		if (gfx->surfaces[i].mapped != 0) {
			mark_surface_dirty(&gfx->surfaces[i],
					   0U,
					   0U,
					   gfx->surfaces[i].width,
					   gfx->surfaces[i].height);
		}
	}

	/* Notifies the owner of the new output dimensions. */
	if (gfx->ops.reset != NULL) {
		error = gfx->ops.reset(gfx->user, width, height);
		if (error != RDP_OK)
			return error;
	}

	/* Succeeded: output framebuffer reset. */
	return RDP_OK;
}

/* Handles RDPGFX_MAP_SURFACE_TO_OUTPUT_PDU, associating a surface with an origin. */
static int
handle_map_to_output(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint16_t surface_id;
	uint32_t origin_x;
	uint32_t origin_y;
	struct gfx_surface *surface;

	/* Requires surfaceId (2), reserved (2), outputOriginX (4), and outputOriginY (4). */
	if (body_len < 12U)
		return RDP_ERR_PROTO;

	/* Parses the surface identifier and output origin (ignoring reserved). */
	surface_id = read_u16_le(body + 0U);
	origin_x = read_u32_le(body + 4U);
	origin_y = read_u32_le(body + 8U);

	/* Ignores mapping requests for surfaces that do not exist. */
	surface = find_surface(gfx, surface_id);
	if (surface == NULL)
		return RDP_OK;

	/* Marks the full surface dirty when an already presented or moved surface remaps. */
	if (surface->ever_presented != 0 ||
	    (surface->mapped != 0 &&
	     (surface->origin_x != origin_x || surface->origin_y != origin_y))) {
		mark_surface_dirty(surface, 0U, 0U, surface->width, surface->height);
	}

	/* Records the surface-to-output mapping coordinates. */
	surface->mapped = 1;
	surface->origin_x = origin_x;
	surface->origin_y = origin_y;

	/* Succeeded: surface mapped to output. */
	return RDP_OK;
}

/* Handles RDPGFX_CAPS_CONFIRM_PDU, accepting only advertised versions 8.1 or 8.0. */
static int
handle_caps_confirm(
	struct rdp_gfx *gfx,
	const uint8_t *body,
	size_t body_len)
{
	uint32_t version;
	uint32_t caps_len;

	/* Requires version (4) and capsDataLength (4). */
	if (body_len < 8U)
		return RDP_ERR_PROTO;

	/* Parses the confirmed capability version and payload byte length. */
	version = read_u32_le(body + 0U);
	caps_len = read_u32_le(body + 4U);
	if ((size_t)caps_len > body_len - 8U)
		return RDP_ERR_PROTO;

	/* Accepts only version 8.1 or version 8.0, which this client advertises. */
	if (version != GFX_CAPVERSION_81 && version != GFX_CAPVERSION_8)
		return RDP_ERR_PROTO;

	/* Records the server-confirmed capability version. */
	gfx->confirmed_version = version;

	/* Succeeded: capability confirmation accepted. */
	return RDP_OK;
}

/* Dispatches a single graphics PDU by its command identifier. */
static int
dispatch_pdu(
	struct rdp_gfx *gfx,
	uint16_t cmd_id,
	const uint8_t *body,
	size_t body_len)
{
	int error;

	/* Routes known commands to their handlers and ignores unsupported advisory PDUs. */
	switch (cmd_id) {
	case GFX_CMD_WIRE_TO_SURFACE_1:
		error = handle_wire_to_surface_1(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_WIRE_TO_SURFACE_2:
		error = handle_wire_to_surface_2(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_DELETE_ENCODING_CONTEXT:
		break;
	case GFX_CMD_SOLIDFILL:
		error = handle_solidfill(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_SURFACE_TO_SURFACE:
		error = handle_surface_to_surface(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_SURFACE_TO_CACHE:
		error = handle_surface_to_cache(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_CACHE_TO_SURFACE:
		error = handle_cache_to_surface(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_EVICT_CACHE_ENTRY:
		error = handle_evict_cache_entry(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_CREATE_SURFACE:
		error = handle_create_surface(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_DELETE_SURFACE:
		error = handle_delete_surface(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_START_FRAME:
		error = handle_start_frame(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_END_FRAME:
		error = handle_end_frame(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_RESET_GRAPHICS:
		error = handle_reset_graphics(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_MAP_SURFACE_TO_OUTPUT:
		error = handle_map_to_output(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_CAPS_CONFIRM:
		error = handle_caps_confirm(gfx, body, body_len);
		if (error != RDP_OK)
			return error;

		break;
	case GFX_CMD_CACHE_IMPORT_REPLY:
	case GFX_CMD_MAP_SURFACE_TO_WINDOW:
	case GFX_CMD_MAP_SURFACE_TO_SCALED_OUTPUT:
	case GFX_CMD_MAP_SURFACE_TO_SCALED_WINDOW:
	default:
		break;
	}

	/* Succeeded: PDU handled. */
	return RDP_OK;
}
