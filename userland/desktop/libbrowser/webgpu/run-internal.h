/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the part that runs WebGPU on Vulkan: the Vulkan device of one
 * session, what its GPU lets WebGPU be, its memory, the batches of commands it
 * sends, the staging memory they copy from and what waits for them to be over
 * before it is destroyed.  Only the run*.c files include this.
 *
 * The level of WebGPU a device offers ("core" or "compatibility") comes from
 * what the GPU can do, not from its name: every limit, feature and texture
 * format of the level has to be there.  The limits offered are the defaults
 * of that level, never larger, so that they say little about the machine.
 *
 * A run's device is used by one thread at a time (run.c's own, after its open).  Fallible functions return 0 or an
 * errno value: ENOMEM for memory or a limit, EIO for a lost device and ENOTSUP
 * for what the GPU cannot do.
 */

#ifndef KEILAND_BROWSER_WEBGPU_RUN_INTERNAL_H
#define KEILAND_BROWSER_WEBGPU_RUN_INTERNAL_H

#include "base/base.h"
#include "gpu/share.h"
#include "webgpu/backend.h"
#include "webgpu/format.h"
#include "webgpu/limits.h"
#include "webgpu/pipeline.h"
#include "webgpu/run.h"
#include "webgpu/set-form.h"
#include "webgpu/usage.h"

#include <vulkan/vulkan.h>

#include <stdint.h>

/* The most batches in flight at once, and their slots: one more holds the batch being recorded. */
#define WEBGPU_RUN_IN_FLIGHT	8U
#define WEBGPU_RUN_SLOTS	(WEBGPU_RUN_IN_FLIGHT + 1U)

/* The milliseconds the run waits for the GPU before it takes the device as lost. */
#define WEBGPU_RUN_WAIT_MOST	30000U

/* The staging memory the unfinished batches hold together, but for one place larger than it. */
#define WEBGPU_RUN_STAGING_MOST	((uint64_t)64U * 1024U * 1024U)

/* The most VkRenderPasses a run keeps. */
#define WEBGPU_RUN_PASSES_MOST	256U

/* What a piece of memory is for. */
enum webgpu_memory_kind {
	WEBGPU_MEMORY_GPU,		/* buffers the GPU alone uses */
	WEBGPU_MEMORY_IMAGE,		/* optimally tiled images, kept apart from buffers */
	WEBGPU_MEMORY_UPLOAD,		/* mapped, written by the CPU */
	WEBGPU_MEMORY_READBACK		/* mapped, read by the CPU */
};

/* One VkDeviceMemory: shared by the small pieces, or one large piece's own. */
struct webgpu_memory_block;

/*
 * One piece of memory handed out by webgpu_memory_take; a zeroed one holds
 * nothing.  It is given back by webgpu_memory_give.
 */
struct webgpu_memory {
	VkDeviceMemory memory;
	VkDeviceSize offset, size;	/* where the piece is in the memory, and its bytes */
	uint8_t *mapped;		/* the piece's first byte for UPLOAD and READBACK; NULL else */
	struct webgpu_memory_block *block;
	VkMemoryPropertyFlags flags;	/* of its memory type: a flush is needed without COHERENT */
};

/* Which levels' texture formats lack something on a GPU. */
#define WEBGPU_RUN_LACKS_CORE_FORMATS	(1U << 0)
#define WEBGPU_RUN_LACKS_COMPAT_FORMATS	(1U << 1)

/* The VkFormat chosen for each texture format, and what the formats give. */
struct webgpu_run_formats {
	VkFormat chosen[WEBGPU_FORMAT_COUNT];	/* VK_FORMAT_UNDEFINED where no VkFormat serves */
	uint32_t lacking;			/* WEBGPU_RUN_LACKS_ bits */
	uint32_t optional;			/* the optional features the formats give */
};

/* What a GPU has that decides which level and features it offers. */
struct webgpu_run_facts {
	VkPhysicalDeviceLimits limits;
	VkPhysicalDeviceFeatures features;
	uint64_t heap;			/* the bytes of the largest memory heap */
	uint32_t lacking;		/* WEBGPU_RUN_LACKS_ bits */
	uint32_t optional;		/* the optional features the formats give */
};

/* What a GPU offers to WebGPU. */
struct webgpu_run_offer {
	uint32_t features;		/* WEBGPU_FEATURE_ bits */
	struct webgpu_limits limits;
	int compatibility;		/* 1 for a "compatibility" device */
};

/*
 * One batch of commands: a slot's command pool, its one command buffer and the
 * fence its submit signals.  The slot is made at its first use and reused for
 * the batches WEBGPU_RUN_SLOTS numbers later.
 */
struct webgpu_batch {
	uint64_t serial;		/* the number of the batch it holds; 0 before its first */
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
};

/* One place in the staging memory: what the host writes, and the batch copies from. */
struct webgpu_staging {
	VkBuffer buffer;
	VkDeviceSize offset;		/* where the place begins in the buffer */
	uint8_t *mapped;		/* the place's first byte */
};

/* One staging buffer (run-staging.c). */
struct webgpu_staging_chunk;

/* One buffer of the GPU's, on the run's list while its object lives (run-buffer.c). */
struct webgpu_run_buffer {
	struct webgpu_run_buffer *next, *previous;
	struct webgpu_object *object;
	VkBuffer buffer;
	struct webgpu_memory memory;
	uint64_t size;			/* of the VkBuffer: a multiple of 4, never 0 */
	uint8_t cleared;		/* the contents are zero, or all of them are written */
};

/* How one level of one layer of an image of depth and stencil was left (run-barrier.c). */
struct webgpu_run_part {
	VkImageLayout layout;
	uint8_t written;		/* the last use of it wrote */
};

/* One texture of the GPU's, on the run's list while its object lives (run-texture.c). */
struct webgpu_run_texture {
	struct webgpu_run_texture *next, *previous;
	struct webgpu_object *object;
	VkImage image;
	struct webgpu_memory memory;
	VkFormat format;
	VkImageAspectFlags aspects;	/* of the VkImage */
	VkImageUsageFlags usage;
	struct webgpu_run_part *parts;	/* [level][layer] when both depth and stencil are in it, else NULL */
};

/* One compute pipeline the GPU has (run-pipeline.c). */
struct webgpu_run_pipeline;

/* The descriptor pools, the sets and the layouts of the shapes (run-sets.c). */
struct webgpu_run_sets;

/* How one attachment of a pass begins, ends and lies in memory. */
struct webgpu_run_attachment {
	uint8_t load, store;			/* VkAttachmentLoadOp, VkAttachmentStoreOp */
	uint8_t stencil_load, stencil_store;	/* of a depth-stencil one; else DONT_CARE */
	uint8_t resolved;			/* a color one is resolved at the end */
	VkImageLayout layout, resolve_layout;
};

/* What tells one VkRenderPass from another: all of it is compared, so it is zeroed before it is filled. */
struct webgpu_run_target {
	struct webgpu_target_layout targets;
	struct webgpu_run_attachment colors[WEBGPU_COLOR_TARGETS_MOST];
	struct webgpu_run_attachment depth;
};

/* One VkRenderPass of the cache (run-target.c). */
struct webgpu_run_pass;

struct webgpu_group;
struct webgpu_compute_pipeline;
struct webgpu_texture;
struct webgpu_view;
struct webgpu_sampler;
struct webgpu_step;
struct webgpu_texture_place;
struct webgpu_texture_write;
struct webgpu_extent;

/* What one change of use of a resource makes wait, and for what (run-barrier.c). */
struct webgpu_run_masks {
	VkPipelineStageFlags source, destination;
	VkAccessFlags source_access, destination_access;
};

/* The kinds of Vulkan objects that wait to be destroyed. */
enum webgpu_retired {
	WEBGPU_RETIRED_BUFFER,
	WEBGPU_RETIRED_IMAGE,
	WEBGPU_RETIRED_VIEW,
	WEBGPU_RETIRED_SAMPLER,
	WEBGPU_RETIRED_PIPELINE,
	WEBGPU_RETIRED_PIPELINE_LAYOUT,
	WEBGPU_RETIRED_SET_LAYOUT,
	WEBGPU_RETIRED_SET,
	WEBGPU_RETIRED_QUERY_POOL,
	WEBGPU_RETIRED_RENDER_PASS,
	WEBGPU_RETIRED_FRAMEBUFFER,
	WEBGPU_RETIRED_MEMORY
};

/* A view's VkImageView or a sampler's VkSampler, on the run's list while its object lives (run-texture.c). */
struct webgpu_run_handle {
	struct webgpu_run_handle *next, *previous;
	struct webgpu_object *object;
	enum webgpu_retired kind;	/* WEBGPU_RETIRED_VIEW or WEBGPU_RETIRED_SAMPLER */
	uint64_t handle;
};

/*
 * One session's Vulkan device.  The caller zeroes it before webgpu_run_device_open;
 * the parts above the device add their members here.
 */
struct webgpu_run {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkPhysicalDeviceLimits limits;
	VkPhysicalDeviceMemoryProperties memory;
	uint32_t features;		/* what is offered, WEBGPU_FEATURE_ bits */
	struct webgpu_limits offered;
	int compatibility;
	char vendor[16], architecture[16];	/* as GPUAdapterInfo gives them; "" when unknown */

	/* What the device was made with besides (run-device.c). */
	uint8_t narrow_views;		/* VK_KHR_maintenance2: a view may ask for less than its image's usage */
	uint8_t sliced_views;		/* VK_KHR_maintenance1: a 3d image may be drawn into slice by slice */
	uint8_t extended_formats;	/* shaderStorageImageExtendedFormats */
	uint8_t anisotropy;		/* samplerAnisotropy */
	uint64_t zero_clears;		/* the commands that zeroed parts of textures */

	/* The formats (run-format.c). */
	VkFormat formats[WEBGPU_FORMAT_COUNT];

	/* The memory (run-memory.c). */
	struct webgpu_memory_block *blocks;
	uint64_t memory_used;		/* the bytes of the pieces not given back */
	uint32_t allocations;		/* the VkDeviceMemory objects that live */

	/*
	 * The batches (run-submit.c), numbered from 1.  Those from completed + 1
	 * to submitted are in flight; the one numbered recording (submitted + 1)
	 * is being recorded while open is set.
	 */
	struct webgpu_batch batches[WEBGPU_RUN_SLOTS];
	uint64_t recording;
	uint64_t submitted;
	uint64_t completed;
	uint8_t open;
	uint8_t lost;			/* nothing more is recorded or sent; what was sent before may still run */
	uint8_t gpu_fault;		/* the loss is the GPU's: a lost device, or work not over within WEBGPU_RUN_WAIT_MOST */

	/* Called before a batch's fence is reset (run.c): returns once no other thread waits on it.  NULL without one. */
	void (*before_reset)(struct webgpu_run *run, uint64_t serial);

	/* The staging buffers (run-staging.c), and the one the small places are cut from. */
	struct webgpu_staging_chunk *chunks;
	struct webgpu_staging_chunk *chunk;

	/* What waits for its batch to be over (run-retire.c), in the order of the batches. */
	struct wb_vector retired;

	/* The buffers the GPU has (run-buffer.c) and its compute pipelines (run-pipeline.c). */
	struct webgpu_run_buffer *buffers;
	struct webgpu_run_pipeline *pipelines;

	/* Its VkRenderPasses, the one used last first (run-target.c). */
	struct webgpu_run_pass *passes;
	uint32_t pass_count;

	/*
	 * Its textures, views and samplers (run-texture.c, run-sampler.c), and
	 * the sampler of the textures used without one.
	 */
	struct webgpu_run_texture *textures;
	struct webgpu_run_handle *handles;
	VkSampler plain;

	/*
	 * The uses of the command being recorded (run-barrier.c): its scope, that
	 * of the buffers it must first fill with zeros, the barriers of one scope,
	 * and a buffer it writes whole, which needs no zeros.
	 */
	struct webgpu_scope *scope;
	struct webgpu_scope *zero_scope;
	struct wb_vector barriers;		/* struct webgpu_barrier */
	struct wb_vector buffer_barriers;	/* VkBufferMemoryBarrier */
	struct wb_vector image_barriers;	/* VkImageMemoryBarrier */
	const struct webgpu_object *overwritten;

	/* The descriptors (run-sets.c); NULL until the first is asked for. */
	struct webgpu_run_sets *sets;
};

/* Opening and closing the device (run-device.c). */
int webgpu_run_device_open(const struct webgpu_run_options *options, struct webgpu_run *run);
void webgpu_run_device_close(struct webgpu_run *run);
int webgpu_run_judge(const struct webgpu_run_facts *facts, int force, struct webgpu_run_offer *offer);
int webgpu_run_error(VkResult result);

/* The texture formats (run-format.c). */
void webgpu_run_formats(VkPhysicalDevice physical, struct webgpu_run_formats *formats);
VkFormat webgpu_run_format(const struct webgpu_run *run, enum webgpu_format format);

/* The memory (run-memory.c).  webgpu_memory_take may send the batch being recorded to get back memory that waits. */
int webgpu_memory_take(struct webgpu_run *run, const VkMemoryRequirements *requirements, enum webgpu_memory_kind kind, struct webgpu_memory *memory);
void webgpu_memory_give(struct webgpu_run *run, struct webgpu_memory *memory);
void webgpu_memory_close(struct webgpu_run *run);

/*
 * The batches (run-submit.c).  webgpu_run_record gives the command buffer of
 * the batch being recorded; a send, which the staging and the retiring may
 * make, ends it, so it is asked for again after either.
 */
int webgpu_run_record(struct webgpu_run *run, VkCommandBuffer *command);
int webgpu_run_send(struct webgpu_run *run);
int webgpu_run_batch_wait(struct webgpu_run *run, uint64_t serial, uint32_t milliseconds);
void webgpu_run_finished(struct webgpu_run *run, uint64_t serial);
int webgpu_run_drain(struct webgpu_run *run, uint32_t milliseconds);
int webgpu_run_result(struct webgpu_run *run, VkResult result);
void webgpu_run_lose(struct webgpu_run *run);
void webgpu_run_submit_close(struct webgpu_run *run);

/*
 * The staging memory (run-staging.c).  A place is written and its copy is
 * recorded before the next place is asked for, or anything is retired or sent.
 */
int webgpu_run_staging(struct webgpu_run *run, VkDeviceSize size, VkDeviceSize alignment, struct webgpu_staging *place);
int webgpu_run_staging_flush(struct webgpu_run *run);
void webgpu_run_staging_reclaim(struct webgpu_run *run);
uint64_t webgpu_run_staging_held(const struct webgpu_run *run);
int webgpu_run_staging_holds_single(const struct webgpu_run *run);
void webgpu_run_staging_close(struct webgpu_run *run);

/* What waits to be destroyed (run-retire.c).  A handle is given as a uint64_t; the memory, when given, is taken over. */
void webgpu_run_retire(struct webgpu_run *run, enum webgpu_retired kind, uint64_t handle, struct webgpu_memory *memory);
void webgpu_run_retire_set(struct webgpu_run *run, VkDescriptorPool pool, VkDescriptorSet set);
void webgpu_run_retire_reclaim(struct webgpu_run *run);
int webgpu_run_retire_holds_memory(const struct webgpu_run *run);
void webgpu_run_retire_close(struct webgpu_run *run);

/*
 * The backend of the device layer on a run (run-buffer.c), whose native is the
 * struct webgpu_run; webgpu_run_buffers_close frees what the objects still
 * alive have on the GPU, before the device is closed.
 */
extern const struct webgpu_backend webgpu_run_backend;
void webgpu_run_buffers_close(struct webgpu_run *run);
VkBuffer webgpu_run_buffer_of(const struct webgpu_object *object);

/*
 * The textures and their views (run-texture.c), and the handles the views and
 * samplers have.  run_texture_read_layout is the layout a shader reads a
 * texture in, run_texture_layout the one its part is in after the uses of a
 * scope.  The close comes after webgpu_run_submit_close.
 */
int webgpu_run_texture_make(struct webgpu_run *run, struct webgpu_texture *texture, const char **why);
void webgpu_run_texture_release(struct webgpu_run *run, struct webgpu_object *object);
int webgpu_run_view_make(struct webgpu_run *run, struct webgpu_view *view, const char **why);
int webgpu_run_handle_keep(struct webgpu_run *run, struct webgpu_object *object, enum webgpu_retired kind, uint64_t handle);
uint64_t webgpu_run_handle_of(const struct webgpu_object *object);
void webgpu_run_handle_release(struct webgpu_run *run, struct webgpu_object *object);
void webgpu_run_textures_close(struct webgpu_run *run);
VkImageLayout run_texture_read_layout(const struct webgpu_texture *texture);
VkImageLayout run_texture_layout(const struct webgpu_texture *texture, uint16_t uses);
VkImageLayout webgpu_run_part_layout(const struct webgpu_texture *texture, uint32_t level, uint32_t layer, uint32_t aspects);

/*
 * The copies that name a texture: the steps of the three copies (run-copy.c),
 * writeTexture (run-write.c), and what the two share: the blocks of a texture
 * in one aspect, the parts a region writes all of, and the Vulkan region of
 * one image (one layer of a 2d texture, one slice of a 3d one).
 */
struct webgpu_run_block {
	uint32_t width, height;		/* in texels */
	uint32_t bytes;
};

int webgpu_run_copy_buffer_texture(struct webgpu_run *run, const struct webgpu_step *step);
int webgpu_run_copy_texture_buffer(struct webgpu_run *run, const struct webgpu_step *step);
int webgpu_run_copy_textures(struct webgpu_run *run, const struct webgpu_step *step);
void webgpu_run_copy_block(const struct webgpu_texture *texture, uint32_t aspects, struct webgpu_run_block *block);
int webgpu_run_use_place(struct webgpu_run *run, const struct webgpu_texture_place *place, const struct webgpu_extent *size, uint16_t use);
const struct webgpu_run_whole *webgpu_run_whole_of(const struct webgpu_texture_place *place, const struct webgpu_extent *size, struct webgpu_run_whole *whole);
void webgpu_run_copy_region(const struct webgpu_texture_place *place, const struct webgpu_extent *size, uint32_t image, VkImageSubresourceLayers *subresource, VkOffset3D *offset, VkExtent3D *extent);
int webgpu_run_write_texture(void *native, const struct webgpu_texture_write *write, const void *bytes);

/* The samplers (run-sampler.c). */
int webgpu_run_sampler_make(struct webgpu_run *run, struct webgpu_sampler *sampler, const char **why);
int webgpu_run_plain_sampler(struct webgpu_run *run, VkSampler *made);

/*
 * The descriptors (run-sets.c).  webgpu_run_form_native makes the layouts of a
 * shape, ENOTSUP with *why when the GPU cannot bind it; webgpu_run_set gives
 * the set of one set of a shape for the bind groups given by index.  The close
 * comes after webgpu_run_submit_close.
 */
int webgpu_run_form_native(struct webgpu_run *run, struct webgpu_form *form, const char **why);
VkPipelineLayout webgpu_run_form_layout(const struct webgpu_form *form);
int webgpu_run_set(struct webgpu_run *run, struct webgpu_form *form, uint32_t set, struct webgpu_group *const *groups, VkDescriptorSet *made);
void webgpu_run_group_release(struct webgpu_run *run, struct webgpu_object *object);
void webgpu_run_set_freed(struct webgpu_run *run, VkDescriptorSet set);
void webgpu_run_sets_close(struct webgpu_run *run);

/*
 * The parts of one texture a command writes all of, so that they need no
 * zeros first; webgpu_run_written marks them once the command is recorded.
 */
struct webgpu_run_whole {
	struct webgpu_object *resource;
	struct webgpu_range range;
};

/*
 * The uses of a command (run-barrier.c).  webgpu_run_scope_begin empties
 * run->scope, webgpu_run_use adds a buffer to it and webgpu_run_use_texture
 * some layers of a level of a texture in the WEBGPU_ASPECT bits given;
 * webgpu_run_enter records the zeros of what was never written, but the parts
 * in whole (NULL for none), and then the barriers: 0, ENOMEM or EIO.
 * webgpu_run_reads gives every read a resource can be put to.
 */
int webgpu_run_scope_begin(struct webgpu_run *run);
int webgpu_run_use(struct webgpu_run *run, struct webgpu_buffer *buffer, uint16_t use);
int webgpu_run_use_texture(struct webgpu_run *run, struct webgpu_texture *texture, uint32_t level, uint32_t base_layer, uint32_t layers, uint32_t aspects, uint16_t use);
int webgpu_run_enter(struct webgpu_run *run, struct webgpu_scope *scope, const struct webgpu_run_whole *whole);
void webgpu_run_written(const struct webgpu_run_whole *whole);
void webgpu_run_reads(const struct webgpu_object *resource, VkPipelineStageFlags *stages, VkAccessFlags *access);
void webgpu_run_barrier_masks(const struct webgpu_object *resource, uint16_t before, uint16_t after, struct webgpu_run_masks *masks);

/* The VkRenderPasses (run-target.c); the close comes after webgpu_run_submit_close. */
int webgpu_run_target_pass(struct webgpu_run *run, const struct webgpu_run_target *target, VkRenderPass *pass);
void webgpu_run_target_plain(const struct webgpu_target_layout *targets, struct webgpu_run_target *target);
void webgpu_run_targets_close(struct webgpu_run *run);

/* The compute pipelines (run-pipeline.c); the close comes after webgpu_run_submit_close. */
int webgpu_run_pipeline_make(struct webgpu_run *run, struct webgpu_compute_pipeline *pipeline, const char **why);
void webgpu_run_pipeline_release(struct webgpu_run *run, struct webgpu_object *object);
VkPipeline webgpu_run_pipeline_of(const struct webgpu_object *object);
void webgpu_run_pipelines_close(struct webgpu_run *run);

/* The queue's submit (run-steps.c), of the backend table. */
int webgpu_run_submit(void *native, struct webgpu_commands *const *commands, uint32_t count);

/* The most bytes of commands a run of run.c had queued at once. */
uint64_t webgpu_run_queued_most(struct webgpu_run *run);

#endif
