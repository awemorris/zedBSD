/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Complete FIFO draw preparation owns cached GPU inputs without launching a native command list. */
#include <drivers/kapi/dcache.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

#include "drivers/gpu/videocore/bcm2711-private.h"
#include "drivers/gpu/videocore/native-state.h"
#include "drivers/gpu/videocore/vk/vulkan-native-draw.h"
#if CONFIG_DRIVER_RPI4_GPU || CONFIG_DRIVER_RPI5_GPU
#include "drivers/gpu/videocore/vk/vulkan-video.h"
#endif

/* One job's aggregate native staging includes page padding and every draw's independently uploaded inputs. */
#define NATIVE_DRAW_BYTES (256ULL * 1024U * 1024U)

/*
 * One canonical location contributes leading float scalars from a checked
 * coherent source, then Vulkan default components; or, for an 8-bit or
 * 16-bit format, its whole elements, which the fetch converts (record is
 * then the attribute record's type and flags, and bytes an element's).
 */
struct native_fetch {
	const uint8_t *cpu;
	uint32_t stride;
	uint32_t source_components;
	uint32_t components;
	uint32_t bytes;
	uint32_t record;
	/* The bits a missing fourth component reads (bcm2711_vulkan_attribute_one). */
	uint32_t one;
};

/*
 * One sampled texture's raster source: a whole RGBA8 or BGRA8 image, or one
 * plane of a two-plane NV12 picture.
 *
 * offset and bytes bound the source inside the image's binding; width,
 * height and pitch describe its raster rows of texel texels; swap selects
 * BGRA.  It lives on the stack of one texture's preparation and borrows the
 * image, which the descriptor or the meta draw retains.
 */
struct native_texture_source {
	struct bcm2711_vulkan_resource *image;
	uint64_t offset;
	uint64_t bytes;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	enum bcm2711_native_texel texel;
	uint32_t texel_bytes;
	uint32_t type;
	uint32_t swap;
	/* The mip levels sampled from level 0: one, or the view's levels of a mip-mapped image. */
	uint32_t levels;
	/* The view's swizzle (VkComponentSwizzle numbers of red, green, blue and alpha; zero the identity). */
	uint32_t swizzle[4];
	/*
	 * The array layers sampled (one at least) from the one at layer_base
	 * in the image's binding, each layer_stride bytes after the one
	 * before; offset is inside the first.
	 */
	uint32_t layers;
	uint64_t layer_base;
	uint64_t layer_stride;
	/* The layers are a 3D view's slices (nonzero), which a mip tree keeps level by level. */
	uint32_t volume;
};

/* One upload chunk's size, and the largest upload carved from a chunk; larger ones get storage of their own. */
#define NATIVE_UPLOAD_CHUNK_BYTES (64U * 1024U)
#define NATIVE_UPLOAD_LARGEST (16U * 1024U)

/* Every carved upload starts on this boundary, which covers the shader record's and texture records' alignment. */
#define NATIVE_UPLOAD_ALIGNMENT 64U

/* One upload chunk of a pass's pool: its mapped storage and the bytes carved from it. */
struct bcm2711_vulkan_native_upload_chunk {
	struct bcm2711_vulkan_native_upload_chunk *next;
	struct bcm2711_native_storage *storage;
	uint32_t used;
};

/* One chunk of a pass's draw pool: its draws in creation order, the first used of them. */
struct bcm2711_vulkan_native_draw_chunk {
	struct bcm2711_vulkan_native_draw_chunk *next;
	uint32_t used;
	struct bcm2711_vulkan_native_draw draws[BCM2711_VULKAN_DRAW_CHUNK];
};

_Static_assert(sizeof(struct bcm2711_vulkan_native_draw_chunk) <= 64U * 1024U, "a draw chunk is a run that fragmented memory still has");

static int allocate_storage(struct bcm2711_vulkan_native_draw *draw, uint64_t bytes, uint64_t available, const struct bcm2711_shader_binary *program, unsigned fill, struct bcm2711_native_storage **storage);
static struct bcm2711_vulkan_native_draw *pool_take(struct bcm2711_vulkan_native_draw_pool *pool);
static int upload_take(struct bcm2711_vulkan_native_draw *draw, uint64_t bytes, uint64_t available, uint8_t **cpu, uint32_t *gpu);
static struct bcm2711_native_storage *find_texture(const struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_vulkan_resource *image, uint64_t offset, uint32_t levels, uint32_t layers);
static uint32_t mip_levels(const struct native_texture_source *source, uint32_t address, bool unit, struct bcm2711_native_miptree *tree);
static int prepare_textures(struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_vulkan_prepared_event *event, uint64_t available);
static int prepare_texture(struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_vulkan_descriptor *descriptor, uint64_t available, struct bcm2711_vulkan_native_binding *binding);
static int texture_source(struct bcm2711_vulkan_resource *image, uint32_t plane, uint32_t swap, struct native_texture_source *source);
static int stencil_source(struct native_texture_source *source);
static int view_source(struct native_texture_source *source, VkFormat format);
static uint32_t stencil_swizzle(uint32_t selector);
static bool conversion_supported(const struct native_texture_source *source, uint32_t address);
static int prepare_texture_image(struct bcm2711_vulkan_native_draw *draw, const struct native_texture_source *texture_source, const struct bcm2711_vulkan_sampler *source, uint64_t available, struct bcm2711_vulkan_native_binding *binding);
static int prepare_conversion(const struct native_texture_source *source, uint32_t address, const struct bcm2711_native_storage *pixels, uint32_t bytes, uint32_t levels, const struct bcm2711_native_miptree *tree, struct bcm2711_v3d_tfu_job *tfu);
static int prepare_meta_texture(struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_vulkan_meta_draw *meta, uint64_t available);
static int prepare_sampler(const struct bcm2711_vulkan_sampler *source, struct bcm2711_native_sampler *sampler);
static int sampler_wrap(VkSamplerAddressMode mode, uint32_t *wrap);
static struct bcm2711_native_storage *find_program(const struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_shader_binary *program, uint32_t stage);
static int prepare_programs(struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_vulkan_prepared_event *event, uint64_t available, struct bcm2711_native_shader *shader);
static int prepare_records(struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_vulkan_prepared_event *event, uint64_t available, const struct bcm2711_native_shader *shader);
static int prepare_stored(struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_vulkan_prepared_event *event);
static int vertex_base(struct bcm2711_vulkan_native_draw *draw);
static int prepare_fetch(struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_vulkan_prepared_event *event, uint64_t available, struct bcm2711_native_attribute attributes[BCM2711_VULKAN_VERTEX_ATTRIBUTES]);
static int prepare_indices(struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_vulkan_prepared_event *event);
static int direct_fetch(const struct bcm2711_vulkan_prepared_event *event, uint32_t location, uint32_t components, struct bcm2711_native_attribute *attribute);
static uint32_t packed_bytes(const struct native_fetch *fetch);
static int pack_fetch(struct bcm2711_vulkan_native_draw *draw, const struct bcm2711_vulkan_prepared_event *event, uint64_t available, const uint32_t *locations, const uint32_t *widths, uint32_t count, uint32_t first, uint32_t vertices, struct bcm2711_native_attribute attributes[BCM2711_VULKAN_VERTEX_ATTRIBUTES]);
static int resolve_fetch(const struct bcm2711_vulkan_prepared_event *event, uint32_t location, uint32_t components, uint32_t first, uint32_t vertices, struct native_fetch *fetch);
static int index_range(const struct bcm2711_vulkan_prepared_event *event, uint32_t *low, uint32_t *high);
static int format_components(VkFormat format, uint32_t *components, uint32_t *bytes, uint32_t *record);
static void write_word(uint8_t *destination, uint32_t word);

/*
 * Builds a complete draw at FIFO execution after earlier writes become CPU-visible.
 *
 * The enclosing job retains the pending prepared primary through DMA and
 * uncertainty.  Code, uniforms and vertices have independent owners; converted
 * texels may borrow an earlier draw in this same pass.  Every referenced draw
 * remains alive until whole-pass retirement.  Failure releases only this
 * root's acquired uploads, leaving borrowed texels with their original owner.
 */
int
bcm2711_vulkan_native_draw_create(
	struct bcm2711_v3d_space *space,
	const struct bcm2711_vulkan_prepared_event *event,
	uint32_t view,
	uint64_t *available,
	const struct bcm2711_vulkan_native_draw *earlier,
	struct bcm2711_vulkan_native_draw_pool *pool,
	struct bcm2711_vulkan_native_draw **draw)
{
	struct bcm2711_vulkan_native_draw *created;
	struct bcm2711_native_shader shader;
	const char *stage;
	int error;
	int released;

	/* No partial root may escape through the caller's output. */
	if (draw == NULL)
		return EINVAL;
	*draw = NULL;

	/* Only real prepared draws and an identified native controller provide the required immutable inputs. */
	if (space == NULL ||
	    space->native == NULL ||
	    event == NULL ||
	    event->pipeline == NULL)
		return EINVAL;
	if (event->opcode != GPU_OP_CMD_DRAW && event->opcode != GPU_OP_CMD_DRAW_INDEXED)
		return EINVAL;
	if (event->draw[0] == 0 || event->draw[1] == 0)
		return EINVAL;

	/* One finite job-wide budget prevents independent draws from bypassing the total native staging bound. */
	if (available == NULL || *available > NATIVE_DRAW_BYTES)
		return EINVAL;

	/* A pass's draw comes from its pool; an independent draw has an allocation of its own. */
	if (pool != NULL) {
		created = pool_take(pool);
	} else {
		created = kern_calloc(1, sizeof(*created));
	}
	if (created == NULL)
		return ENOMEM;
	created->pool = pool;
	created->space = space;
	created->earlier = earlier;
	created->view = view;
	created->vertices = event->draw[0];
	created->instances = event->draw[1];
	created->first = event->draw[2];
	created->base_instance = event->draw[3];
	if (event->opcode == GPU_OP_CMD_DRAW_INDEXED) {
		created->base_vertex = event->draw[3];
		created->base_instance = event->draw[4];
	}
	kern_memset(&shader, 0, sizeof(shader));

	/* Real IDENT1 determines available VPM; native encoders reject insufficient capacity without launching. */
	shader.vpm_bytes = ((space->native->hardware.core_ident[1] >> 28) & 15U) * 8192U;

	/* Texture snapshots are made or reused within this pass after prior queue writes retire. */
	stage = "textures";
	error = prepare_textures(created, event, *available);

	/* Code and uniforms are published once the textures are in place. */
	if (error == 0) {
		stage = "programs";
		error = prepare_programs(created, event, *available, &shader);
	}

	/* The storage buffers the vertex programs may write. */
	if (error == 0) {
		stage = "storage";
		error = prepare_stored(created, event);
	}

	/* Vertex fetch and the shader records follow. */
	if (error == 0) {
		stage = "records";
		error = prepare_records(created, event, *available, &shader);
	}

	/* Binning state is encoded only after all input stages succeed. */
	if (error == 0) {
		stage = "bin";
		error = bcm2711_vulkan_native_bin_prepare(event, created);
	}

	/* Reports which part of the draw was refused, before teardown can replace the failure. */
	if (error != 0)
		kern_logf("v3d: draw prepare %s failed (%d)\n", stage, error);

	/* Pre-launch retirement is proven here; failed translation teardown remains in the native space's quarantine. */
	if (error != 0) {
		released = bcm2711_vulkan_native_draw_release(&created, true);
		if (released != 0)
			return released;
		return error;
	}

	/* The job budget changes only when a complete native root becomes caller-owned. */
	created->earlier = NULL;
	*available -= created->bytes;
	*draw = created;

	/* Succeeded: all inputs remain owned by this root or the caller's retained same-pass prefix. */
	return 0;
}

/*
 * Reads an indirect draw's record from its buffer's uncached storage into
 * the prepared draw's words, the work before it having retired (a pass's
 * draws are prepared at FIFO execution): vkCmdDrawIndirect's vertex
 * count, instance count, first vertex and first instance,
 * vkCmdDrawIndexedIndirect's index count, instance count, first index,
 * vertex offset and first instance.  The record is read once; a draw of
 * no vertex or instance then draws nothing.  EINVAL for counts whose
 * first element plus count overflow, or indices past the index buffer
 * (recording checked a direct draw's; the vertex fetch's maximum index
 * keeps the vertices inside their buffers).
 *
 * Values referenced: the Vulkan 1.0 specification
 * (VkDrawIndirectCommand: vertexCount, instanceCount, firstVertex,
 * firstInstance; VkDrawIndexedIndirectCommand: indexCount,
 * instanceCount, firstIndex, vertexOffset, firstInstance).
 */
int
bcm2711_vulkan_native_draw_indirect(
	struct bcm2711_vulkan_prepared_event *event)
{
	struct bcm2711_v3d_view *view;
	const uint32_t *words;
	uint64_t bytes;
	uint64_t needed;
	uint32_t address;
	uint32_t count;
	uint32_t index;
	void *cpu;
	int error;

	/* A direct draw, or a record already read. */
	if (event == NULL)
		return EINVAL;
	if (event->indirect == NULL)
		return 0;

	/* The record's words in their current uncached storage. */
	count = event->opcode == GPU_OP_CMD_DRAW_INDEXED ? 5U : 4U;
	error = bcm2711_vulkan_resource_backing(event->indirect, event->indirect_offset, count * 4U, &view, &address, &cpu);
	if (error != 0)
		return error;
	kern_io_read_barrier();
	words = cpu;
	for (index = 0; index < count; index++)
		event->draw[index] = words[index];
	event->indirect = NULL;

	/* Nothing drawn needs no further check. */
	if (event->draw[0] == 0 || event->draw[1] == 0)
		return 0;

	/* The first element and instance plus their counts stay representable. */
	if (event->draw[0] > 0xffffffffU - event->draw[2] || event->draw[1] > 0xffffffffU - event->draw[count - 1U])
		return EINVAL;

	/* An indexed draw's indices inside the index buffer from its bound offset. */
	if (event->opcode == GPU_OP_CMD_DRAW_INDEXED) {
		if (event->indices == NULL || event->index_offset > event->indices->bytes)
			return EINVAL;
		bytes = event->indices->bytes - event->index_offset;
		needed = ((uint64_t)event->draw[2] + event->draw[0]) * (event->index_type == VK_INDEX_TYPE_UINT32 ? 4U : 2U);
		if (needed > bytes)
			return EINVAL;
	}

	/* Succeeded: the draw has its counts. */
	return 0;
}

/*
 * Uploads one internal texture quad without publishing or fabricating any Vulkan namespace object.
 */
int
bcm2711_vulkan_native_meta_draw_create(
	struct bcm2711_v3d_space *space,
	const struct bcm2711_vulkan_meta_draw *meta,
	uint64_t *available,
	struct bcm2711_vulkan_native_draw **draw)
{
	struct bcm2711_vulkan_prepared_event *event;
	int error;

	/* Only a complete actual source and independently compiled temporary meta pipeline can supply native inputs. */
	if (draw == NULL)
		return EINVAL;
	*draw = NULL;
	if (meta == NULL || meta->image == NULL)
		return EINVAL;

	/* The large prepared description stays off the kernel stack and owns no public descriptor edge. */
	event = kern_calloc(1, sizeof(*event));
	if (event == NULL)
		return ENOMEM;
	event->opcode = GPU_OP_CMD_DRAW;
	event->pipeline = (struct bcm2711_vulkan_pipeline *)&meta->pipeline;
	event->meta = meta;
	event->width = meta->width;
	event->height = meta->height;
	event->area = meta->area;
	event->scissor = meta->area;
	event->draw[0] = 6;
	event->draw[1] = 1;
	kern_memcpy(event->viewport, meta->viewport, sizeof(event->viewport));

	/* Native upload copies every shader, scalar, source texel and vertex before the temporary description retires. */
	error = bcm2711_vulkan_native_draw_create(space, event, 0, available, NULL, NULL, draw);
	kern_free(event);
	if (error != 0)
		return error;

	/* Succeeded: the returned native root retains no temporary pipeline, geometry or prepared-event pointer. */
	return 0;
}

/*
 * Retires all inputs of one complete or unpublished native draw only after DMA is proved stopped.
 */
int
bcm2711_vulkan_native_draw_release(
	struct bcm2711_vulkan_native_draw **draw,
	bool retired)
{
	struct bcm2711_vulkan_native_draw *owned;
	uint32_t index;
	int error;
	int first;

	/* Missing pointer ownership cannot participate in explicit root consumption. */
	if (draw == NULL)
		return EINVAL;
	owned = *draw;
	if (owned == NULL)
		return 0;

	/* Callback completion alone never retires code or any other GPU-read input. */
	if (!retired)
		return EBUSY;

	/* Lent snapshots get their use back now that the draw's DMA has retired. */
	*draw = NULL;
	for (index = 0; index < owned->texture_count; index++) {
		/* Only lent entries hold a use; private pixels are among the owned storage. */
		if (owned->textures[index].snapshot != NULL)
			bcm2711_native_snapshot_put(owned->textures[index].snapshot);
	}
	if (owned->index_snapshot != NULL) {
		bcm2711_native_snapshot_put(owned->index_snapshot);
		owned->index_snapshot = NULL;
	}

	/* Each mapped reference is consumed once; the space preserves failed unmaps without this CPU root. */
	first = 0;
	for (index = 0; index < owned->count; index++) {
		error = bcm2711_native_storage_release(owned->space, &owned->storage[index], true);
		if (first == 0 && error != 0)
			first = error;
	}

	/* A pooled draw's memory belongs to its pass's chunk; an independent draw is freed now. */
	if (owned->pool == NULL)
		kern_free(owned);

	/* Complete remaining owners still retire after an earlier translation failure, preserving the first refusal. */
	if (first != 0)
		return first;

	/* Succeeded: no independently mapped draw input remains owned by the consumed root. */
	return 0;
}

/* Acquires one bounded padded upload owner and immediately attaches it to the unpublished draw root. */
static int
allocate_storage(
	struct bcm2711_vulkan_native_draw *draw,
	uint64_t bytes,
	uint64_t available,
	const struct bcm2711_shader_binary *program,
	unsigned fill,
	struct bcm2711_native_storage **storage)
{
	uint64_t padded;
	int error;

	/* Output remains absent until a complete native mapping exists. */
	*storage = NULL;
	if (bytes == 0 || bytes > NATIVE_DRAW_BYTES)
		return ENOTSUP;
	padded = (bytes + 4095U) & ~4095ULL;

	/* Both allocation count and the enclosing job's remaining total are checked before physical acquisition. */
	if (draw->count == BCM2711_VULKAN_DRAW_STORAGE ||
	    draw->bytes > available ||
	    padded > available - draw->bytes)
		return ENOMEM;
	error = 0;
	if (program != NULL)
		error = bcm2711_native_program_upload(draw->space, program, storage);
	else
		error = bcm2711_native_storage_create_as(draw->space, bytes, fill, storage);
	if (error != 0)
		return error;

	/* From this point every late refusal can release the whole acquired prefix through its root. */
	draw->storage[draw->count] = *storage;
	draw->count++;
	draw->bytes += padded;

	/* Succeeded: the actual zeroed padded run and its VA are owned before any bytes or pointers are published. */
	return 0;
}

/* Copies only consumed sampled clones; UBO descriptors contribute scalar reads instead of texture storage. */
static int
prepare_textures(
	struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_vulkan_prepared_event *event,
	uint64_t available)
{
	const struct bcm2711_vulkan_descriptor *descriptor;
	uint32_t set;
	uint32_t slot;
	int error;

	/* Internal transfer sampling has one exact actual image and a copied filter, with no user descriptor namespace. */
	if (event->meta != NULL) {
		error = prepare_meta_texture(draw, event->meta, available);
		if (error != 0)
			return error;
		return 0;
	}

	/* Canonical consumed masks never reinterpret undefined bits as descriptor slots. */
	for (set = 0; set < BCM2711_VULKAN_PIPELINE_SETS; set++) {
		if ((event->used[set] >> BCM2711_VULKAN_LAYOUT_BINDINGS) != 0)
			return EINVAL;
		for (slot = 0; slot < BCM2711_VULKAN_LAYOUT_BINDINGS; slot++) {
			/* Unconsumed slots require no image conversion or native descriptor record. */
			if ((event->used[set] & (1U << slot)) == 0)
				continue;
			descriptor = &event->descriptors[set][slot];
			if (descriptor->buffer != NULL)
				continue;
			error = prepare_texture(draw, descriptor, available, &draw->bindings[set][slot]);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: each consumed sampled descriptor points exclusively to job-owned scratch and records. */
	return 0;
}

/*
 * The sampler an input attachment is read with: its texel at the
 * fragment's pixel, nearest and clamped, at level 0.
 *
 * Procedure referenced: Mesa 26.2.6 src/broadcom/vulkan/v3dv_pipeline.c
 * (a texel fetch without a sampler is bound to a default sampler state).
 */
static const struct bcm2711_vulkan_sampler input_sampler = {
	.mag = VK_FILTER_NEAREST,
	.min = VK_FILTER_NEAREST,
	.u = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
	.v = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
	.w = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
	.mip_linear = 0,
	.max_lod = 0,
	.min_lod = 0,
	.bias = 0,
	.border = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
	.compare = VK_FALSE,
};

/* Converts one actual raster image to strict non-XOR UIF and encodes its exact retained sampler in owned aligned storage. */
static int
prepare_texture(
	struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_vulkan_descriptor *descriptor,
	uint64_t available,
	struct bcm2711_vulkan_native_binding *binding)
{
	const struct bcm2711_vulkan_sampler *sampler;
	struct bcm2711_vulkan_image_view *image_view;
	struct bcm2711_vulkan_resource *image;
	struct native_texture_source source;
	struct bcm2711_vulkan_image_level level;
	uint32_t swap;
	int error;

	/* Retained typed clones supply the actual image and either the descriptor's sampler or, for an input attachment, the device's own. */
	if (descriptor->view == NULL || (descriptor->sampler == NULL && !descriptor->input))
		return EINVAL;
	if (descriptor->view->kind != I915_VK_OBJ_IMAGE_VIEW)
		return EINVAL;
	if (!descriptor->input && (descriptor->sampler->kind != I915_VK_OBJ_SAMPLER || descriptor->sampler->payload == NULL))
		return EINVAL;
	sampler = &input_sampler;
	if (!descriptor->input)
		sampler = descriptor->sampler->payload;
	image_view = descriptor->view->payload;
	if (image_view == NULL || image_view->owner.parent == NULL)
		return EINVAL;
	image = image_view->owner.parent->payload;
	if (image == NULL)
		return ENOTSUP;

	/* Ordinary sampled input preserves the actual image's canonical red/blue interpretation. */
	swap = 0;
	if (bcm2711_vulkan_colour_format(image->format) != NULL)
		swap = bcm2711_vulkan_colour_format(image->format)->swap;

	/* The view's raster: the whole image, or the plane of a picture it reads. */
	error = texture_source(image, image_view->plane, swap, &source);
	if (error != 0)
		return error;

	/* A mutable colour image's view in another format of its texel's size reads the same raster as that format. */
	if (image_view->plane == 0 && image_view->format != image->format) {
		error = view_source(&source, image_view->format);
		if (error != 0)
			return error;
	}

	/* The view's swizzle. */
	source.swizzle[0] = (uint32_t)image_view->components.r;
	source.swizzle[1] = (uint32_t)image_view->components.g;
	source.swizzle[2] = (uint32_t)image_view->components.b;
	source.swizzle[3] = (uint32_t)image_view->components.a;

	/*
	 * A D24S8 image's stencil is its pixels' low byte: they are read as
	 * RGBA8UI, whose red is the stencil, with green and blue zero and alpha
	 * one under the view's own swizzle (Mesa 26.2.6
	 * src/broadcom/vulkan/v3dv_image.c create_image_view, the stencil
	 * aspect of D24S8).
	 */
	if (image_view->stencil) {
		error = stencil_source(&source);
		if (error != 0)
			return error;
	}

	/*
	 * A view from a later layer samples the layers from it; a 2D array or
	 * a cube view samples its run of layers, a 2D view the one.
	 */
	if (image_view->plane == 0) {
		if (image_view->base_layer >= bcm2711_vulkan_image_layers(image) ||
		    image_view->layers > bcm2711_vulkan_image_layers(image) - image_view->base_layer)
			return EINVAL;
		source.layer_base = (uint64_t)image_view->base_layer * image->layer_stride;
		source.offset += source.layer_base;
		source.layer_stride = image->layer_stride;
		if (image_view->type != VK_IMAGE_VIEW_TYPE_2D)
			source.layers = image_view->layers;
	}

	/*
	 * A 3D view samples every slice of its level, kept as layers are; the
	 * texture's slices follow one another at its array stride, which the
	 * unit reads as the stride between slices of level 0 (Mesa 26.2.6
	 * src/broadcom/vulkan/v3dv_image.c v3d_setup_plane_slices, a 3D
	 * image's cube_map_stride, and v3dvx_image.c
	 * pack_texture_shader_state, its Image Depth).
	 */
	if (image_view->type == VK_IMAGE_VIEW_TYPE_3D) {
		if (image->depth == 0)
			return EINVAL;
		source.layers = bcm2711_vulkan_image_slices(image, image_view->base_level);
		source.volume = 1;
	}

	/*
	 * A view from a smaller level samples that level's raster alone; a view
	 * of a mip-mapped image from level 0 samples its levels from there.
	 */
	if (image_view->plane == 0 && image_view->base_level != 0) {
		error = bcm2711_vulkan_image_level(image, image_view->base_level, &level);
		if (error != 0)
			return error;
		source.offset = source.layer_base + level.offset;
		source.bytes = level.bytes;
		source.width = level.width;
		source.height = level.height;
		source.pitch = level.pitch;
	} else if (image_view->plane == 0 && image_view->levels > 1U && image->levels > 1U) {
		source.levels = image_view->levels;
		if (source.levels > image->levels)
			source.levels = image->levels;
	}
	error = prepare_texture_image(draw, &source, sampler, available, binding);
	if (error != 0)
		return error;

	/* Succeeded: each binding uses pass-owned texture storage and independently uploaded sampler records. */
	return 0;
}

/* Stages one actual source and encodes copied sampling choices without borrowing a public descriptor object. */
static int
prepare_texture_image(
	struct bcm2711_vulkan_native_draw *draw,
	const struct native_texture_source *texture_source,
	const struct bcm2711_vulkan_sampler *source,
	uint64_t available,
	struct bcm2711_vulkan_native_binding *binding)
{
	struct bcm2711_vulkan_resource *image;
	struct bcm2711_vulkan_native_texture_copy *entry;
	struct bcm2711_native_storage *pixels;
	uint32_t records_address;
	struct bcm2711_native_texture texture;
	struct bcm2711_native_sampler sampler;
	struct bcm2711_native_miptree tree;
	struct bcm2711_v3d_view *source_view;
	void *cpu;
	uint8_t *destination;
	uint32_t address;
	uint32_t bytes;
	uint64_t fills;
	uint64_t span;
	uint64_t total;
	uint32_t levels;
	uint32_t layers;
	uint32_t layer;
	uint32_t stride;
	uint32_t lod;
	bool unit;
	int error;

	/* The layers sampled, the raster of each after the first one layer stride further on. */
	layers = texture_source->layers;
	if (layers == 0)
		layers = 1;
	span = texture_source->bytes;
	if (layers > 1U)
		span += (uint64_t)(layers - 1U) * texture_source->layer_stride;

	/* The complete logical raster storage is read only at execution: after previous GPU writes become visible, or the client's flush of a cached picture. */
	image = texture_source->image;
	error = bcm2711_vulkan_resource_backing(image, texture_source->offset, span, &source_view, &address, &cpu);
	if (error != 0)
		return error;
	error = bcm2711_native_texture_size_texel(texture_source->width, texture_source->height, texture_source->texel_bytes, &bytes);
	if (error != 0)
		return error;

	/*
	 * A mip tree when the unit converts each level and the tree can be laid
	 * out (it then takes the whole tree's bytes); otherwise level 0 alone.
	 */
	unit = draw->space->native->hardware.tfu_uif_ready && conversion_supported(texture_source, address);
	levels = mip_levels(texture_source, address, unit && !source_view->buffer->host_mapped, &tree);
	if (levels > 1U)
		bytes = tree.bytes;

	/*
	 * Each layer's converted image follows the one before at a 64-byte
	 * multiple; a 3D tree holds all its slices, level 0's one slice's bytes
	 * apart.
	 */
	stride = (bytes + 63U) & ~63U;
	total = (uint64_t)stride * layers;
	if (levels > 1U && texture_source->volume != 0) {
		stride = tree.level[0].bytes;
		total = tree.bytes;
	}
	if (total > 0xffffffffU)
		return EINVAL;

	/* Reuse only a snapshot within this pass, which contains no intervening image writes. */
	entry = NULL;
	pixels = find_texture(draw, image, texture_source->offset, levels, layers);
	if (pixels == NULL) {
		/* A new image consumes the same bounded owner slot and staging budget as before. */
		if (draw->texture_count == BCM2711_VULKAN_PIPELINE_SETS * BCM2711_VULKAN_LAYOUT_BINDINGS)
			return ENOMEM;
		entry = &draw->textures[draw->texture_count];

		/* A source no process maps reuses its converted snapshot until a device or kernel write changes it; a layered one is converted each pass. */
		fills = draw->space->snapshot_fills;
		entry->levels = levels;
		entry->layers = layers;
		entry->input_stride = texture_source->layer_stride;
		entry->output_stride = stride;
		entry->volume = texture_source->volume != 0;
		error = ENOTSUP;
		if (layers == 1U)
			error = bcm2711_native_snapshot_get_levels(
			draw->space,
			source_view->buffer,
			address - source_view->address,
			texture_source->width,
			texture_source->height,
			texture_source->pitch,
			texture_source->texel_bytes,
			cpu,
			(size_t)texture_source->bytes,
			unit,
			levels,
			bytes,
			&entry->snapshot);
		if (error != 0 && error != ENOTSUP)
			return error;
		if (error == 0)
			pixels = entry->snapshot->pixels;

		/* A snapshot left to the unit is filled when the pass runs, before its draws. */
		if (error == 0 && unit && draw->space->snapshot_fills != fills) {
			error = prepare_conversion(texture_source, address, pixels, bytes, levels, &tree, &entry->tfu);
			if (error == 0)
				error = bcm2711_native_storage_clean(pixels);
			if (error != 0) {
				bcm2711_native_snapshot_put(entry->snapshot);
				entry->snapshot = NULL;
				return error;
			}
			entry->convert = true;
		}
	}

	/* A private conversion serves a source that may change behind the device's back. */
	if (pixels == NULL) {
		/* The conversion writes the image (every layer's); its padding may keep only this session's earlier bytes. */
		error = allocate_storage(draw, total, available, NULL, BCM2711_NATIVE_STORAGE_OWNED, &pixels);
		if (error != 0)
			return error;

		/*
		 * The texture formatting unit converts at GPU speed when the pass
		 * runs (each layer by the same jobs, moved); the CPU reads the
		 * raster of each layer, through its alias, only when it cannot.
		 */
		error = ENOTSUP;
		if (draw->space->native->hardware.tfu_uif_ready)
			error = prepare_conversion(texture_source, address, pixels, bytes, levels, &tree, &entry->tfu);
		if (error == 0) {
			entry->convert = true;
		} else if (error == ENOTSUP) {
			error = 0;
			for (layer = 0; layer < layers && error == 0; layer++) {
				error = bcm2711_native_texture_copy_texel(
					texture_source->width,
					texture_source->height,
					texture_source->texel_bytes,
					(const uint8_t *)cpu + (size_t)layer * texture_source->layer_stride,
					texture_source->pitch,
					(size_t)texture_source->bytes,
					(uint8_t *)pixels->view->buffer->address + (size_t)layer * stride,
					(size_t)stride);
			}
		}
		if (error != 0)
			return error;

		/* Writes back the CPU's zeroing or conversion, so no dirty line can later overwrite device output. */
		error = bcm2711_native_storage_clean(pixels);
		if (error != 0)
			return error;
	}

	/* A newly converted or lent texture becomes this draw's entry for later draws of the pass, published only when complete. */
	if (entry != NULL) {
		entry->image = image;
		entry->offset = texture_source->offset;
		entry->pixels = pixels;
		draw->texture_count++;
	}

	/* Both 24-byte records have independent 32-byte alignment within the same zeroed upload. */
	error = upload_take(draw, 64, available, &destination, &records_address);
	if (error != 0)
		return error;
	kern_memset(&texture, 0, sizeof(texture));
	texture.address = pixels->view->address;
	texture.width = texture_source->width;
	texture.height = texture_source->height;
	texture.bytes = bytes;
	texture.swap_red_blue = texture_source->swap;
	texture.texel = texture_source->texel;
	kern_memcpy(texture.swizzle, texture_source->swizzle, sizeof(texture.swizzle));
	texture.layers = layers;
	texture.array_stride = stride;
	texture.volume = texture_source->volume;
	if (levels > 1U) {
		/* A mip tree is sampled from its level 0, which follows the smaller levels. */
		texture.address = pixels->view->address + tree.level[0].offset;
		texture.levels = levels;
		texture.level0_tiling = tree.level[0].tiling;
		texture.level0_ub_pad = tree.level[0].ub_pad;
	}
	error = bcm2711_native_texture_encode(&texture, destination, 32);
	if (error != 0)
		return error;
	error = prepare_sampler(source, &sampler);
	if (error != 0)
		return error;

	/* The sampler's levels: from its min LOD up to its max LOD within the tree's, blended as it asks. */
	if (levels > 1U) {
		lod = (levels - 1U) << 8;
		if (source->max_lod < lod)
			lod = source->max_lod;
		sampler.max_lod = lod;
		sampler.min_lod = source->min_lod;
		if (sampler.min_lod > lod)
			sampler.min_lod = lod;
		sampler.mip_linear = source->mip_linear;
	}
	error = bcm2711_native_sampler_encode(&sampler, destination + 32, 32);
	if (error != 0)
		return error;
	kern_dcache_clean_range(destination, 64);

	/* Uniform words borrow these exact addresses only after the whole input records have been cleaned. */
	binding->texture = records_address;
	binding->sampler = records_address + 32U;

	/* Succeeded: sampling cannot reference the raster layout or another job's transient descriptor records. */
	return 0;
}

/* Converts a Vulkan address mode to the hardware's wrap code. */
static int
sampler_wrap(
	VkSamplerAddressMode mode,
	uint32_t *wrap)
{
	/* Repeat 0, clamp-to-edge 1, mirrored-repeat 2, clamp-to-border 3. */
	switch (mode) {
	case VK_SAMPLER_ADDRESS_MODE_REPEAT:
		*wrap = 0;
		break;
	case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE:
		*wrap = 1;
		break;
	case VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT:
		*wrap = 2;
		break;
	case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER:
		*wrap = 3;
		break;
	default:
		return ENOTSUP;
	}

	/* Succeeded: the code. */
	return 0;
}

/* Converts the Vulkan sampler's filters, wraps, levels, border and compare to numerical hardware choices. */
static int
prepare_sampler(
	const struct bcm2711_vulkan_sampler *source,
	struct bcm2711_native_sampler *sampler)
{
	int error;

	/* Unsupported retained metadata never silently changes filtering. */
	if ((source->mag != VK_FILTER_NEAREST &&
	    source->mag != VK_FILTER_LINEAR) ||
	    (source->min != VK_FILTER_NEAREST && source->min != VK_FILTER_LINEAR))
		return ENOTSUP;
	kern_memset(sampler, 0, sizeof(*sampler));
	if (source->mag == VK_FILTER_NEAREST)
		sampler->nearest_mag = 1;
	if (source->min == VK_FILTER_NEAREST)
		sampler->nearest_min = 1;

	/* Vulkan wrap enumeration differs from the native clamp/mirror numerical order. */
	error = sampler_wrap(source->u, &sampler->wrap_u);
	if (error == 0)
		error = sampler_wrap(source->v, &sampler->wrap_v);
	if (error == 0)
		error = sampler_wrap(source->w, &sampler->wrap_w);
	if (error != 0)
		return error;

	/* The standard border colours: transparent black, opaque black and opaque white, float or integer alike. */
	switch (source->border) {
	case VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK:
	case VK_BORDER_COLOR_INT_TRANSPARENT_BLACK:
		sampler->border = 0;
		break;
	case VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK:
	case VK_BORDER_COLOR_INT_OPAQUE_BLACK:
		sampler->border = 1;
		break;
	case VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE:
	case VK_BORDER_COLOR_INT_OPAQUE_WHITE:
		sampler->border = 2;
		break;
	default:
		return ENOTSUP;
	}

	/* The bias, and the depth compare in Vulkan's codes, which the hardware shares. */
	sampler->bias = source->bias;
	if (source->compare == VK_TRUE)
		sampler->compare = (uint32_t)source->compare_op;

	/* Succeeded: native sampler encoding receives exact supported values. */
	return 0;
}

/* Reuses immutable pass code and defaults while uploading each draw's exact FIFO scalar streams. */
static int
prepare_programs(
	struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_vulkan_prepared_event *event,
	uint64_t available,
	struct bcm2711_native_shader *shader)
{
	const struct bcm2711_shader_binary *program;
	struct bcm2711_native_storage *code;
	uint32_t uniforms;
	struct bcm2711_native_storage *defaults;
	uint8_t *destination;
	uint64_t bytes;
	uint32_t stage;
	uint32_t index;
	int error;

	/* Shared code stays pass-owned; each draw keeps independent current scalar consumption. */
	for (stage = 0; stage < 3; stage++) {
		program = event->pipeline->programs[stage];
		if (program == NULL ||
		    program->code == NULL ||
		    program->code_count == 0 ||
		    (uint32_t)program->stage != stage)
			return EINVAL;
		/*
		 * A user pipeline's code is uploaded once and kept with the pipeline;
		 * an internal draw's program is uploaded once in the pass (only exact
		 * compiled program identity permits an earlier upload to be reused).
		 */
		code = NULL;
		if (event->meta == NULL && event->pipeline->code[stage] != NULL && event->pipeline->code[stage]->space == draw->space)
			code = event->pipeline->code[stage];
		if (code == NULL)
			code = find_program(draw, program, stage);
		if (code == NULL && event->meta == NULL && event->pipeline->code[stage] == NULL) {
			error = bcm2711_native_program_upload(draw->space, program, &code);
			if (error != 0)
				return error;
			event->pipeline->code[stage] = code;
		}
		if (code == NULL) {
			bytes = (uint64_t)program->code_count * 8U;
			error = allocate_storage(draw, bytes, available, program, BCM2711_NATIVE_STORAGE_WRITTEN, &code);
			if (error != 0)
				return error;
		}

		/* The pass retains the owning draw even if a later draw borrows this same upload. */
		draw->programs[stage] = program;
		draw->code[stage] = code;

		/* Empty streams still receive a valid aligned placeholder, without fabricating a consumed word. */
		bytes = (uint64_t)program->uniform_count * 4U;
		if (bytes == 0)
			bytes = 4;
		error = upload_take(draw, bytes, available, &destination, &uniforms);
		if (error != 0)
			return error;

		/* Push constants and texture bindings always produce this draw's own scalar stream, written in place; an empty stream's placeholder is a written zero. */
		error = bcm2711_vulkan_uniform_write(event, stage, draw->bindings, destination, program->uniform_count);
		if (error != 0)
			return error;
		if (program->uniform_count == 0)
			write_word(destination, 0U);

		/* The view the stream was written with zero for, of a multiview pass's draw. */
		for (index = 0; index < program->uniform_count && draw->view != 0; index++) {
			if (program->uniforms[index].kind == BCM2711_SHADER_VIEW_INDEX)
				write_word(destination + index * 4U, draw->view);
		}
		kern_dcache_clean_range(destination, (size_t)bytes);
		draw->uniform_words[stage] = destination;
		shader->programs[stage].binary = program;
		shader->programs[stage].code = code->view->address;
		shader->programs[stage].uniforms = uniforms;
	}

	/* Every default attribute is exactly float (0,0,0,1), independent of pipeline and draw. */
	defaults = NULL;
	if (draw->earlier != NULL)
		defaults = draw->earlier->defaults;

	/* Only the first draw allocates defaults; later draws borrow its whole-pass lifetime. */
	if (defaults == NULL) {
		error = allocate_storage(draw, 256, available, NULL, BCM2711_NATIVE_STORAGE_ZEROED, &defaults);
		if (error != 0)
			return error;
		destination = defaults->view->buffer->address;
		for (index = 0; index < 16; index++)
			write_word(destination + index * 16U + 12U, 0x3f800000U);
		error = bcm2711_native_storage_clean(defaults);
		if (error != 0)
			return error;
	}

	/* The shader record references only an existing independently owned pass allocation. */
	draw->defaults = defaults;
	shader->defaults = defaults->view->address;

	/* Succeeded: shader record construction can reference only independently uploaded complete code/scalar/default intervals. */
	return 0;
}

/* Finds an exact immutable compiled program uploaded by an earlier retained draw. */
static struct bcm2711_native_storage *
find_program(
	const struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_shader_binary *program,
	uint32_t stage)
{
	const struct bcm2711_vulkan_native_draw *owner;

	/* The pass retains all earlier owners until no referencing command can execute. */
	for (owner = draw->earlier; owner != NULL; owner = owner->next) {
		if (owner->programs[stage] == program)
			return owner->code[stage];
	}

	/* A different compiled object receives its own upload even if its words happen to match. */
	return NULL;
}

/* Encodes contiguous shader and canonical fetch records after every backing interval exists. */
static int
prepare_records(
	struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_vulkan_prepared_event *event,
	uint64_t available,
	const struct bcm2711_native_shader *shader)
{
	struct bcm2711_native_attribute attributes[BCM2711_VULKAN_VERTEX_ATTRIBUTES];
	uint32_t records;
	uint8_t *destination;
	uint32_t record_bytes;
	uint32_t bytes;
	uint32_t index;
	int error;

	/* Each fetch record receives a bounded private packed source rather than a speculative user-buffer stride. */
	kern_memset(attributes, 0, sizeof(attributes));
	error = prepare_fetch(draw, event, available, attributes);
	if (error != 0) {
		kern_logf("v3d: vertex fetch refused (%d)\n", error);
		return error;
	}

	/* The vertex programs' gl_VertexIndex base, now that the fetch is known. */
	error = vertex_base(draw);
	if (error != 0)
		return error;

	/* V3D 4.2 requires at least one CS/VS attribute read even when neither compiled program consumes an input (GFXH-930). */
	if (draw->attributes == 0) {
		attributes[0].address = shader->defaults;
		attributes[0].components = 1;
		attributes[0].coordinate_values = 1;
		attributes[0].vertex_values = 1;
		attributes[0].maximum_index = draw->vertices - 1U;
		draw->attributes = 1;
	}

	/* The mandatory unused fetch reuses owned defaults and requires no extra physical allocation; the record's size is the board encoder's. */
	record_bytes = bcm2711_native_shader_bytes();
	bytes = record_bytes + draw->attributes * BCM2711_NATIVE_ATTRIBUTE_BYTES;
	error = upload_take(draw, bytes, available, &destination, &records);
	if (error != 0)
		return error;
	error = bcm2711_native_shader_encode(shader, destination, bytes);
	if (error != 0) {
		kern_logf("v3d: shader record refused (%d): inputs %u/%u varyings %u/%u point size %u/%u point coord %u\n", error,
			  shader->programs[0].binary->input_count, shader->programs[1].binary->input_count,
			  shader->programs[1].binary->varying_count, shader->programs[2].binary->input_count,
			  shader->programs[0].binary->point_size, shader->programs[1].binary->point_size,
			  shader->programs[2].binary->point_coord);
		return error;
	}

	/* Hardware locates each attribute immediately after the shader state record. */
	for (index = 0; index < draw->attributes; index++) {
		error = bcm2711_native_attribute_encode(&attributes[index], destination + record_bytes + index * BCM2711_NATIVE_ATTRIBUTE_BYTES, BCM2711_NATIVE_ATTRIBUTE_BYTES);
		if (error != 0)
			return error;
	}

	/* No pointer can reach the native BCL before the complete records are CPU-clean. */
	kern_dcache_clean_range(destination, bytes);
	draw->shader = records;
	draw->vcm = bcm2711_native_shader_vcm(shader);

	/* Succeeded: one aligned native shader pointer and its exact attribute count describe this complete owned draw. */
	return 0;
}

/*
 * Notes the memory of each storage buffer range the vertex programs read
 * the address of: they may store into it.
 */
static int
prepare_stored(
	struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_vulkan_prepared_event *event)
{
	const struct bcm2711_shader_binary *program;
	const struct bcm2711_shader_uniform *uniform;
	struct bcm2711_buffer *buffer;
	uint64_t offset;
	uint32_t stage;
	uint32_t index;
	uint32_t known;
	int error;

	/* Each base address the coordinate or the vertex program loads, once. */
	draw->stored_count = 0;
	for (stage = 0; stage < 2U; stage++) {
		program = event->pipeline->programs[stage];
		for (index = 0; index < program->uniform_count; index++) {
			uniform = &program->uniforms[index];
			if (uniform->kind != BCM2711_SHADER_STORAGE_BASE)
				continue;
			error = bcm2711_vulkan_uniform_storage(event, uniform, &buffer, &offset);
			if (error != 0)
				return error;
			for (known = 0; known < draw->stored_count; known++) {
				if (draw->stored[known] == buffer && draw->stored_offsets[known] == offset)
					break;
			}
			if (known < draw->stored_count)
				continue;
			if (draw->stored_count == BCM2711_VULKAN_DRAW_STORED)
				return ENOTSUP;
			draw->stored[draw->stored_count] = buffer;
			draw->stored_offsets[draw->stored_count] = offset;
			draw->stored_count++;
		}
	}

	/* Succeeded: the pass tells them once it ran. */
	return 0;
}

/*
 * Writes the draw's vertex base into each word of the vertex programs'
 * uniform streams that takes it (BCM2711_SHADER_VERTEX_BASE), which the
 * streams were written with zero in.
 */
static int
vertex_base(
	struct bcm2711_vulkan_native_draw *draw)
{
	const struct bcm2711_shader_binary *program;
	uint32_t stage;
	uint32_t index;
	uint32_t changed;

	/* The coordinate and the vertex program. */
	for (stage = 0; stage < 2U; stage++) {
		program = draw->programs[stage];
		if (program == NULL || draw->uniform_words[stage] == NULL)
			return EINVAL;
		changed = 0;
		for (index = 0; index < program->uniform_count; index++) {
			if (program->uniforms[index].kind != BCM2711_SHADER_VERTEX_BASE)
				continue;
			write_word(draw->uniform_words[stage] + index * 4U, draw->vertex_base);
			changed = 1;
		}

		/* The words go out of the CPU cache again. */
		if (changed != 0)
			kern_dcache_clean_range(draw->uniform_words[stage], (size_t)program->uniform_count * 4U);
	}

	/* Succeeded: the streams have the base. */
	return 0;
}

/*
 * Describes the attribute fetch of one draw's shader inputs.
 *
 * A user draw's hardware reads each location in place from its vertex
 * buffer: address, stride and per-instance divisor go into the attribute
 * record, so no vertex is copied.  A location the hardware cannot read so,
 * and the private meta quad, take the packed copy instead, which only a
 * single-instance vertex array can use.
 */
static int
prepare_fetch(
	struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_vulkan_prepared_event *event,
	uint64_t available,
	struct bcm2711_native_attribute attributes[BCM2711_VULKAN_VERTEX_ATTRIBUTES])
{
	const struct bcm2711_shader_binary *coordinate;
	const struct bcm2711_shader_binary *vertex;
	uint32_t locations[BCM2711_VULKAN_VERTEX_ATTRIBUTES];
	uint32_t widths[BCM2711_VULKAN_VERTEX_ATTRIBUTES];
	uint32_t coordinate_widths[BCM2711_VULKAN_VERTEX_ATTRIBUTES];
	uint32_t low;
	uint32_t high;
	bool read_any;
	uint32_t input;
	uint32_t location;
	uint32_t components;
	uint32_t count;
	uint32_t index;
	bool direct;
	int error;

	/* The coordinate variant reads at most the vertex variant's canonical inputs. */
	coordinate = event->pipeline->programs[BCM2711_SHADER_COORDINATE];
	vertex = event->pipeline->programs[BCM2711_SHADER_VERTEX];
	if (coordinate->input_count > vertex->input_count || vertex->input_count > BCM2711_SHADER_INTERFACE_WORDS)
		return EINVAL;

	/* Shader locations are ascending and every declared component is a leading consecutive scalar. */
	count = 0;
	input = 0;
	while (input < vertex->input_count) {
		location = vertex->inputs[input].location;
		if (location >= BCM2711_VULKAN_VERTEX_ATTRIBUTES || count == BCM2711_VULKAN_VERTEX_ATTRIBUTES)
			return EINVAL;
		if (count != 0 && location <= vertex->inputs[input - 1U].location)
			return EINVAL;
		components = 0;
		while (input < vertex->input_count && vertex->inputs[input].location == location) {
			if (vertex->inputs[input].component != components || components == 4)
				return EINVAL;
			components++;
			input++;
		}
		locations[count] = location;
		widths[count] = components;
		count++;
	}

	/*
	 * The coordinate variant's leading components of each location, in
	 * the same ascending order; a location it does not read has none.
	 */
	input = 0;
	for (index = 0; index < count; index++) {
		coordinate_widths[index] = 0;
		while (input < coordinate->input_count && coordinate->inputs[input].location == locations[index]) {
			if (coordinate->inputs[input].component != coordinate_widths[index] ||
			    coordinate_widths[index] == widths[index])
				return EINVAL;
			coordinate_widths[index]++;
			input++;
		}
	}
	if (input != coordinate->input_count)
		return EINVAL;

	/* An indexed draw's indices are read in place as well. */
	if (event->opcode == GPU_OP_CMD_DRAW_INDEXED) {
		error = prepare_indices(draw, event);
		if (error != 0)
			return error;
	}

	/* Each location of a user draw is read in place unless one of them cannot be. */
	direct = false;
	if (event->meta == NULL)
		direct = true;
	for (index = 0; index < count && direct; index++) {
		error = direct_fetch(event, locations[index], widths[index], &attributes[index]);
		if (error == ENOTSUP) {
			direct = false;
		} else if (error != 0) {
			return error;
		}
	}

	/*
	 * The hardware reads every location in place, or from the packed copy,
	 * which holds one instance: a vertex array's vertices from its first,
	 * or the vertices an indexed draw's indices name, from the lowest, which
	 * the base vertex then subtracts from every index.
	 */
	draw->vertex_base = 0;
	if (direct) {
		draw->attributes = count;
	} else if (draw->instances != 1 || draw->base_instance != 0) {
		return ENOTSUP;
	} else if (event->opcode == GPU_OP_CMD_DRAW) {
		kern_memset(attributes, 0, sizeof(*attributes) * BCM2711_VULKAN_VERTEX_ATTRIBUTES);
		error = pack_fetch(draw, event, available, locations, widths, count, event->draw[2], draw->vertices, attributes);
		if (error != 0)
			return error;
		draw->first = 0;
		draw->vertex_base = event->draw[2];
	} else {
		error = index_range(event, &low, &high);
		if (error != 0)
			return error;
		kern_memset(attributes, 0, sizeof(*attributes) * BCM2711_VULKAN_VERTEX_ATTRIBUTES);
		error = pack_fetch(draw, event, available, locations, widths, count, low, high - low + 1U, attributes);
		if (error != 0)
			return error;
		draw->base_vertex = (uint32_t)event->draw[3] - low;
		draw->vertex_base = low;
	}

	/*
	 * The coordinate variant is given only the components it reads.  The
	 * hardware needs at least one value read by each variant (GFXH-930),
	 * so a coordinate variant that reads nothing is given one value of
	 * the first attribute, which it never loads.
	 * Procedure referenced: Mesa 25.3.6 src/broadcom/vulkan/v3dvx_cmd_buffer.c
	 * (the GFXH-930 dummy coordinate shader load).
	 */
	read_any = false;
	for (index = 0; index < count; index++) {
		attributes[index].coordinate_values = coordinate_widths[index];
		if (coordinate_widths[index] != 0)
			read_any = true;
	}
	if (count != 0 && !read_any)
		attributes[0].coordinate_values = 1;

	/* Succeeded: every attribute record points into its vertex buffer or the packed copy. */
	return 0;
}

/*
 * Resolves an indexed draw's index buffer to the interval the hardware
 * reads: from the bound offset to the end of the buffer, the first index
 * as a byte offset into it.  Recording checked that the drawn indices lie
 * inside the buffer.
 */
static int
prepare_indices(
	struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_vulkan_prepared_event *event)
{
	struct bcm2711_vulkan_resource *resource;
	struct bcm2711_v3d_view *view;
	void *cpu;
	uint64_t bytes;
	uint64_t first;
	uint32_t address;
	int error;

	/* The retained index buffer and its type, 16 or 32 bits. */
	resource = event->indices;
	if (resource == NULL || event->index_offset >= resource->bytes)
		return EINVAL;
	draw->index_size = 2U;
	if (event->index_type == VK_INDEX_TYPE_UINT32)
		draw->index_size = 4U;

	/* The interval from the bound offset to the end of the buffer, in current storage. */
	bytes = resource->bytes - event->index_offset;
	if (bytes > 0xffffffffU)
		return EINVAL;
	error = bcm2711_vulkan_resource_backing(resource, event->index_offset, bytes, &view, &address, &cpu);
	if (error != 0)
		return error;

	/* The first index is a byte offset inside that interval. */
	first = (uint64_t)event->draw[2] * draw->index_size;
	if (first > bytes)
		return EINVAL;
	draw->indexed = 1;
	draw->index_address = address;
	draw->index_bytes = (uint32_t)bytes;
	draw->first = (uint32_t)first;

	/*
	 * 32-bit indices that all fit 16 bits are read from a 16-bit copy kept
	 * until the buffer changes, which halves what binning reads of them
	 * (each instance reads its indices again).  Without one the hardware
	 * reads the 32-bit indices in place.
	 */
	if (draw->index_size == 4U && bytes >= 4U && draw->index_snapshot == NULL) {
		error = bcm2711_native_snapshot_get_indices(
			draw->space,
			view->buffer,
			address - view->address,
			(uint32_t)(bytes / 4U),
			cpu,
			(size_t)bytes,
			&draw->index_snapshot);
		if (error == 0) {
			draw->index_size = 2U;
			draw->index_address = draw->index_snapshot->pixels->view->address;
			draw->index_bytes = (uint32_t)(bytes / 4U) * 2U;
			draw->first = (uint32_t)(first / 2U);
		} else if (error != ENOTSUP) {
			return error;
		}
	}

	/* Succeeded: the hardware reads the draw's indices in place or from their 16-bit copy. */
	return 0;
}

/*
 * Describes one location the hardware reads in place from its vertex
 * buffer, or reports ENOTSUP when it cannot: the shader reads more
 * components than the format has, or the address or stride is not a
 * multiple of four bytes.
 *
 * The maximum index keeps every fetch inside the buffer, whichever
 * vertex an index or instance names (the hardware's field has 24 bits).
 */
static int
direct_fetch(
	const struct bcm2711_vulkan_prepared_event *event,
	uint32_t location,
	uint32_t components,
	struct bcm2711_native_attribute *attribute)
{
	const VkVertexInputAttributeDescription *description;
	const VkVertexInputBindingDescription *binding;
	struct bcm2711_vulkan_resource *resource;
	struct bcm2711_v3d_view *view;
	void *cpu;
	uint64_t begin;
	uint64_t bytes;
	uint64_t maximum;
	uint32_t address;
	uint32_t source_components;
	uint32_t element;
	uint32_t record;
	uint32_t index;
	int error;

	/* Immutable pipeline array counts precede all declaration searches. */
	if (event->pipeline->attribute_count > BCM2711_VULKAN_VERTEX_ATTRIBUTES || event->pipeline->binding_count > BCM2711_VULKAN_VERTEX_BINDINGS)
		return EINVAL;
	description = NULL;
	for (index = 0; index < event->pipeline->attribute_count; index++) {
		if (event->pipeline->attributes[index].location == location)
			description = &event->pipeline->attributes[index];
	}

	/* A shader-consumed location cannot inherit an undefined user vertex source. */
	if (description == NULL || description->binding >= BCM2711_VULKAN_VERTEX_BINDINGS)
		return EINVAL;
	resource = event->vertices[description->binding];
	if (resource == NULL)
		return EINVAL;

	/* The binding declaring the stride and input rate. */
	binding = NULL;
	for (index = 0; index < event->pipeline->binding_count; index++) {
		if (event->pipeline->bindings[index].binding == description->binding)
			binding = &event->pipeline->bindings[index];
	}
	if (binding == NULL)
		return EINVAL;
	error = format_components(description->format, &source_components, &element, &record);
	if (error != 0)
		return error;

	/* Missing format components would need Vulkan's defaults, which only the packed copy supplies. */
	if (components > source_components)
		return ENOTSUP;

	/* The hardware reads elements at four-byte aligned addresses and strides here. */
	begin = event->offsets[description->binding];
	if (begin > resource->bytes || description->offset > resource->bytes - begin)
		return EINVAL;
	begin += description->offset;
	if ((begin & 3U) != 0 || (binding->stride & 3U) != 0)
		return ENOTSUP;

	/* At least the first element lies inside the buffer's current storage. */
	bytes = element;
	if (bytes > resource->bytes - begin)
		return EINVAL;
	error = bcm2711_vulkan_resource_backing(resource, begin, bytes, &view, &address, &cpu);
	if (error != 0)
		return error;

	/* The last element whose bytes all lie inside the buffer bounds every fetch. */
	maximum = 0xffffffU;
	if (binding->stride != 0)
		maximum = (resource->bytes - begin - bytes) / binding->stride;
	if (maximum > 0xffffffU)
		maximum = 0xffffffU;

	/* The record: format width, the shader's leading components, stride and rate. */
	attribute->address = address;
	attribute->stride = binding->stride;
	attribute->maximum_index = (uint32_t)maximum;
	attribute->components = source_components;
	attribute->coordinate_values = components;
	attribute->vertex_values = components;
	attribute->format = record;
	attribute->divisor = 0;
	if (binding->inputRate == VK_VERTEX_INPUT_RATE_INSTANCE)
		attribute->divisor = 1;

	/* Succeeded: the record reads the location from the user's buffer. */
	return 0;
}

/*
 * Tells the bytes one location takes in a packed vertex: four a scalar the
 * shader reads, or an 8-bit or 16-bit format's element rounded up to four.
 */
static uint32_t
packed_bytes(
	const struct native_fetch *fetch)
{
	/* A converted element, aligned for the next location. */
	if (fetch->bytes != fetch->source_components * 4U)
		return (fetch->bytes + 3U) & ~3U;

	/* Succeeded: one word a scalar the shader reads. */
	return fetch->components * 4U;
}

/* Packs canonical float inputs once, supplying missing format components and rebasing the copied first vertex to zero. */
static int
pack_fetch(
	struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_vulkan_prepared_event *event,
	uint64_t available,
	const uint32_t *locations,
	const uint32_t *widths,
	uint32_t count,
	uint32_t first,
	uint32_t vertices,
	struct bcm2711_native_attribute attributes[BCM2711_VULKAN_VERTEX_ATTRIBUTES])
{
	struct native_fetch fetch[BCM2711_VULKAN_VERTEX_ATTRIBUTES];
	uint32_t fetched;
	uint8_t *destination;
	const uint8_t *source;
	uint64_t bytes;
	uint32_t stride;
	uint32_t item;
	uint32_t scalar;
	uint32_t index;
	uint32_t offset;
	int error;

	/* Resolve complete logical source intervals before any packed GPU input can be published. */
	kern_memset(fetch, 0, sizeof(fetch));
	stride = 0;
	for (index = 0; index < count; index++) {
		error = resolve_fetch(event, locations[index], widths[index], first, vertices, &fetch[index]);
		if (error != 0)
			return error;
		stride += packed_bytes(&fetch[index]);
	}

	/* Zero-input shaders need no fetch allocation; the independently uploaded defaults still exist. */
	if (stride != 0) {
		bytes = (uint64_t)vertices * stride;
		error = upload_take(draw, bytes, available, &destination, &fetched);
		if (error != 0)
			return error;

		/* Each copied vertex contains only consumed scalars; native draws start at zero after source firstVertex is applied. */
		for (item = 0; item < vertices; item++) {
			offset = 0;
			for (index = 0; index < count; index++) {
				source = fetch[index].cpu + (size_t)item * fetch[index].stride;

				/* An 8-bit or 16-bit format's element, as it is, then zero up to four bytes. */
				if (fetch[index].bytes != fetch[index].source_components * 4U) {
					kern_memset(destination + (size_t)item * stride + offset, 0, packed_bytes(&fetch[index]));
					kern_memcpy(destination + (size_t)item * stride + offset, source, fetch[index].bytes);
					offset += packed_bytes(&fetch[index]);
					continue;
				}
				for (scalar = 0; scalar < fetch[index].components; scalar++) {
					/* Missing float format components follow Vulkan's zero/one defaults instead of reading neighbouring attributes. */
					if (scalar < fetch[index].source_components)
						kern_memcpy(destination + (size_t)item * stride + offset, source + scalar * 4U, 4);
					else if (scalar == 3)
						write_word(destination + (size_t)item * stride + offset, fetch[index].one);
					else
						write_word(destination + (size_t)item * stride + offset, 0);
					offset += 4;
				}
			}
		}

		/* Exact leading counts preserve both VPM FIFOs while native maximum index cannot enter padded storage. */
		offset = 0;
		for (index = 0; index < count; index++) {
			attributes[index].address = fetched + offset;
			attributes[index].stride = stride;
			attributes[index].maximum_index = vertices - 1U;
			attributes[index].components = fetch[index].components;
			attributes[index].coordinate_values = fetch[index].components;
			attributes[index].vertex_values = fetch[index].components;
			if (fetch[index].bytes != fetch[index].source_components * 4U) {
				attributes[index].components = fetch[index].source_components;
				attributes[index].format = fetch[index].record;
			}
			offset += packed_bytes(&fetch[index]);
		}

		/* Complete packed values become device-visible before record construction. */
		kern_dcache_clean_range(destination, (size_t)bytes);
	}

	/* No attribute metadata retains a coherent source pointer after the complete packed GPU copy exists. */
	draw->attributes = count;

	/* Succeeded: all logical source strides are replaced by checked independently owned native fetch intervals. */
	return 0;
}

/* Resolves one location's exact source format, binding and last fetched logical vertex. */
static int
resolve_fetch(
	const struct bcm2711_vulkan_prepared_event *event,
	uint32_t location,
	uint32_t components,
	uint32_t first,
	uint32_t vertices,
	struct native_fetch *fetch)
{
	const VkVertexInputAttributeDescription *attribute;
	const VkVertexInputBindingDescription *binding;
	struct bcm2711_vulkan_resource *resource;
	struct bcm2711_v3d_view *view;
	void *cpu;
	uint64_t begin;
	uint64_t bytes;
	uint32_t address;
	uint32_t index;
	int error;

	/* Internal geometry already contains exactly six owned position/UV vertices; no typed buffer or fake allocation is involved. */
	if (event->meta != NULL) {
		if ((location == 0 &&
		    components != 4) ||
		    (location == 1 &&
		    components != 2) ||
		    location > 1)
			return EINVAL;
		fetch->cpu = (const uint8_t *)event->meta->vertices;
		if (location == 1)
			fetch->cpu += 16;
		fetch->stride = 24;
		fetch->source_components = components;
		fetch->components = components;
		fetch->bytes = components * 4U;
		fetch->record = 0;
		return 0;
	}

	/* Immutable pipeline array counts precede all declaration searches. */
	if (event->pipeline->attribute_count > BCM2711_VULKAN_VERTEX_ATTRIBUTES || event->pipeline->binding_count > BCM2711_VULKAN_VERTEX_BINDINGS)
		return EINVAL;
	attribute = NULL;
	for (index = 0; index < event->pipeline->attribute_count; index++) {
		if (event->pipeline->attributes[index].location == location)
			attribute = &event->pipeline->attributes[index];
	}

	/* A shader-consumed location cannot inherit an undefined user vertex source. */
	if (attribute == NULL || attribute->binding >= BCM2711_VULKAN_VERTEX_BINDINGS)
		return EINVAL;
	resource = event->vertices[attribute->binding];
	if (resource == NULL)
		return EINVAL;
	binding = NULL;
	for (index = 0; index < event->pipeline->binding_count; index++) {
		if (event->pipeline->bindings[index].binding == attribute->binding)
			binding = &event->pipeline->bindings[index];
	}

	/* Only per-vertex float fetch is implemented; absent declarations cannot provide an implicit stride. */
	if (binding == NULL || binding->inputRate != VK_VERTEX_INPUT_RATE_VERTEX)
		return EINVAL;
	error = format_components(attribute->format, &fetch->source_components, &fetch->bytes, &fetch->record);
	fetch->one = bcm2711_vulkan_attribute_one(attribute->format);
	if (error != 0)
		return error;

	/* An 8-bit or 16-bit format's elements are copied whole, so the shader reads none of its missing components. */
	if (fetch->bytes != fetch->source_components * 4U && components > fetch->source_components)
		return ENOTSUP;

	/* The first packed vertex is applied before packing; every last complete source format remains inside logical resource bytes. */
	if (vertices == 0)
		return EINVAL;
	begin = event->offsets[attribute->binding];
	if (begin > resource->bytes || attribute->offset > resource->bytes - begin)
		return EINVAL;
	begin += attribute->offset;
	bytes = (uint64_t)first * binding->stride;
	if (bytes > resource->bytes - begin)
		return EINVAL;
	begin += bytes;
	bytes = (uint64_t)(vertices - 1U) * binding->stride + fetch->bytes;
	error = bcm2711_vulkan_resource_backing(resource, begin, bytes, &view, &address, &cpu);
	if (error != 0)
		return error;
	fetch->cpu = cpu;
	fetch->stride = binding->stride;
	fetch->components = components;

	/* Succeeded: the borrowed pointer remains valid under the controller mutex until this synchronous packed copy finishes. */
	return 0;
}

/* Maps only the formats already accepted by native graphics pipeline creation to exact physical source widths. */
static int
format_components(
	VkFormat format,
	uint32_t *components,
	uint32_t *bytes,
	uint32_t *record)
{
	/* Every admitted format has one to four components, of four bytes or (8-bit and 16-bit formats) fewer. */
	*components = bcm2711_vulkan_attribute_fetch(format, bytes, record);
	if (*components == 0)
		return ENOTSUP;

	/* Succeeded: later logical source checks never use native allocation padding as another float component. */
	return 0;
}

/* Stores one numerical native word explicitly in little-endian byte order. */
static void
write_word(
	uint8_t *destination,
	uint32_t word)
{
	/* Unaligned record fields and host fixtures observe the same exact target byte order. */
	destination[0] = (uint8_t)word;
	destination[1] = (uint8_t)(word >> 8);
	destination[2] = (uint8_t)(word >> 16);
	destination[3] = (uint8_t)(word >> 24);

	/* Succeeded: the complete numerical word occupies its exact four-byte native field. */
	return;
}

/*
 * Describes the raster a texture samples: the whole RGBA8 or BGRA8 image
 * (plane 0), or a plane of a sampled NV12 picture -- 1 its luma as R8, 2 its
 * interleaved chroma as RG8 at half the width and height.
 */
static int
texture_source(
	struct bcm2711_vulkan_resource *image,
	uint32_t plane,
	uint32_t swap,
	struct native_texture_source *source)
{
#if CONFIG_DRIVER_RPI4_GPU || CONFIG_DRIVER_RPI5_GPU
	uint64_t chroma;
	uint64_t bytes;
	uint32_t pitch;
#endif
	int error;

	/* A whole colour image, or a depth image's depth, at its level 0 alone. */
	kern_memset(source, 0, sizeof(*source));
	source->image = image;
	source->levels = 1;
	if (plane == 0) {
		if (image->format == VK_FORMAT_D16_UNORM) {
			source->texel = BCM2711_NATIVE_TEXEL_DEPTH16;
		} else if (image->format == VK_FORMAT_D24_UNORM_S8_UINT || image->format == VK_FORMAT_X8_D24_UNORM_PACK32) {
			source->texel = BCM2711_NATIVE_TEXEL_DEPTH24;
		} else if (image->format == VK_FORMAT_D32_SFLOAT) {
			source->texel = BCM2711_NATIVE_TEXEL_DEPTH32F;
		} else if (bcm2711_vulkan_colour_format(image->format) != NULL) {
			source->texel = bcm2711_vulkan_colour_format(image->format)->texel;
		} else {
			return ENOTSUP;
		}
		source->offset = 0;
		source->bytes = image->bytes;
		source->width = image->width;
		source->height = image->height;
		source->pitch = image->pitch;
		source->swap = swap;

		/*
		 * A four-sample image is a raster twice as wide and high, each
		 * pixel's samples a 2x2 block, which a fetch of one sample reads
		 * as a texel (Mesa 26.2.6 src/broadcom/compiler/
		 * v3d_nir_lower_txf_ms.c).
		 */
		if (image->samples == 4U) {
			source->width = image->width * 2U;
			source->height = image->height * 2U;
		}
	}

#if CONFIG_DRIVER_RPI4_GPU || CONFIG_DRIVER_RPI5_GPU
	/* A plane of an NV12 picture, in the decoder's layout (vulkan-video.c). */
	if (plane != 0) {
		if (image->format != (VkFormat)BCM2711_VIDEO_FORMAT_NV12)
			return ENOTSUP;
		bcm2711_vulkan_video_nv12_layout(image->width, image->height, &pitch, &chroma, &bytes);
		if (bytes > image->bytes)
			return EINVAL;
		source->pitch = pitch;
		if (plane == 1U) {
			/* The luma rows from the image's start. */
			source->offset = 0;
			source->bytes = chroma;
			source->width = image->width;
			source->height = image->height;
			source->texel = BCM2711_NATIVE_TEXEL_R8;
		} else if (plane == 2U) {
			/* The chroma rows after the luma plane, one Cb and Cr pair for every two by two samples. */
			source->offset = chroma;
			source->bytes = bytes - chroma;
			source->width = (image->width + 1U) / 2U;
			source->height = (image->height + 1U) / 2U;
			source->texel = BCM2711_NATIVE_TEXEL_RG8;
		} else {
			return EINVAL;
		}
	}
#else
	/* Without video, an image has no planes. */
	if (plane != 0)
		return ENOTSUP;
#endif

	/* The texel's size and native type. */
	error = bcm2711_native_texel_layout(source->texel, &source->texel_bytes, &source->type);
	if (error != 0)
		return error;

	/* Succeeded: the source names the raster's place, extent and texels. */
	return 0;
}

/*
 * Turns a D24S8 image's source into the source of its stencil: the same
 * 32-bit pixels read as RGBA8UI, the view's swizzle composed after the
 * stencil's own (red, zero, zero, one).
 */
static int
stencil_source(
	struct native_texture_source *source)
{
	uint32_t index;
	int error;

	/* Only a D24S8 image has a stencil to read. */
	if (source->texel != BCM2711_NATIVE_TEXEL_DEPTH24 || source->image->format != VK_FORMAT_D24_UNORM_S8_UINT)
		return EINVAL;
	source->texel = BCM2711_NATIVE_TEXEL_RGBA8UI;
	source->swap = 0;
	error = bcm2711_native_texel_layout(source->texel, &source->texel_bytes, &source->type);
	if (error != 0)
		return error;

	/* Each component selects what the stencil's own swizzle gives. */
	for (index = 0; index < 4U; index++) {
		if (source->swizzle[index] == (uint32_t)VK_COMPONENT_SWIZZLE_IDENTITY)
			source->swizzle[index] = (uint32_t)VK_COMPONENT_SWIZZLE_R + index;
		source->swizzle[index] = stencil_swizzle(source->swizzle[index]);
	}

	/* Succeeded: the source reads the stencil byte in red. */
	return 0;
}

/*
 * Turns a colour image's source into the source of a view of it in another
 * colour format of the same texel size: the same raster, sampled as the
 * view's format with its own red and blue order.
 */
static int
view_source(
	struct native_texture_source *source,
	VkFormat format)
{
	const struct bcm2711_vulkan_colour_format *colour;
	int error;

	/* A colour format of the texel's size. */
	colour = bcm2711_vulkan_colour_format(format);
	if (colour == NULL || colour->bytes != source->texel_bytes)
		return EINVAL;
	source->texel = colour->texel;
	source->swap = colour->swap;
	error = bcm2711_native_texel_layout(source->texel, &source->texel_bytes, &source->type);
	if (error != 0)
		return error;

	/* Succeeded: the source reads the raster as the view's format. */
	return 0;
}

/* Gives what a view's component selector reads of the stencil's (red, zero, zero, one). */
static uint32_t
stencil_swizzle(
	uint32_t selector)
{
	/* Red is the stencil; green and blue hold depth bits, which read zero; alpha reads one. */
	switch (selector) {
	case VK_COMPONENT_SWIZZLE_R:
		return (uint32_t)VK_COMPONENT_SWIZZLE_R;
	case VK_COMPONENT_SWIZZLE_G:
	case VK_COMPONENT_SWIZZLE_B:
		return (uint32_t)VK_COMPONENT_SWIZZLE_ZERO;
	case VK_COMPONENT_SWIZZLE_A:
		return (uint32_t)VK_COMPONENT_SWIZZLE_ONE;
	default:
		break;
	}

	/* Succeeded: a constant selector is kept. */
	return selector;
}

/* Reports whether the texture formatting unit can read the raster image at address. */
static bool
conversion_supported(
	const struct native_texture_source *source,
	uint32_t address)
{
	/*
	 * The unit copies texels unchanged: RGBA8 (which also keeps BGRA bytes
	 * in place), and the R8 and RG8 planes of a picture (the
	 * unit's one- and two-byte UIF matched the CPU's on the Pi).  A depth
	 * and the other colour formats are left to the CPU, which copies their
	 * bytes as they are.
	 */
	if (source->texel != BCM2711_NATIVE_TEXEL_RGBA8 &&
	    source->texel != BCM2711_NATIVE_TEXEL_RGBA8_SRGB &&
	    source->texel != BCM2711_NATIVE_TEXEL_R8 &&
	    source->texel != BCM2711_NATIVE_TEXEL_RG8)
		return false;

	/* Raster input is addressed in whole texels from a 64-byte aligned start. */
	if ((address & 63U) != 0 ||
	    (source->pitch % source->texel_bytes) != 0 ||
	    source->pitch / source->texel_bytes < source->width)
		return false;

	/* The stride field holds sixteen bits of texels. */
	if (source->pitch / source->texel_bytes > 0xffffU)
		return false;

	/* Succeeded: the unit reads this raster. */
	return true;
}

/*
 * Describes one raster-to-UIF conversion by the texture formatting unit.
 *
 * ENOTSUP leaves the CPU conversion in charge of a layout the unit cannot read.
 */
static int
prepare_conversion(
	const struct native_texture_source *source,
	uint32_t address,
	const struct bcm2711_native_storage *pixels,
	uint32_t bytes,
	uint32_t levels,
	const struct bcm2711_native_miptree *tree,
	struct bcm2711_v3d_tfu_job *tfu)
{
	struct bcm2711_native_conversion conversion;
	uint64_t input_bytes;
	uint32_t block_height;
	bool supported;
	int error;

	/* Formats and layouts the unit cannot read stay with the CPU conversion. */
	supported = conversion_supported(source, address);
	if (!supported)
		return ENOTSUP;

	/* The read covers every visible texel of every row inside the source's binding. */
	input_bytes = (uint64_t)(source->height - 1U) * source->pitch + (uint64_t)source->width * source->texel_bytes;
	if (input_bytes > source->bytes || input_bytes > 0xffffffffU)
		return EINVAL;

	/* The output is the whole strict UIF scratch image, without extra block padding. */
	if (bytes > pixels->bytes || (pixels->view->address & 63U) != 0)
		return EINVAL;

	/*
	 * Input is raster of the texel's type and of the given stride in
	 * texels; output is UIF without XOR at level 0, its rows the image's
	 * whole UIF blocks.
	 */
	kern_memset(tfu, 0, sizeof(*tfu));
	tfu->input = address;
	tfu->input_bytes = (uint32_t)input_bytes;
	tfu->output = pixels->view->address;
	tfu->output_bytes = bytes;
	tfu->stride = source->pitch / source->texel_bytes;
	tfu->size = (source->height << 16) | source->width;
	kern_memset(&conversion, 0, sizeof(conversion));
	conversion.type = source->type;
	conversion.texel_bytes = source->texel_bytes;
	conversion.tiling = BCM2711_NATIVE_TILING_UIF;
	conversion.height = source->height;
	block_height = source->texel_bytes == 1U ? 16U : 8U;
	conversion.padded_height = (source->height + block_height - 1U) / block_height * block_height;

	/* A mip tree's level 0 goes to its place in the tree, in its own tiling and UB pad (the smaller levels follow, convert_textures). */
	if (levels > 1U) {
		tfu->output = pixels->view->address + tree->level[0].offset;
		tfu->output_bytes = tree->level[0].bytes;
		conversion.tiling = tree->level[0].tiling;
		conversion.padded_height = tree->level[0].padded_height;
	}
	error = bcm2711_native_conversion_words(&conversion, &tfu->output_format, &tfu->configuration);
	if (error != 0)
		return error;

	/* Succeeded: the pass runs this conversion before any draw samples the pixels. */
	return 0;
}

/*
 * Tells how many mip levels a texture is sampled with: the source's when the
 * texture formatting unit converts each of them (unit) from four-byte
 * texels and their tree can be laid out (tree, a 3D view's with its
 * slices), otherwise one.
 */
static uint32_t
mip_levels(
	const struct native_texture_source *source,
	uint32_t address,
	bool unit,
	struct bcm2711_native_miptree *tree)
{
	struct bcm2711_vulkan_image_level level;
	uint32_t depth;
	uint32_t index;
	int error;

	/* Level 0 alone without the unit, or for another texel. */
	if (source->levels <= 1U || !unit || source->texel_bytes != 4U || source->offset != source->layer_base)
		return 1;

	/* The tree the hardware reads (none on a unit with no layout here). */
	depth = 1;
	if (source->volume != 0)
		depth = source->layers;
	error = bcm2711_native_miptree_layout(source->width, source->height, depth, source->levels, tree);
	if (error != 0)
		return 1;

	/* Every smaller level's raster is one the unit reads. */
	for (index = 1; index < source->levels; index++) {
		error = bcm2711_vulkan_image_level(source->image, index, &level);
		if (error != 0)
			return 1;
		if (((address + (uint32_t)level.offset) & 63U) != 0 || (level.pitch & 3U) != 0)
			return 1;
	}

	/* Succeeded: the tree's levels. */
	return source->levels;
}

/*
 * Describes the conversion of one smaller level (1 or more) of a converted
 * mip tree: the level's raster after level 0's in the image, into its place
 * and tiling in the tree, after the job of level 0 (entry->tfu).
 */
int
bcm2711_vulkan_native_mip_job(
	const struct bcm2711_vulkan_native_texture_copy *entry,
	uint32_t index,
	struct bcm2711_v3d_tfu_job *tfu)
{
	struct bcm2711_vulkan_image_level level;
	struct bcm2711_native_miptree tree;
	struct bcm2711_native_conversion conversion;
	uint64_t input_bytes;
	uint32_t texel_bytes;
	uint32_t depth;
	int error;

	/* Only a tree's smaller levels, laid out as when the texture was prepared (a 3D tree with its slices). */
	if (entry->levels <= 1U || index == 0 || index >= entry->levels)
		return EINVAL;
	depth = 1;
	if (entry->volume)
		depth = entry->layers;
	error = bcm2711_native_miptree_layout(entry->image->width, entry->image->height, depth, entry->levels, &tree);
	if (error != 0)
		return error;
	error = bcm2711_vulkan_image_level(entry->image, index, &level);
	if (error != 0)
		return error;

	/* The level's rows, from level 0's input moved by the level's place in the image. */
	input_bytes = (uint64_t)(level.height - 1U) * level.pitch + (uint64_t)level.width * 4U;
	if (input_bytes > 0xffffffffU)
		return EINVAL;
	kern_memset(tfu, 0, sizeof(*tfu));
	tfu->input = entry->tfu.input + (uint32_t)level.offset;
	tfu->input_bytes = (uint32_t)input_bytes;
	tfu->output = entry->pixels->view->address + tree.level[index].offset;
	tfu->output_bytes = tree.level[index].bytes;
	tfu->stride = level.pitch / 4U;
	tfu->size = (level.height << 16) | level.width;

	/* The level is RGBA8 (the only texel a tree has) in its own tiling and padded rows. */
	error = bcm2711_native_texel_layout(BCM2711_NATIVE_TEXEL_RGBA8, &texel_bytes, &conversion.type);
	if (error != 0)
		return error;
	conversion.texel_bytes = texel_bytes;
	conversion.tiling = tree.level[index].tiling;
	conversion.height = level.height;
	conversion.padded_height = tree.level[index].padded_height;
	error = bcm2711_native_conversion_words(&conversion, &tfu->output_format, &tfu->configuration);
	if (error != 0)
		return error;

	/* Succeeded: the pass runs it after level 0's. */
	return 0;
}

/*
 * Describes the conversion of one slice of one level of a converted 3D mip
 * tree (the level's raster slice in the image, into its place in the
 * tree's level), and reports the slices the level has.
 */
int
bcm2711_vulkan_native_volume_job(
	const struct bcm2711_vulkan_native_texture_copy *entry,
	uint32_t level,
	uint32_t slice,
	struct bcm2711_v3d_tfu_job *tfu,
	uint32_t *slices)
{
	struct bcm2711_native_miptree tree;
	int error;

	/* Only a 3D tree's levels, laid out as when the texture was prepared. */
	if (!entry->volume || entry->levels <= 1U || level >= entry->levels)
		return EINVAL;
	error = bcm2711_native_miptree_layout(entry->image->width, entry->image->height, entry->layers, entry->levels, &tree);
	if (error != 0)
		return error;
	if (slice >= tree.level[level].depth)
		return EINVAL;

	/* The level's first slice: level 0's is the texture's own job, a smaller level's its mip job. */
	if (level == 0) {
		*tfu = entry->tfu;
	} else {
		error = bcm2711_vulkan_native_mip_job(entry, level, tfu);
		if (error != 0)
			return error;
	}

	/* The slice, one slice of the image's raster and one of the level's bytes further on. */
	tfu->input += (uint32_t)(slice * entry->input_stride);
	tfu->output += slice * tree.level[level].bytes;
	*slices = tree.level[level].depth;

	/* Succeeded: the job converts the slice. */
	return 0;
}

/* Stages one transfer source with exact nearest/linear clamp semantics and optional raw-channel copy interpretation. */
static int
prepare_meta_texture(
	struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_vulkan_meta_draw *meta,
	uint64_t available)
{
	const struct bcm2711_vulkan_colour_format *colour;
	struct bcm2711_vulkan_sampler sampler;
	struct native_texture_source source;
	uint32_t swap;
	int error;

	/* Meta recording validation supplies an actual bound colour source; its application usage is transfer rather than sampled. */
	if (meta->image == NULL || meta->image->memory == NULL)
		return EINVAL;
	if (meta->filter != VK_FILTER_NEAREST && meta->filter != VK_FILTER_LINEAR)
		return ENOTSUP;

	/* Clamp is to the complete source image, as required for Vulkan blit; one mip has no independent mip filtering state. */
	kern_memset(&sampler, 0, sizeof(sampler));
	sampler.mag = meta->filter;
	sampler.min = meta->filter;
	sampler.u = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.v = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	swap = 0;
	colour = bcm2711_vulkan_colour_format(meta->image->format);
	if (!meta->raw && colour != NULL && colour->swap != 0)
		swap = 1;
	error = texture_source(meta->image, 0, swap, &source);
	if (error != 0)
		return error;
	error = prepare_texture_image(draw, &source, &sampler, available, &draw->bindings[0][0]);
	if (error != 0)
		return error;

	/* Succeeded: transfer shader binding zero owns all staged texels and numerical sampler/texture records. */
	return 0;
}

/* Finds a same-pass raster snapshot without transferring or duplicating its allocation ownership. */
static struct bcm2711_native_storage *
find_texture(
	const struct bcm2711_vulkan_native_draw *draw,
	const struct bcm2711_vulkan_resource *image,
	uint64_t offset,
	uint32_t levels,
	uint32_t layers)
{
	const struct bcm2711_vulkan_native_draw *owner;
	uint32_t index;

	/* Multiple descriptors in this draw may use the same raster with different sampler records. */
	for (index = 0; index < draw->texture_count; index++) {
		if (draw->textures[index].image == image &&
		    draw->textures[index].offset == offset &&
		    draw->textures[index].levels == levels &&
		    draw->textures[index].layers == layers)
			return draw->textures[index].pixels;
	}

	/* The pass retains every earlier owner until all referencing commands have stopped. */
	owner = draw->earlier;
	while (owner != NULL) {
		for (index = 0; index < owner->texture_count; index++) {
			if (owner->textures[index].image == image &&
			    owner->textures[index].offset == offset &&
			    owner->textures[index].levels == levels &&
			    owner->textures[index].layers == layers)
				return owner->textures[index].pixels;
		}

		/* Traverse only the caller's completed prefix, never an unrelated pass or frame. */
		owner = owner->next;
	}

	/* No retained snapshot exists in this pass; the caller must convert the current raster. */
	return NULL;
}

/*
 * Frees a pass pool's draw chunks and releases its upload chunks.
 */
int
bcm2711_vulkan_native_draw_pool_release(
	struct bcm2711_vulkan_native_draw_pool *pool)
{
	struct bcm2711_vulkan_native_draw_chunk *chunk;
	struct bcm2711_vulkan_native_draw_chunk *next;
	struct bcm2711_vulkan_native_upload_chunk *upload;
	struct bcm2711_vulkan_native_upload_chunk *following;
	int first;
	int error;

	/* Every draw of every chunk has been released by the pass. */
	for (chunk = pool->chunks; chunk != NULL; chunk = next) {
		next = chunk->next;
		kern_free(chunk);
	}
	pool->chunks = NULL;

	/* The upload chunks retire after the pass's DMA; a failed translation teardown stays with the native space. */
	first = 0;
	for (upload = pool->uploads; upload != NULL; upload = following) {
		following = upload->next;
		error = bcm2711_native_storage_release(upload->storage->space, &upload->storage, true);
		if (first == 0 && error != 0)
			first = error;
		kern_free(upload);
	}
	pool->uploads = NULL;

	/* Reports the first failed upload release. */
	if (first != 0)
		return first;

	/* Succeeded: the pool owns nothing. */
	return 0;
}

/* Takes the next zeroed draw from a pass pool, adding a chunk when the newest is full. */
static struct bcm2711_vulkan_native_draw *
pool_take(
	struct bcm2711_vulkan_native_draw_pool *pool)
{
	struct bcm2711_vulkan_native_draw_chunk *chunk;

	/* A new chunk goes to the head of the pool; its draws are zeroed. */
	chunk = pool->chunks;
	if (chunk == NULL || chunk->used == BCM2711_VULKAN_DRAW_CHUNK) {
		chunk = kern_calloc(1, sizeof(*chunk));
		if (chunk == NULL)
			return NULL;
		chunk->next = pool->chunks;
		pool->chunks = chunk;
	}

	/* Reports the next unused draw of the newest chunk. */
	chunk->used++;
	return &chunk->draws[chunk->used - 1U];
}

/*
 * Carves one zeroed, aligned upload for a draw and reports its CPU and GPU addresses.
 *
 * A pass's draw takes it from the pool's newest upload chunk, adding a
 * chunk when it does not fit; the chunk is zeroed and cleaned once when it
 * is made, and the caller cleans the bytes it writes.  An independent draw,
 * or an upload larger than NATIVE_UPLOAD_LARGEST, gets storage of its own.
 */
static int
upload_take(
	struct bcm2711_vulkan_native_draw *draw,
	uint64_t bytes,
	uint64_t available,
	uint8_t **cpu,
	uint32_t *gpu)
{
	struct bcm2711_vulkan_native_upload_chunk *chunk;
	struct bcm2711_native_storage *storage;
	uint32_t offset;
	int error;

	/* An independent draw or a large upload keeps the per-allocation path. */
	if (draw->pool == NULL || bytes == 0 || bytes > NATIVE_UPLOAD_LARGEST) {
		error = allocate_storage(draw, bytes, available, NULL, BCM2711_NATIVE_STORAGE_ZEROED, &storage);
		if (error != 0)
			return error;
		*cpu = storage->view->buffer->address;
		*gpu = storage->view->address;
		return 0;
	}

	/* The newest chunk serves the upload when the aligned bytes still fit in it. */
	chunk = draw->pool->uploads;
	offset = 0;
	if (chunk != NULL)
		offset = (chunk->used + NATIVE_UPLOAD_ALIGNMENT - 1U) & ~(NATIVE_UPLOAD_ALIGNMENT - 1U);
	if (chunk == NULL || offset + bytes > NATIVE_UPLOAD_CHUNK_BYTES) {
		/* A new chunk counts against the job's padded staging budget like any upload. */
		if (draw->bytes > available || NATIVE_UPLOAD_CHUNK_BYTES > available - draw->bytes)
			return ENOMEM;
		chunk = kern_calloc(1, sizeof(*chunk));
		if (chunk == NULL)
			return ENOMEM;
		/* Each carved upload writes all of its bytes the device reads; a reused chunk is not zeroed. */
		error = bcm2711_native_storage_create_as(draw->space, NATIVE_UPLOAD_CHUNK_BYTES, BCM2711_NATIVE_STORAGE_WRITTEN, &chunk->storage);
		if (error != 0) {
			kern_free(chunk);
			return error;
		}

		/* The chunk is written back once (a new one zeroed, a reused one as the cache kept it clean), so no dirty line can later land over device-read bytes. */
		error = bcm2711_native_storage_clean(chunk->storage);
		if (error != 0) {
			(void)bcm2711_native_storage_release(draw->space, &chunk->storage, true);
			kern_free(chunk);
			return error;
		}
		chunk->next = draw->pool->uploads;
		draw->pool->uploads = chunk;
		draw->bytes += NATIVE_UPLOAD_CHUNK_BYTES;
		offset = 0;
	}

	/* Succeeded: the caller writes the carved bytes and cleans them before any pointer reaches the device. */
	chunk->used = offset + (uint32_t)bytes;
	*cpu = (uint8_t *)chunk->storage->view->buffer->address + offset;
	*gpu = chunk->storage->view->address + offset;
	return 0;
}

/*
 * Finds the lowest and highest vertex an indexed draw's indices name, after
 * its vertex offset, reading them from the bound index buffer.
 *
 * Primitive restart is off, so every index names a vertex; a vertex before
 * the first of the buffers is refused.
 */
static int
index_range(
	const struct bcm2711_vulkan_prepared_event *event,
	uint32_t *low,
	uint32_t *high)
{
	struct bcm2711_vulkan_resource *resource;
	struct bcm2711_v3d_view *view;
	const uint8_t *source;
	void *cpu;
	uint64_t begin;
	uint64_t bytes;
	int64_t vertex;
	int64_t lowest;
	int64_t highest;
	uint32_t size;
	uint32_t index;
	uint32_t value;
	uint32_t address;
	int error;

	/* The draw's indices, inside the bound buffer's current storage. */
	resource = event->indices;
	size = 2U;
	if (event->index_type == VK_INDEX_TYPE_UINT32)
		size = 4U;
	if (resource == NULL || event->draw[0] == 0)
		return EINVAL;
	begin = event->index_offset + (uint64_t)event->draw[2] * size;
	bytes = (uint64_t)event->draw[0] * size;
	if (begin > resource->bytes || bytes > resource->bytes - begin)
		return EINVAL;
	error = bcm2711_vulkan_resource_backing(resource, begin, bytes, &view, &address, &cpu);
	if (error != 0)
		return error;

	/* Each index, little-endian, plus the signed vertex offset. */
	source = cpu;
	lowest = INT64_MAX;
	highest = INT64_MIN;
	for (index = 0; index < event->draw[0]; index++) {
		value = (uint32_t)source[0] | (uint32_t)source[1] << 8;
		if (size == 4U)
			value |= (uint32_t)source[2] << 16 | (uint32_t)source[3] << 24;
		source += size;
		vertex = (int64_t)value + (int32_t)event->draw[3];
		if (vertex < lowest)
			lowest = vertex;
		if (vertex > highest)
			highest = vertex;
	}

	/* The vertices lie at or after the start of the buffers, within what a 32-bit index reaches. */
	if (lowest < 0 || highest > 0xffffffffLL)
		return EINVAL;
	*low = (uint32_t)lowest;
	*high = (uint32_t)highest;

	/* Succeeded: the range of vertices the draw reads. */
	return 0;
}
