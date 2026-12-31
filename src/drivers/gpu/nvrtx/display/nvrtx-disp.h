/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The records of the display channels (the takeover stage) that touch no
 * hardware.
 *
 * A display channel (the core channel and the window channels of the
 * Turing display) reads methods from a push buffer; this header names the
 * methods the driver sends, the objects it writes into the display's
 * instance memory (the hash table and the context DMA objects), and the
 * parameters the resource manager takes to make a channel.  The method
 * offsets and fields are those of the core (0xc57d), window (0xc57e) and
 * cursor (0xc57a) classes.  Everything here builds bytes in memory the
 * caller owns, so it is tested on the host.
 */

#ifndef DRIVERS_GPU_NVRTX_DISP_H
#define DRIVERS_GPU_NVRTX_DISP_H

#include <stddef.h>
#include <stdint.h>

#include "drivers/gpu/display/link.h"
#include "drivers/gpu/display/timing.h"

/*
 * Turing's channel classes; a channel's handle is its class in the high half
 * and its instance in the low half.  The driver takes a generation's classes
 * from its profile (nvrtx-private.h); these name Turing's for the records'
 * tests.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57d.h
 * (NVC57D_CORE_CHANNEL_DMA) and clc57e.h (NVC57E_WINDOW_CHANNEL_DMA).
 */
#define NVRTX_DISP_CLASS_CORE		0xc57dU
#define NVRTX_DISP_CLASS_WINDOW		0xc57eU

/*
 * Turing's cursor channel (a PIO channel, one for each head: no push buffer,
 * no objects).
 *
 * Value referenced: NVIDIA open-gpu-doc classes/display/clc57a.h
 * (NVC57A_CURSOR_IMM_CHANNEL_PIO).
 */
#define NVRTX_DISP_CLASS_CURSOR		0xc57aU

/*
 * The channel numbers the hash table knows a channel by: the core is 0,
 * window w is 1 + w.
 *
 * Values referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/inc/swref/published/disp/v03_00/dev_disp.h
 * (NV_PDISP_CHN_NUM_CORE, NV_PDISP_CHN_NUM_WIN).
 */
#define NVRTX_DISP_CHID_CORE		0U
#define NVRTX_DISP_CHID_WINDOW_FIRST	1U

/*
 * The handles of the two context DMA objects every channel has: the
 * notifiers and the whole VRAM.
 *
 * Values referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/handles.h
 * (NV50_DISP_HANDLE_SYNCBUF, NV50_DISP_HANDLE_VRAM).
 */
#define NVRTX_DISP_HANDLE_SYNC		0xf0000000U
#define NVRTX_DISP_HANDLE_VRAM		0xf0000001U

/*
 * The hash table at the start of the instance memory: 1024 entries of 8
 * bytes.
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/engine/disp/tu102.c (ramht_size) and
 * drivers/gpu/drm/nouveau/nvkm/core/ramht.c (nvkm_ramht_update, the entry's
 * two words).
 */
#define NVRTX_DISP_RAMHT_BYTES		0x2000U
#define NVRTX_DISP_RAMHT_ENTRIES	1024U
#define NVRTX_DISP_RAMHT_BITS		10U
#define NVRTX_DISP_RAMHT_ENTRY_BYTES	8U

/*
 * One context DMA object: 24 bytes on a 16-byte step, after the hash table.
 *
 * Value referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/engine/dma/usergv100.c (gv100_dmaobj_bind,
 * the object's size).
 */
#define NVRTX_DISP_CONTEXT_DMA_BYTES	24U
#define NVRTX_DISP_CONTEXT_DMA_STEP	32U

/*
 * The resource manager's parameters: the push buffer's registration and a
 * channel's allocation.
 *
 * Values referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/sdk/nvidia/inc/ctrl/ctrl2080/ctrl2080internal.h
 * (NV2080_CTRL_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER_PARAMS) and
 * src/common/sdk/nvidia/inc/nvos.h
 * (NV50VAIO_CHANNELDMA_ALLOCATION_PARAMETERS).
 */
#define NVRTX_DISP_PUSHBUFFER_BYTES	56U
#define NVRTX_DISP_CHANNEL_BYTES	40U

/*
 * The resource manager's allocation of a PIO channel (the cursor's): its
 * instance, a notifier handle, a pointer.
 *
 * Value referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/sdk/nvidia/inc/nvos.h
 * (NV50VAIO_CHANNELPIO_ALLOCATION_PARAMETERS).
 */
#define NVRTX_DISP_PIO_CHANNEL_BYTES	16U

/*
 * The resource manager's request to assign an output resource to a display.
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c (the output resource's
 * acquire).
 */
#define NVRTX_DISP_ASSIGN_SOR_BYTES	80U
#define NVRTX_DISP_SOR_NONE		0xffffffffU

/*
 * The longest run of data one method header carries.
 *
 * Value referenced: NVIDIA open-gpu-doc classes/display/clc57d.h
 * (NVC57D_DMA_METHOD_COUNT).
 */
#define NVRTX_DISP_METHOD_COUNT_MAX	1023U

/*
 * The notifier's status (bits 31:30 of its first word): finished is 2, not
 * begun is 0.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57d.h
 * (NV_DISP_NOTIFIER__0_STATUS).
 */
#define NVRTX_DISP_NOTIFIER_STATUS_SHIFT	30U
#define NVRTX_DISP_NOTIFIER_FINISHED		2U

/*
 * The window's storage word for a pitch-linear surface on Turing (its layout
 * field); Ampere's window has none.
 *
 * Value referenced: NVIDIA open-gpu-doc classes/display/clc57e.h
 * (NVC57E_SET_STORAGE_MEMORY_LAYOUT_PITCH).
 */
#define NVRTX_DISP_STORAGE_PITCH_TURING		0x00000010U

/*
 * The window's storage word for a block-linear surface on Turing: the
 * memory layout field (bit 4) block linear (0), the block height in GOBs
 * as its log2 in bits 3:0 (0 for one GOB).
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57e.h
 * (NVC57E_SET_STORAGE_BLOCK_HEIGHT, NVC57E_SET_STORAGE_MEMORY_LAYOUT_BLOCKLINEAR).
 */
#define NVRTX_DISP_STORAGE_BLOCK_HEIGHT_MASK	0x0000000fU

/*
 * The window's pixel formats: A8R8G8B8 is B, G, R, A in memory (BGRA8888),
 * A8B8G8R8 is R, G, B, A.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57e.h
 * (NVC57E_SET_PARAMS_FORMAT_A8R8G8B8, NVC57E_SET_PARAMS_FORMAT_A8B8G8R8).
 */
#define NVRTX_DISP_FORMAT_A8R8G8B8		0xcfU
#define NVRTX_DISP_FORMAT_A8B8G8R8		0xd5U

/*
 * A push buffer's jump: the opcode in bits 31:29, the byte offset in bits
 * 11:2.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57d.h
 * (NVC57D_DMA_OPCODE_JUMP, NVC57D_DMA_JUMP_OFFSET).
 */
#define NVRTX_DISP_JUMP				0x20000000U
#define NVRTX_DISP_JUMP_OFFSET_MASK		0x00000ffcU

/*
 * The core channel's methods.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57d.h.
 */
#define NVRTX_CORE_UPDATE			0x0200U
#define NVRTX_CORE_SET_CONTEXT_DMA_NOTIFIER	0x0208U
#define NVRTX_CORE_SET_NOTIFIER_CONTROL		0x020cU
#define NVRTX_CORE_SET_INTERLOCK_FLAGS		0x0218U
#define NVRTX_CORE_SOR_SET_CONTROL		0x0300U
#define NVRTX_CORE_SOR_STRIDE			0x0020U
#define NVRTX_CORE_WINDOW_SET_CONTROL		0x1000U
#define NVRTX_CORE_WINDOW_FORMAT_BOUNDS		0x1004U
#define NVRTX_CORE_WINDOW_USAGE_BOUNDS		0x1010U
#define NVRTX_CORE_WINDOW_STRIDE		0x0080U
#define NVRTX_CORE_HEAD_FIRST			0x2000U
#define NVRTX_CORE_HEAD_STRIDE			0x0400U

/*
 * The head methods the takeover sets, as offsets inside one head's block.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57d.h.
 */
#define NVRTX_HEAD_PROCAMP			0x000U
#define NVRTX_HEAD_CONTROL_OUTPUT_RESOURCE	0x004U
#define NVRTX_HEAD_CONTROL			0x008U
#define NVRTX_HEAD_PIXEL_CLOCK			0x00cU
#define NVRTX_HEAD_DITHER_CONTROL		0x018U
#define NVRTX_HEAD_DISPLAY_ID			0x020U
#define NVRTX_HEAD_PIXEL_CLOCK_MAX		0x028U
#define NVRTX_HEAD_USAGE_BOUNDS			0x030U
#define NVRTX_HEAD_VIEWPORT_SIZE_IN		0x04cU
#define NVRTX_HEAD_VIEWPORT_SIZE_OUT		0x058U
#define NVRTX_HEAD_RASTER_SIZE			0x064U
#define NVRTX_HEAD_RASTER_SYNC_END		0x068U
#define NVRTX_HEAD_RASTER_BLANK_END		0x06cU
#define NVRTX_HEAD_RASTER_BLANK_START		0x070U
#define NVRTX_HEAD_RASTER_VERT_BLANK2		0x074U
#define NVRTX_HEAD_CONTEXT_DMA_CURSOR		0x088U
#define NVRTX_HEAD_OFFSET_CURSOR		0x090U
#define NVRTX_HEAD_CONTROL_CURSOR		0x09cU
#define NVRTX_HEAD_CONTROL_CURSOR_COMPOSITION	0x0a0U
#define NVRTX_HEAD_CURSOR_COLOR_NORM_SCALE	0x228U
#define NVRTX_HEAD_CONTEXT_DMA_OLUT		0x288U

/* How many head methods the takeover reads from the armed state, and where each is in the copy. */
#define NVRTX_DISP_HEAD_COPIED			15U
#define NVRTX_DISP_ARMED_VIEWPORT_IN		0U
#define NVRTX_DISP_ARMED_VIEWPORT_OUT		1U
#define NVRTX_DISP_ARMED_RASTER_SIZE		2U
#define NVRTX_DISP_ARMED_SYNC_END		3U
#define NVRTX_DISP_ARMED_BLANK_END		4U
#define NVRTX_DISP_ARMED_BLANK_START		5U
#define NVRTX_DISP_ARMED_VERT_BLANK2		6U
#define NVRTX_DISP_ARMED_CONTROL		7U
#define NVRTX_DISP_ARMED_PIXEL_CLOCK		8U
#define NVRTX_DISP_ARMED_DITHER			11U
#define NVRTX_DISP_ARMED_OUTPUT_RESOURCE	14U

/*
 * An output resource's control: the owner heads in bits 7:0, the protocol in
 * bits 11:8.
 *
 * Value referenced: NVIDIA open-gpu-doc classes/display/clc57d.h
 * (NVC57D_SOR_SET_CONTROL_PROTOCOL).
 */
#define NVRTX_DISP_SOR_PROTOCOL_SHIFT		8U

/*
 * The parameters of a head's mode set (the view, mode, dither, procamp and
 * output-resource methods for one head).
 *
 * active is the visible size (width in bits 15:0, height in 31:16), which
 * is the viewport's output size (its input is the picture's size, which the
 * head's scaler enlarges to it); the raster words are the methods' values;
 * clock_hz the pixel clock; dither and output_resource the methods' values.
 *
 * Procedure referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/dispnv50/head907d.c and headc57d.c (the head's
 * methods).
 */
struct nvrtx_disp_mode {
	uint32_t active;
	uint32_t raster_size;
	uint32_t sync_end;
	uint32_t blank_end;
	uint32_t blank_start;
	uint32_t vert_blank2;
	uint32_t clock_hz;
	uint32_t dither;
	uint32_t output_resource;
};

/*
 * The cursor's image: 64 by 64 pixels of A8R8G8B8 (premultiplied), rows
 * packed, on a 256-byte boundary of the VRAM (the core's cursor size W64_H64).
 *
 * Value referenced: NVIDIA open-gpu-doc classes/display/clc57d.h
 * (NVC57D_HEAD_SET_CONTROL_CURSOR_SIZE_W64_H64).
 */
#define NVRTX_DISP_CURSOR_SIDE			64U
#define NVRTX_DISP_CURSOR_BYTES			(NVRTX_DISP_CURSOR_SIDE * NVRTX_DISP_CURSOR_SIDE * 4U)

/*
 * The cursor channel's registers, from its user area: the free entries, the
 * update and the position.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57a.h
 * (NVC57A_FREE, NVC57A_UPDATE, NVC57A_SET_CURSOR_HOT_SPOT_POINT_OUT).
 */
#define NVRTX_CURSOR_FREE			0x008U
#define NVRTX_CURSOR_FREE_COUNT_MASK		0x3fU
#define NVRTX_CURSOR_UPDATE			0x200U
#define NVRTX_CURSOR_POINT_OUT			0x208U

/*
 * The head's frame counter: bits 31:16 of the raster generator's position
 * (RG_DPCA).
 *
 * Values referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/inc/swref/published/disp/v03_00/dev_disp.h
 * (NV_PDISP_RG_DPCA_FRM_CNT).
 */
#define NVRTX_DISP_FRAME_COUNT_SHIFT		16U
#define NVRTX_DISP_FRAME_COUNT_MASK		0xffffU

/*
 * The window channel's methods.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57e.h.
 */
#define NVRTX_WINDOW_UPDATE			0x200U
#define NVRTX_WINDOW_SET_CONTEXT_DMA_NOTIFIER	0x21cU
#define NVRTX_WINDOW_SET_NOTIFIER_CONTROL	0x220U
#define NVRTX_WINDOW_SET_SIZE			0x224U
#define NVRTX_WINDOW_SET_STORAGE		0x228U
#define NVRTX_WINDOW_SET_PARAMS			0x22cU
#define NVRTX_WINDOW_SET_PLANAR_STORAGE		0x230U
#define NVRTX_WINDOW_SET_CONTEXT_DMA_ISO	0x240U
#define NVRTX_WINDOW_SET_OFFSET			0x260U
#define NVRTX_WINDOW_SET_POINT_IN		0x290U
#define NVRTX_WINDOW_SET_SIZE_IN		0x298U
#define NVRTX_WINDOW_SET_SIZE_OUT		0x2a4U
#define NVRTX_WINDOW_SET_COMPOSITION_CONTROL	0x2ecU
#define NVRTX_WINDOW_SET_PRESENT_CONTROL	0x308U
#define NVRTX_WINDOW_SET_INTERLOCK_FLAGS	0x370U
#define NVRTX_WINDOW_SET_FMT_COEFFICIENT	0x400U
#define NVRTX_WINDOW_SET_CONTEXT_DMA_ILUT	0x444U

/*
 * A push buffer being written: the memory, how many words fit, how many are written.
 *
 * The words are written in the GPU's (little-endian) order.  A write past
 * the end writes nothing and sets the overflow flag, so a builder never
 * returns an error and the caller checks once before it moves the channel's
 * put.
 */
struct nvrtx_push {
	uint8_t *bytes;
	uint32_t capacity;
	uint32_t count;
	int overflow;
};

/*
 * The step of a surface's pitch the window takes (it is given the pitch in
 * these units).
 *
 * Value referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/wndwc57e.c
 * (wndwc57e_image_set, the planar storage's pitch).
 */
#define NVRTX_DISP_PITCH_UNIT		64U

/*
 * One surface a window shows: 32-bit pixels in the VRAM.
 *
 * The offset is the surface's VRAM address (a multiple of 256), the pitch
 * the bytes from one row to the next (a multiple of 64), the handle the
 * context DMA object the window reads it through, the format the window's
 * pixel format (NVRTX_DISP_FORMAT_*).  block_linear is nonzero for a
 * block-linear surface (Turing's window only), its rows then rows of GOBs
 * pitch bytes wide and its blocks 2^block_height GOBs tall; zero for
 * linear rows.
 */
struct nvrtx_disp_surface {
	uint64_t offset;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t handle;
	uint32_t format;
	int block_linear;
	uint32_t block_height;
};

/* The head methods the takeover reads from the armed state, in the order of the NVRTX_DISP_ARMED_ indexes. */
extern const uint32_t nvrtx_disp_head_copied[NVRTX_DISP_HEAD_COPIED];

void nvrtx_push_init(struct nvrtx_push *push, uint8_t *bytes, uint32_t capacity);
void nvrtx_push_method(struct nvrtx_push *push, uint32_t method, const uint32_t *values, uint32_t count);
void nvrtx_push_one(struct nvrtx_push *push, uint32_t method, uint32_t value);
void nvrtx_push_jump(struct nvrtx_push *push, uint32_t offset);

uint32_t nvrtx_disp_ramht_hash(uint32_t chid, uint32_t handle);
void nvrtx_disp_ramht_entry(uint8_t *entry, uint32_t handle, uint32_t chid, uint32_t client, uint32_t object_offset);
void nvrtx_disp_context_dma(uint8_t *object, uint64_t start, uint64_t limit);
void nvrtx_disp_pushbuffer_params(uint8_t *params, uint64_t bus_address, uint32_t size, uint32_t class_number, uint32_t instance);
void nvrtx_disp_channel_params(uint8_t *params, uint32_t instance);
void nvrtx_disp_pio_pushbuffer_params(uint8_t *params, uint32_t class_number, uint32_t instance);
void nvrtx_disp_pio_channel_params(uint8_t *params, uint32_t instance);
void nvrtx_disp_assign_sor_params(uint8_t *params, uint32_t display_id, uint32_t exclude_mask);
uint32_t nvrtx_disp_assign_sor_result(const uint8_t *params, uint32_t display_id);

void nvrtx_disp_core_init(struct nvrtx_push *push, uint32_t window_mask);
void nvrtx_disp_core_sor(struct nvrtx_push *push, uint32_t sor, uint32_t control);
void nvrtx_disp_core_owners(struct nvrtx_push *push, uint32_t window_mask);
void nvrtx_disp_core_head_planes_off(struct nvrtx_push *push, uint32_t head);
void nvrtx_disp_core_display_id(struct nvrtx_push *push, uint32_t head, uint32_t display_id);
void nvrtx_disp_core_head_mode(struct nvrtx_push *push, uint32_t head, const struct nvrtx_disp_mode *mode);
void nvrtx_disp_mode_from_armed(const uint32_t *armed, struct nvrtx_disp_mode *mode);
void nvrtx_disp_core_update(struct nvrtx_push *push, uint32_t notifier_offset, uint32_t window_interlock);
void nvrtx_disp_core_cursor_set(struct nvrtx_push *push, uint32_t head, uint32_t handle, uint64_t offset);
void nvrtx_disp_core_cursor_clear(struct nvrtx_push *push, uint32_t head);
void nvrtx_disp_core_update_cursor(struct nvrtx_push *push, uint32_t notifier_offset);
uint32_t nvrtx_disp_cursor_point(int32_t x, int32_t y);
uint32_t nvrtx_disp_cursor_pixel(uint32_t pixel, int rgba);
uint32_t nvrtx_disp_frame_advance(uint32_t last, uint32_t now);

void nvrtx_disp_window_image(struct nvrtx_push *push, const struct nvrtx_disp_surface *surface);
void nvrtx_disp_window_defaults(struct nvrtx_push *push);
void nvrtx_disp_window_flip(struct nvrtx_push *push, uint64_t offset, uint32_t notifier_offset);
void nvrtx_disp_window_update(struct nvrtx_push *push, int with_core, uint32_t window);

uint32_t nvrtx_disp_band_color(uint32_t band);


/*
 * The display's own resource-manager client and its device and subdevice (the
 * display-client stage): the channels and the display's objects belong to it,
 * and the low 14 bits of its handle are in every hash-table entry of the
 * display's instance memory.
 *
 * Procedure referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c (the display's own
 * client).
 */
#define NVRTX_DISP_CLIENT			0xc1d00001U
#define NVRTX_DISP_DEVICE			0xde1d0000U
#define NVRTX_DISP_SUBDEVICE			0x5d1d0000U

/* The common display object under the device: the display controls go to it (its handle is the driver's name for it). */
#define NVRTX_DISP_COMMON			0x00730000U

/*
 * The window-immediate class, the event class, and the windows a Turing
 * display has.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/display/clc57b.h
 * (NVC57B_WINDOW_IMM_CHANNEL_DMA) and Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/nvrm/event.h
 * (NV01_EVENT_KERNEL_CALLBACK_EX) and
 * drivers/gpu/drm/nouveau/dispnv50/corec57d.c (corec57d_init, the windows
 * it bounds).
 */
#define NVRTX_DISP_CLASS_WIMM			0xc57bU
#define NVRTX_DISP_CLASS_EVENT			0x007eU
#define NVRTX_DISP_WINDOWS			8U

/*
 * The first word of the notifiers' and the VRAM's context DMA objects: the
 * VRAM, read and write, small pages.
 *
 * Value referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/engine/dma/usergv100.c (gv100_dmaobj_new,
 * the first word's flags).
 */
#define NVRTX_DISP_CONTEXT_DMA_FLAGS		0x00000045U

/*
 * An output whose resource is a SOR (the resource manager's output type),
 * and the most heads a display has.
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/nvrm/disp.h
 * (NV0073_CTRL_SPECIFIC_OR_TYPE_SOR) and NVIDIA open-gpu-kernel-modules
 * 570.144 src/common/inc/swref/published/disp/v03_00/dev_disp.h
 * (NV_PDISP_FE_HW_SYS_CAP_HEAD_EXISTS__SIZE_1).
 */
#define NVRTX_DISP_OUTPUT_SOR			2U
#define NVRTX_DISP_HEAD_MAX			8U

/*
 * The context DMA object a window reads the shown surface through (all the
 * VRAM, large pages): its handle, and the first word of the object.
 *
 * Value referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/engine/dma/usergv100.c (gv100_dmaobj_new,
 * the first word's flags).
 */
#define NVRTX_DISP_HANDLE_FB			0xfb000000U
#define NVRTX_DISP_CONTEXT_DMA_FB_FLAGS		0x00000005U

/*
 * The context DMA object a window reads a block-linear surface through:
 * all the VRAM, large pages, and its kind block linear (bit 20).  The
 * window reads a block-linear surface's GOBs in the order the 3D engine
 * writes them only through an object of that kind.  The handle is the
 * window's object base with the memory kind of the block-linear surfaces
 * the window takes from Turing on in its low byte.
 *
 * Values referenced: Linux v6.12
 * drivers/gpu/drm/nouveau/dispnv50/wndw.c (nv50_wndw_ctxdma_new, an object
 * for each memory kind, large pages), dispnv50/handles.h
 * (NV50_DISP_HANDLE_WNDW_CTX), dispnv50/wndwc57e.c (wndwc57e_modifiers,
 * kind 0x06) and nvkm/engine/dma/usergv100.c (gv100_dmaobj_new, bit 20 for
 * a kind other than pitch).
 */
#define NVRTX_DISP_HANDLE_FB_BLOCK_LINEAR	0xfb000006U
#define NVRTX_DISP_CONTEXT_DMA_BL_FLAGS		0x00100045U

/*
 * A LUT's bytes: a 32-byte header and 1025 entries of 8 bytes.
 *
 * Value referenced: Linux v6.19 drivers/gpu/drm/nouveau/dispnv50/headc57d.c
 * (headc57d_olut_load) and lut.c (nv50_lut_init).
 */
#define NVRTX_DISP_LUT_BYTES			0x2008U

/*
 * The event objects' parameters, the client-side flag of their
 * notification, and a repeated notification's parameters.
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/nvrm/event.h
 * (NV0005_ALLOC_PARAMETERS, NV01_EVENT_CLIENT_RM,
 * NV2080_CTRL_EVENT_SET_NOTIFICATION_PARAMS,
 * NV2080_CTRL_EVENT_SET_NOTIFICATION_ACTION_REPEAT).
 */
#define NVRTX_DISP_EVENT_BYTES			24U
#define NVRTX_DISP_EVENT_CLIENT			0x04000000U
#define NVRTX_DISP_NOTIFICATION_BYTES		20U
#define NVRTX_DISP_NOTIFY_REPEAT		2U

/*
 * One mode's timing as a display mode gives it: the visible size, the sync
 * start and end and the total of each direction, the clock in kHz, and
 * whether each sync is negative.
 */
struct nvrtx_disp_timing {
	uint32_t hdisplay;
	uint32_t hsync_start;
	uint32_t hsync_end;
	uint32_t htotal;
	uint32_t vdisplay;
	uint32_t vsync_start;
	uint32_t vsync_end;
	uint32_t vtotal;
	uint32_t clock_khz;
	int nhsync;
	int nvsync;
};

/* What the EDID says of the sink: an HDMI sink, with audio, and its capabilities for the resource manager. */
struct nvrtx_disp_sink {
	int hdmi;
	int audio;
	uint32_t caps;
};

/*
 * The first commit on the head the firmware lit: the head, the SOR and
 * display id that drive it, the protocol the SOR is given, the mode, and
 * the viewport's input size (width in bits 15:0, height in 31:16): the size
 * of the picture the window shows, which the head's scaler enlarges to the
 * mode's visible size when it is smaller, as the firmware does with a
 * console smaller than the monitor's mode.
 */
struct nvrtx_disp_first {
	uint32_t head;
	uint32_t sor;
	uint32_t display_id;
	uint32_t protocol;
	struct nvrtx_disp_mode mode;
	uint32_t view_in;
};

/*
 * The connector types the resource manager reports for an output (the type
 * of the first connector in its connector data), which are the BIOS's DCB
 * connector types; NONE when it reports no connector.
 *
 * Values referenced: Linux v6.12
 * drivers/gpu/drm/nouveau/include/nvkm/subdev/bios/conn.h (DCB_CONNECTOR_*)
 * and drivers/gpu/drm/nouveau/nvkm/engine/disp/r535.c (r535_conn_new, the
 * type taken from NV0073_CTRL_SPECIFIC_GET_CONNECTOR_DATA_PARAMS).
 */
#define NVRTX_DISP_CONNECTOR_DVI_I		0x30U
#define NVRTX_DISP_CONNECTOR_DVI_D		0x31U
#define NVRTX_DISP_CONNECTOR_DP			0x46U
#define NVRTX_DISP_CONNECTOR_MINI_DP		0x48U
#define NVRTX_DISP_CONNECTOR_HDMI_0		0x60U
#define NVRTX_DISP_CONNECTOR_HDMI_1		0x61U
#define NVRTX_DISP_CONNECTOR_HDMI_C		0x63U
#define NVRTX_DISP_CONNECTOR_USB_C		0x71U
#define NVRTX_DISP_CONNECTOR_NONE		0xffU

/*
 * The largest visible size a mode of the takeover's head may have, each
 * way (a Volta or later head's raster and a window's size are wider, the
 * frames are kept at most this large).
 */
#define NVRTX_DISP_MODE_SIDE_MAX		8192U

/*
 * What a DisplayPort sink's receiver capabilities (its DPCD) say, as the
 * link's choice needs them.
 *
 * max_rate is the rate code of the sink's highest link rate (0x06, 0x0a,
 * 0x14 or 0x1e: the rate in units of 27 MHz of the link symbol clock) and
 * max_lanes the lanes it takes (1, 2 or 4).  port_type is the type of the
 * first downstream port when the sink is a branch device (a converter) and
 * 0 otherwise; dfp_max_tmds_khz is the TMDS clock that port can carry, 0
 * when the link alone bounds the clock.  A port that is a dual-mode DP++
 * port is taken as HDMI here; the caller zeroes the clock when the EDID
 * says the input is a digital DisplayPort one.
 */
struct nvrtx_dp_caps {
	uint32_t revision;
	uint32_t max_rate;
	uint32_t max_lanes;
	int enhanced_framing;
	int tps3;
	int tps4;
	int branch;
	uint32_t port_type;
	uint32_t dfp_max_tmds_khz;
	uint32_t sink_count;
};

/* One DisplayPort link: the lanes and the rate code. */
struct nvrtx_dp_link {
	uint32_t lanes;
	uint32_t rate;
};

/* What a single-stream mode needs in the transmitter: the watermark and the blank symbols. */
struct nvrtx_dp_stream {
	uint32_t watermark;
	uint32_t hblank_symbols;
	uint32_t vblank_symbols;
};

/*
 * One AUX transfer through whoever carries it (the resource manager, or a
 * test's fake sink).
 *
 * transfer sends the request code with the address and moves up to *length
 * bytes (a read fills data, a write takes it); it stores in *length the bytes
 * moved and in *reply the sink's answer (NVRTX_DP_REPLY_*), and returns 0
 * when an answer came, or the error when none did.  A length of 0 is an
 * address-only transaction.  pause_us waits the given microseconds.
 */
struct nvrtx_dp_aux_ops {
	void *context;
	int (*transfer)(void *context, uint32_t command, uint32_t address,
			uint8_t *data, uint32_t *length, uint32_t *reply);
	void (*pause_us)(void *context, uint32_t microseconds);
};

/*
 * The answers of an AUX transfer: the sink's acknowledgement, a refusal, a
 * request to ask again, and the same two for an I2C transaction the sink
 * forwards.
 *
 * Values referenced: VESA DisplayPort 1.4 (AUX reply commands), as
 * Linux v7.2 include/drm/display/drm_dp.h (DP_AUX_NATIVE_REPLY_*,
 * DP_AUX_I2C_REPLY_*) shows them.
 */
#define NVRTX_DP_REPLY_ACK		0U
#define NVRTX_DP_REPLY_NACK		1U
#define NVRTX_DP_REPLY_DEFER		2U
#define NVRTX_DP_REPLY_I2C_NACK		4U
#define NVRTX_DP_REPLY_I2C_DEFER	8U

/*
 * The DisplayPort link rate codes (the sink's 0x001 field), and the rates
 * the resource manager reports for the source's highest rate.
 *
 * Values referenced: VESA DisplayPort 1.4 (DPCD 0x001) as Linux v7.2
 * include/drm/display/drm_dp.h (DP_LINK_BW_*) shows them; NVIDIA
 * open-gpu-kernel-modules 570.144 ctrl0073dp.h
 * (NV0073_CTRL_CMD_DP_GET_CAPS_MAX_LINK_RATE_*).
 */
#define NVRTX_DP_RATE_RBR		0x06U
#define NVRTX_DP_RATE_HBR		0x0aU
#define NVRTX_DP_RATE_HBR2		0x14U
#define NVRTX_DP_RATE_HBR3		0x1eU

/*
 * The controls' fields: the controls of the output resource's assignment, the
 * AUX channel, the link training and the single-stream setup, and their
 * parameter lengths.
 *
 * Values referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/sdk/nvidia/inc/ctrl/ctrl0073/ctrl0073dp.h
 * (NV0073_CTRL_CMD_DP_AUXCH_CTRL, NV0073_CTRL_DP_AUXCH_CTRL_PARAMS,
 * NV0073_CTRL_CMD_DP_CTRL, NV0073_CTRL_DP_CTRL_PARAMS,
 * NV0073_CTRL_CMD_DP_CONFIG_STREAM, NV0073_CTRL_CMD_DP_CONFIG_STREAM_PARAMS,
 * NV0073_CTRL_CMD_DP_SET_LANE_DATA, NV0073_CTRL_DP_LANE_DATA_PARAMS) and
 * ctrl0073dfp.h (NV0073_CTRL_CMD_DFP_ASSIGN_SOR) as copied in Linux v7.2
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/nvrm/disp.h and
 * r570/nvrm/disp.h.
 */
#define NVRTX_DISP_CTL_ASSIGN_SOR	0x00731152U
#define NVRTX_DISP_CTL_DP_AUX		0x00731341U
#define NVRTX_DISP_CTL_DP_TRAIN		0x00731343U
#define NVRTX_DISP_CTL_DP_LANE_DATA	0x00731346U
#define NVRTX_DISP_CTL_DP_STREAM	0x00731362U
#define NVRTX_DISP_CTL_DP_CAPS		0x00731369U
#define NVRTX_DISP_AUX_BYTES		48U
#define NVRTX_DISP_TRAIN_BYTES		28U
#define NVRTX_DISP_STREAM_BYTES		84U
#define NVRTX_DISP_CAPS_BYTES		64U
#define NVRTX_DISP_LANE_DATA_BYTES	44U

/* The most bytes one AUX transaction carries. */
#define NVRTX_DP_AUX_DATA_MAX		16U

/*
 * The training control's command and data words (what is set, and the lane
 * count and the rate code).
 *
 * Values referenced: NVIDIA open-gpu-kernel-modules 570.144 ctrl0073dp.h
 * (NV0073_CTRL_DP_CMD_SET_LANE_COUNT, _SET_LINK_BW, _SET_ENHANCED_FRAMING,
 * _TRAIN_PHY_REPEATER, _NO_LINK_TRAINING; NV0073_CTRL_DP_DATA_SET_LANE_COUNT,
 * _SET_LINK_BW, _TARGET) as copied in Linux v7.2
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/nvrm/disp.h and
 * r570/nvrm/disp.h.
 */
#define NVRTX_DP_TRAIN_SET_LANES	0x00000001U
#define NVRTX_DP_TRAIN_SET_RATE		0x00000002U
#define NVRTX_DP_TRAIN_NO_TRAINING	0x00000040U
#define NVRTX_DP_TRAIN_SET_ENHANCED	0x00000080U
#define NVRTX_DP_TRAIN_REPEATER		0x00002000U
#define NVRTX_DP_TRAIN_RATE_SHIFT	8U

/* The reply of an AUX transfer as its control reports it. */
struct nvrtx_disp_aux_reply {
	uint32_t type;
	uint32_t length;
	uint32_t retry_ms;
};

void nvrtx_disp_aux_params(uint8_t *params, uint32_t display_id, uint32_t command, uint32_t address, const uint8_t *data, uint32_t length);
void nvrtx_disp_aux_result(const uint8_t *params, uint8_t *data, uint32_t capacity, struct nvrtx_disp_aux_reply *reply);
void nvrtx_disp_dp_train_params(uint8_t *params, uint32_t display_id, uint32_t command, uint32_t data);
void nvrtx_disp_dp_train_result(const uint8_t *params, uint32_t *error, uint32_t *retry_ms);
void nvrtx_disp_dp_stream_params(uint8_t *params, uint32_t head, uint32_t sor, uint32_t dp_link, int enhanced, const struct nvrtx_dp_stream *stream);
void nvrtx_disp_dp_caps_params(uint8_t *params);
void nvrtx_disp_dp_caps_result(const uint8_t *params, uint32_t *max_link_rate, int *increased_watermark);

/*
 * The resource manager's event message (POST_EVENT): the event object's
 * handle, the notifier's index, the size of the data after the fixed part,
 * and where that data begins.  A hotplug notifier's data is the outputs
 * plugged and unplugged (two display masks), a DisplayPort interrupt's the
 * one output asking.
 *
 * Values referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/nvidia/generated/g_rpc-structures.h (rpc_post_event_v17_00) as copied
 * in Linux v7.2 drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/nvrm/event.h,
 * src/common/sdk/nvidia/inc/class/cl2080_notification.h
 * (NV2080_NOTIFIERS_HOTPLUG, NV2080_NOTIFIERS_DP_IRQ) and
 * ctrl/ctrl2080/ctrl2080event.h (Nv2080HotplugNotification,
 * Nv2080DpIrqNotification) as copied in r535/nvrm/disp.h.
 */
#define NVRTX_DISP_EVENT_HANDLE_AT	4U
#define NVRTX_DISP_EVENT_NOTIFY_AT	8U
#define NVRTX_DISP_EVENT_SIZE_AT	24U
#define NVRTX_DISP_EVENT_DATA_AT	29U
#define NVRTX_DISP_EVENT_WORDS		2U
#define NVRTX_DISP_NOTIFY_HOTPLUG	1U
#define NVRTX_DISP_NOTIFY_DP_IRQ	7U

/* One event message as decoded: its object, its notifier, and the first words of its data (word_count of them). */
struct nvrtx_disp_post_event {
	uint32_t handle;
	uint32_t notify;
	uint32_t data_size;
	uint32_t words[NVRTX_DISP_EVENT_WORDS];
	uint32_t word_count;
};

/*
 * What the display's service does about the changes of one pass, for the
 * output it drives: nothing; the monitor went (disconnected, the output
 * kept running); a monitor is there (read again, the link trained, the
 * output lit again); the receiver asks something (its request read); the
 * link is trained again in the mode shown; a try that failed lately waits
 * for its time; or another output changed (only said, one display is
 * shown).
 */
enum nvrtx_disp_hotplug_action {
	NVRTX_DISP_HOTPLUG_NONE = 0,
	NVRTX_DISP_HOTPLUG_GONE,
	NVRTX_DISP_HOTPLUG_THERE,
	NVRTX_DISP_HOTPLUG_IRQ,
	NVRTX_DISP_HOTPLUG_RETRAIN,
	NVRTX_DISP_HOTPLUG_WAIT,
	NVRTX_DISP_HOTPLUG_OTHER
};

/*
 * The service's memory between passes: the action that failed and is to be
 * tried again (NONE for none), how many tries in a row failed, and when the
 * next may run (microseconds of the clock the caller gives).  A failed try
 * is made again by itself after 1 s, then 2 s; after
 * NVRTX_DISP_HOTPLUG_TRIES failures only an event starts one (a receiver's
 * request after 4 s, then 8 s; a plug at once), which stops a converter
 * that keeps asking from training the link in a loop.
 */
struct nvrtx_disp_hotplug_state {
	enum nvrtx_disp_hotplug_action pending;
	uint32_t failures;
	uint64_t retry_us;
};

#define NVRTX_DISP_HOTPLUG_TRIES	3U
#define NVRTX_DISP_HOTPLUG_RETRY_US	1000000U

/*
 * One pass's facts: the output driven (its display id, 0 for none), the
 * outputs the events named as plugged, unplugged and asking (a DisplayPort
 * interrupt), the outputs the resource manager sees connected now (read
 * after the line settled), whether the driven output's monitor is counted
 * there, whether the driver lit it within the last
 * NVRTX_DISP_HOTPLUG_QUIET_US (a sink may pulse its line once the link is
 * trained), and the time.
 */
struct nvrtx_disp_hotplug_input {
	uint32_t driven;
	uint32_t plug;
	uint32_t unplug;
	uint32_t irq;
	uint32_t connected;
	int sink_there;
	int lit_recently;
	uint64_t now_us;
};

#define NVRTX_DISP_HOTPLUG_QUIET_US	2000000U

/*
 * What a receiver's request said (DPCD 0x200 to 0x204) as the service read
 * it: whether the sink answered, whether it is a branch device and how many
 * sinks it counts, whether the driver's link is up and its lanes all locked.
 */
struct nvrtx_disp_hotplug_request {
	int answered;
	int branch;
	uint32_t sink_count;
	int link_on;
	int lanes_ok;
};

/*
 * Where the console's copy goes on a surface of capacity_width by
 * capacity_height: the snapshot's part shown (its first column and row, its
 * width and height), of a snapshot larger than the surface its middle
 * across and, down, the middle lowered until the last row of text is in it.
 */
struct nvrtx_disp_mirror_place {
	uint32_t column;
	uint32_t row;
	uint32_t width;
	uint32_t height;
};

/*
 * What the display does when the GPU core asks whether the boot framebuffer
 * is shown again: answers from what the head shows (ANSWER), or brings the
 * mode takeover set and the console back first and says it is doing so
 * (FIRST_MODE).
 */
enum nvrtx_disp_console_step {
	NVRTX_DISP_CONSOLE_ANSWER = 0,
	NVRTX_DISP_CONSOLE_FIRST_MODE
};

/*
 * The facts of that question, read together under the node's locks: a lease
 * is held, the display is broken, the head is the firmware's with its
 * console kept and mapped, the window shows the console's surface, and the
 * first mode was already tried since the last lease ended.
 */
struct nvrtx_disp_console_facts {
	int leased;
	int broken;
	int firmware;
	int shows_console;
	int tried;
};

/* The display's events, the hotplug decisions and the console's copy (disp-records.c). */
int nvrtx_disp_post_event_decode(const uint8_t *payload, size_t length, struct nvrtx_disp_post_event *event);
int nvrtx_disp_post_event_masks(const struct nvrtx_disp_post_event *event, uint32_t *plug, uint32_t *unplug, uint32_t *irq);
enum nvrtx_disp_hotplug_action nvrtx_disp_hotplug_decide(const struct nvrtx_disp_hotplug_state *state, const struct nvrtx_disp_hotplug_input *input);
enum nvrtx_disp_hotplug_action nvrtx_disp_hotplug_request_verdict(const struct nvrtx_disp_hotplug_request *request, int sink_there);
void nvrtx_disp_hotplug_done(struct nvrtx_disp_hotplug_state *state, enum nvrtx_disp_hotplug_action action, int error, uint64_t now_us);
const char *nvrtx_disp_hotplug_name(enum nvrtx_disp_hotplug_action action);
enum nvrtx_disp_console_step nvrtx_disp_console_decide(const struct nvrtx_disp_console_facts *facts);
void nvrtx_disp_mirror_place(uint32_t snapshot_width, uint32_t snapshot_height, uint32_t text_bottom, uint32_t capacity_width, uint32_t capacity_height, struct nvrtx_disp_mirror_place *place);
uint64_t nvrtx_disp_row_hash(const uint32_t *row, uint32_t width);

/* The DisplayPort sink's record decoding and the link's arithmetic (dp-format.c). */
int nvrtx_dp_caps_decode(const uint8_t *receiver, size_t receiver_length, const uint8_t *port, size_t port_length, uint8_t sink_count, struct nvrtx_dp_caps *caps);
uint32_t nvrtx_dp_rate_khz(uint32_t rate);
uint32_t nvrtx_dp_source_rate(uint32_t max_link_rate_field);
unsigned nvrtx_dp_link_list(const struct nvrtx_dp_caps *caps, uint32_t source_rate, uint32_t pixel_khz, struct nvrtx_dp_link *list, unsigned capacity);
int nvrtx_dp_link_carries(const struct nvrtx_dp_link *link, uint32_t pixel_khz);
int nvrtx_dp_stream_compute(const struct nvrtx_disp_timing *timing, const struct nvrtx_dp_link *link, int enhanced, int increased, struct nvrtx_dp_stream *stream);
int nvrtx_dp_lanes_ok(const uint8_t *status, uint32_t lanes);
uint32_t nvrtx_dp_aux_command(int native, int read, int more);
int nvrtx_dp_aux_read(const struct nvrtx_dp_aux_ops *ops, uint32_t address, uint8_t *data, uint32_t length);
int nvrtx_dp_aux_write(const struct nvrtx_dp_aux_ops *ops, uint32_t address, const uint8_t *data, uint32_t length);
int nvrtx_dp_edid_read(const struct nvrtx_dp_aux_ops *ops, uint8_t *edid, uint32_t capacity, uint32_t *length);
void nvrtx_dp_train_words(const struct nvrtx_dp_link *link, int enhanced, uint32_t *command, uint32_t *data);

void nvrtx_disp_first_core_start(struct nvrtx_push *push);
void nvrtx_disp_first_core_mode(struct nvrtx_push *push, const struct nvrtx_disp_first *first);
void nvrtx_disp_first_core_release(struct nvrtx_push *push, uint32_t window_interlock);
void nvrtx_disp_first_core_off(struct nvrtx_push *push, uint32_t head, uint32_t sor);
void nvrtx_disp_first_core_view(struct nvrtx_push *push, uint32_t head, uint32_t view_in, uint32_t view_out);
void nvrtx_disp_first_core_olut(struct nvrtx_push *push, uint32_t head, uint64_t offset);
void nvrtx_disp_first_window(struct nvrtx_push *push, uint32_t window, const struct nvrtx_disp_surface *surface, uint32_t storage, uint32_t notifier_offset, uint64_t ilut_offset);
void nvrtx_disp_first_window_flip(struct nvrtx_push *push, uint32_t window, const struct nvrtx_disp_surface *surface, uint32_t storage, uint32_t notifier_offset, int with_core);
void nvrtx_disp_first_mode(const struct nvrtx_disp_timing *timing, struct nvrtx_disp_mode *mode);
void nvrtx_disp_first_timing_from_armed(const uint32_t *armed, struct nvrtx_disp_timing *timing);
int nvrtx_disp_first_edid_timing(const uint8_t *edid, size_t length, struct nvrtx_disp_timing *timing);
void nvrtx_disp_first_edid_sink(const uint8_t *edid, size_t length, struct nvrtx_disp_sink *sink);
void nvrtx_disp_first_avi(uint32_t *words);
void nvrtx_disp_first_olut_fill(uint8_t *lut);
void nvrtx_disp_first_ilut_fill(uint8_t *lut);
void nvrtx_disp_first_event_params(uint8_t *params, uint32_t client, uint32_t notify);
void nvrtx_disp_first_notification_params(uint8_t *params, uint32_t notify);
void nvrtx_disp_first_display_params(uint8_t *params, size_t length, uint32_t display_id);
void nvrtx_disp_context_dma_flags(uint8_t *object, uint32_t flags, uint64_t start, uint64_t limit);
void nvrtx_disp_first_link_caps(uint32_t connector, int dual_link, uint32_t lit_khz, struct gpu_link_caps *caps);
void nvrtx_disp_first_timing_from_mode(const struct gpu_display_timing *mode, struct nvrtx_disp_timing *timing);
void nvrtx_disp_first_mode_from_timing(const struct nvrtx_disp_timing *timing, struct gpu_display_timing *mode);

#endif
