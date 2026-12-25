/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the VideoCore driver's cached memory type on the V3D 7.1.
 *
 * The test includes the real vk/vulkan-resource.c, and links the real
 * vk/vulkan-memory.c, vk/vulkan-query.c, buffer.c, v3d-memory.c, share.c and
 * the wire codec, over a fake physical allocator, a fake object registry and a
 * cache clean that records what it was asked to clean.  Two other parts include
 * the real vk/vulkan-video-hevc.c and render-device.c.
 *
 * It checks:
 *   - the 7.1 reports a second, cached and not coherent type, and the first one
 *     is unchanged; the 4.2 reports one type;
 *   - only an NV12 picture whose usage is SAMPLED and TRANSFER_SRC may use the
 *     cached type, and only on the 7.1;
 *   - an allocation names a type the engine has, and an import of a run whose
 *     CPU mapping the named type does not match is refused as a foreign handle;
 *   - a video session binds only the coherent type, and a picture on a cached
 *     run is never handed to the video block;
 *   - an export whose described type does not match the run is refused;
 *   - a cached run is zeroed and then cleaned to memory before it is exported
 *     and before it is imported; a coherent one is not cleaned;
 *   - a placement that demands coherence refuses the cached type;
 *   - binding a cached allocation to anything but such a picture fails, and the
 *     native backing of anything else refuses a cached run.
 *
 * Build and run:
 *   sh tests/videocore-cached-memory-host-test.sh [WORKDIR]
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Host process typedefs stay distinct from the kernel scheduler's names. */
typedef int32_t tid_t;
#define sigset_t cached_kernel_sigset_t
#include "../src/drivers/gpu/videocore/vk/vulkan-resource.c"
#include "drivers/gpu/videocore/share.h"
#include "drivers/gpu/videocore/vk/vulkan-device.h"
#undef sigset_t

#include "videocore-cached-memory-parts.h"

#define CHECK(condition) do { \
	check_count++; \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		exit(1); \
	} \
} while (0)

/* The size of every run, and how many the machine has. */
#define RUN_BYTES	(256U * 1024U)
#define RUNS		16U

/* The picture's side, and the memory it takes. */
#define SIDE		64U
#define PICTURE_BYTES	8192U

/* The wire identities of the one device and the things made on it. */
#define DEVICE_ID	1U
#define PHYSICAL_ID	2U

/* The machine's runs, and which are taken. */
static _Alignas(4096) unsigned char ram[RUNS][RUN_BYTES];
static int taken[RUNS];

/* The page table, the engine, the render device and its one session. */
static _Alignas(4096) uint32_t table[1024U * 1024U];
static struct bcm2711_buffer table_buffer;
static struct bcm2711_v3d engine;
static struct bcm2711_render_device controller;
static struct bcm2711_render_session render;
static struct bcm2711_vulkan_session session;
static uint8_t arena_bytes[65536];

/* The fake registry. */
static struct bcm2711_vulkan_object objects[64];
static unsigned object_count;

/* The cache cleans asked for: how many, and the last one's range. */
static unsigned cleans;
static const void *cleaned_address;
static size_t cleaned_bytes;

/* The wire of one command and its reply. */
static uint8_t wire[512];
static size_t wire_bytes;
static uint8_t answer[4096];
static struct i915_wire_reader reader;
static struct i915_wire_writer writer;

static unsigned check_count;

static void start(unsigned version);
static void begin(void);
static void put32(uint32_t value);
static void put64(uint64_t value);
static void open_command(void);
static uint32_t get32(size_t offset);
static uint64_t get64(size_t offset);
static int allocate(uint64_t identity, uint64_t bytes, uint32_t type, int import_resource);
static struct bcm2711_vulkan_memory *memory_of(uint64_t identity);
static struct bcm2711_vulkan_resource *image_create(uint64_t identity, VkFormat format, VkImageUsageFlags usage);
static struct bcm2711_vulkan_resource *buffer_create(uint64_t identity);
static uint32_t type_bits(enum i915_vk_object_kind kind, uint64_t identity);
static int blob(uint64_t identity, uint64_t bytes, uint32_t placement_flags, struct bcm2711_buffer **buffer);
static int bind(enum i915_vk_object_kind kind, uint64_t identity, uint64_t memory, uint32_t *status);
static void test_types(void);
static void test_requirements(void);
static void test_allocate(void);
static void test_blob(void);
static void test_import(void);
static void test_bind(void);
static uint32_t video_bind(uint32_t index, uint64_t memory);
static void test_video(void);
static void test_export(void);

/* The physical allocator: the first run that is not taken. */
int
kern_pmem_alloc_limited(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	struct kern_pmem *run)
{
	unsigned index;

	(void)alignment;
	(void)max_address;
	(void)boundary;
	CHECK(size <= RUN_BYTES);
	for (index = 0; index < RUNS; index++) {
		if (taken[index])
			continue;
		taken[index] = 1;
		memset(ram[index], 0xa5, RUN_BYTES);
		run->paddr = (kern_physaddr_t)(0x100000U + index * RUN_BYTES);
		run->size = size;
		return 0;
	}
	return ENOMEM;
}

/* Takes a run back. */
int
kern_pmem_free(
	struct kern_pmem *run)
{
	unsigned index;

	index = (unsigned)((run->paddr - 0x100000U) / RUN_BYTES);
	CHECK(index < RUNS && taken[index]);
	taken[index] = 0;
	run->size = 0;
	return 0;
}

/* The CPU's cached view of a run. */
void *
kern_pmem_to_kernel(
	kern_physaddr_t address)
{
	return ram[(address - 0x100000U) / RUN_BYTES];
}

/* The non-cacheable view of a run is the same bytes here. */
int
kern_pmem_map_uncached(
	const struct kern_pmem *run,
	void **mapped)
{
	*mapped = ram[(run->paddr - 0x100000U) / RUN_BYTES];
	return 0;
}

int
kern_pmem_unmap_uncached(
	void *mapped,
	size_t size)
{
	(void)mapped;
	(void)size;
	return 0;
}

/* No pool here. */
int
bcm2711_buffer_pool_take(
	size_t bytes,
	size_t alignment,
	uint64_t limit,
	struct kern_pmem *run)
{
	(void)bytes;
	(void)alignment;
	(void)limit;
	(void)run;
	return ENOMEM;
}

int
bcm2711_buffer_pool_give(
	struct kern_pmem *run)
{
	(void)run;
	CHECK(0);
	return EINVAL;
}

/* The translations always succeed. */
int
bcm2711_v3d_pages_map(
	uint32_t *pages,
	uint32_t virtual_address,
	uint64_t physical_address,
	uint64_t bytes)
{
	(void)pages;
	(void)virtual_address;
	(void)physical_address;
	(void)bytes;
	return 0;
}

int
bcm2711_v3d_pages_unmap(
	uint32_t *pages,
	uint32_t virtual_address,
	uint64_t bytes)
{
	(void)pages;
	(void)virtual_address;
	(void)bytes;
	return 0;
}

int
bcm2711_v3d_hardware_pages_sync(
	struct bcm2711_v3d *native,
	uint32_t address,
	uint64_t bytes)
{
	(void)native;
	(void)address;
	(void)bytes;
	return 0;
}

/* The one allocation-resource lookup an import makes. */
struct bcm2711_render_resource *
bcm2711_render_find(
	struct bcm2711_render_session *owner,
	uint32_t identifier)
{
	struct bcm2711_render_resource *resource;

	for (resource = owner->resources; resource != NULL; resource = resource->next) {
		if (resource->identifier == identifier)
			return resource;
	}
	return NULL;
}

/* The fake registry: a flat list, never emptied within one case. */
struct bcm2711_vulkan_object *
bcm2711_vulkan_object_find(
	struct bcm2711_vulkan_session *owner,
	enum i915_vk_object_kind kind,
	uint64_t identity)
{
	unsigned index;

	(void)owner;
	for (index = 0; index < object_count; index++) {
		if (objects[index].kind == kind && objects[index].identity == identity)
			return &objects[index];
	}
	return NULL;
}

int
bcm2711_vulkan_object_publish(
	struct bcm2711_vulkan_session *owner,
	enum i915_vk_object_kind kind,
	uint64_t identity,
	void *payload,
	int (*destroy)(struct bcm2711_vulkan_session *, void *),
	struct bcm2711_vulkan_object **object)
{
	struct bcm2711_vulkan_object *entry;

	CHECK(object_count < 64U);
	entry = &objects[object_count];
	object_count++;
	memset(entry, 0, sizeof(*entry));
	entry->session = owner;
	entry->kind = kind;
	entry->identity = identity;
	entry->payload = payload;
	entry->destroy = destroy;
	*object = entry;
	return 0;
}

int
bcm2711_vulkan_object_retain(
	struct bcm2711_vulkan_object *object)
{
	object->references++;
	return 0;
}

int
bcm2711_vulkan_object_release(
	struct bcm2711_vulkan_object *object)
{
	(void)object;
	return 0;
}

int
bcm2711_vulkan_object_remove(
	struct bcm2711_vulkan_session *owner,
	enum i915_vk_object_kind kind,
	uint64_t identity)
{
	(void)owner;
	(void)kind;
	(void)identity;
	CHECK(0);
	return EINVAL;
}

/* No release here may fail the renderer. */
void
drv_gpu_report_error(
	struct drv_gpu_device *gpu,
	int error)
{
	(void)gpu;
	(void)error;
	CHECK(0);
}

/* One thread: the locks do nothing. */
void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

void
spin_init(
	struct spinlock *lock,
	unsigned rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

/* The kernel's heap, log, barrier and cache. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void
kern_free(
	void *memory)
{
	free(memory);
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

void
kern_dcache_clean_range(
	const void *address,
	size_t bytes)
{
	cleans++;
	cleaned_address = address;
	cleaned_bytes = bytes;
}

/* The rest of the driver the reached paths name, doing nothing here. */
void
kern_io_write_barrier(void)
{
}

bool
bcm2711_render_failure_line(
	struct bcm2711_render_device *owner)
{
	(void)owner;
	return false;
}

int
bcm2711_native_snapshot_prune(
	struct bcm2711_v3d_space *space)
{
	(void)space;
	return 0;
}

bool
bcm2711_vulkan_video_session(
	const struct bcm2711_vulkan_session *owner)
{
	(void)owner;
	return false;
}

uint32_t
bcm2711_vulkan_attribute_components(
	VkFormat format)
{
	(void)format;
	return 0;
}

/* Runs every case. */
int
main(void)
{
	test_types();
	test_requirements();
	test_allocate();
	test_blob();
	test_import();
	test_bind();
	test_video();
	test_export();

	/* Succeeded: no case failed. */
	printf("PASS (%u checks)\n", check_count);
	return 0;
}

/* Readies a machine with every run free, an empty registry and an engine of the version (7 for the 7.1). */
static void
start(
	unsigned version)
{
	static struct bcm2711_vulkan_object *device;
	int error;

	memset(taken, 0, sizeof(taken));
	memset(&engine, 0, sizeof(engine));
	memset(&controller, 0, sizeof(controller));
	memset(&render, 0, sizeof(render));
	memset(&session, 0, sizeof(session));
	object_count = 0;
	table_buffer.address = table;
	engine.hardware.pages = &table_buffer;
	engine.hardware.ready = true;
	engine.hardware.physical_bits = 36;
	engine.hardware.hub_ident[1] = version;
	controller.space.native = &engine;
	render.device = &controller;
	session.render = &render;
	session.arena.base = arena_bytes;
	session.arena.size = sizeof(arena_bytes);
	cleans = 0;
	error = bcm2711_vulkan_object_publish(&session, I915_VK_OBJ_DEVICE, DEVICE_ID, &controller, NULL, &device);
	CHECK(error == 0);
	error = bcm2711_vulkan_object_publish(&session, I915_VK_OBJ_PHYSICAL_DEVICE, PHYSICAL_ID, &controller, NULL, &device);
	CHECK(error == 0);
}

/* Starts an empty command. */
static void
begin(void)
{
	wire_bytes = 0;
}

static void
put32(
	uint32_t value)
{
	memcpy(wire + wire_bytes, &value, sizeof(value));
	wire_bytes += sizeof(value);
}

static void
put64(
	uint64_t value)
{
	memcpy(wire + wire_bytes, &value, sizeof(value));
	wire_bytes += sizeof(value);
}

/* Points the cursors at the command just written and at an empty reply. */
static void
open_command(void)
{
	memset(&reader, 0, sizeof(reader));
	reader.base = wire;
	reader.size = wire_bytes;
	memset(&writer, 0, sizeof(writer));
	writer.base = answer;
	writer.size = sizeof(answer);
	session.arena.used = 0;
}

static uint32_t
get32(
	size_t offset)
{
	uint32_t value;

	memcpy(&value, answer + offset, sizeof(value));
	return value;
}

static uint64_t
get64(
	size_t offset)
{
	uint64_t value;

	memcpy(&value, answer + offset, sizeof(value));
	return value;
}

/* Sends vkAllocateMemory; a nonzero import_resource imports that render resource. */
static int
allocate(
	uint64_t identity,
	uint64_t bytes,
	uint32_t type,
	int import_resource)
{
	int handled;
	int error;

	begin();
	put64(DEVICE_ID);
	put64(1);
	put32(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
	if (import_resource != 0) {
		put64(1);
		put32(1000384002U);
		put64(0);
		put32((uint32_t)import_resource);
	} else {
		put64(0);
	}
	put64(bytes);
	put32(type);
	put64(0);
	put64(1);
	put64(identity);
	open_command();
	handled = 0;
	error = bcm2711_vulkan_memory_dispatch(&session, GPU_OP_ALLOCATE_MEMORY, 1, &reader, &writer, &handled);
	CHECK(handled == 1);
	return error;
}

static struct bcm2711_vulkan_memory *
memory_of(
	uint64_t identity)
{
	struct bcm2711_vulkan_object *object;

	object = bcm2711_vulkan_object_find(&session, I915_VK_OBJ_MEMORY, identity);
	CHECK(object != NULL);
	return object->payload;
}

static struct bcm2711_vulkan_resource *
resource_publish(
	enum i915_vk_object_kind kind,
	uint64_t identity)
{
	struct bcm2711_vulkan_resource *resource;
	struct bcm2711_vulkan_object *object;
	int error;

	resource = calloc(1, sizeof(*resource));
	CHECK(resource != NULL);
	resource->device = bcm2711_vulkan_object_find(&session, I915_VK_OBJ_DEVICE, DEVICE_ID);
	resource->bytes = PICTURE_BYTES;
	resource->required_bytes = PICTURE_BYTES;
	resource->alignment = 4096;
	resource->width = SIDE;
	resource->height = SIDE;
	error = bcm2711_vulkan_object_publish(&session, kind, identity, resource, NULL, &object);
	CHECK(error == 0);
	return resource;
}

static struct bcm2711_vulkan_resource *
image_create(
	uint64_t identity,
	VkFormat format,
	VkImageUsageFlags usage)
{
	struct bcm2711_vulkan_resource *image;

	image = resource_publish(I915_VK_OBJ_IMAGE, identity);
	image->format = format;
	image->usage = usage;
	return image;
}

static struct bcm2711_vulkan_resource *
buffer_create(
	uint64_t identity)
{
	struct bcm2711_vulkan_resource *buffer;

	buffer = resource_publish(I915_VK_OBJ_BUFFER, identity);
	buffer->usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	return buffer;
}

/* Sends the memory requirements query and returns its type bits. */
static uint32_t
type_bits(
	enum i915_vk_object_kind kind,
	uint64_t identity)
{
	int error;

	begin();
	put64(DEVICE_ID);
	put64(identity);
	put64(1);
	open_command();
	error = memory_requirements(&session, kind, &reader, &writer);
	CHECK(error == 0);
	CHECK(writer.error == 0);
	CHECK(get64(0) == 1);
	CHECK(get64(8) == PICTURE_BYTES);
	return get32(24);
}

/* Exports the allocation's first or repeated BLOB, with the placement's flags when nonzero. */
static int
blob(
	uint64_t identity,
	uint64_t bytes,
	uint32_t placement_flags,
	struct bcm2711_buffer **buffer)
{
	struct gpu_blob_create request;
	struct gpu_placement placement;
	struct gpu_placement *asked;

	memset(&request, 0, sizeof(request));
	request.blob_id = identity;
	request.bytes = bytes;
	request.flags = GPU_BLOB_MAPPABLE;
	memset(&placement, 0, sizeof(placement));
	asked = NULL;
	if (placement_flags != 0) {
		placement.flags = placement_flags;
		asked = &placement;
	}
	return bcm2711_vulkan_memory_blob(&session, &request, asked, buffer);
}

/* Sends vkBindBufferMemory or vkBindImageMemory at offset zero and reports its VkResult. */
static int
bind(
	enum i915_vk_object_kind kind,
	uint64_t identity,
	uint64_t memory,
	uint32_t *status)
{
	int error;

	begin();
	put64(DEVICE_ID);
	put64(identity);
	put64(memory);
	put64(0);
	open_command();
	error = bind_memory(&session, kind, &reader, &writer);
	if (error == 0)
		*status = get32(0);
	return error;
}

/* The physical query: two types on the 7.1, one on the 4.2, the first always the same. */
static void
test_types(void)
{
	const uint32_t coherent = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	const uint32_t cached = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
	static const unsigned versions[2] = { 7U, 2U };
	unsigned pass;
	int handled;
	int error;

	for (pass = 0; pass < 2U; pass++) {
		start(versions[pass]);
		begin();
		put64(PHYSICAL_ID);
		put64(1);
		put64(VK_MAX_MEMORY_TYPES);
		put64(VK_MAX_MEMORY_HEAPS);

		/* The rest of the client's placeholder record, which the driver only counts as present. */
		put64(0);
		open_command();
		handled = 0;
		error = bcm2711_vulkan_query_dispatch(&session, GPU_OP_GET_PHYSICAL_DEVICE_MEMORY_PROPERTIES, 1, &reader, &writer, &handled);
		CHECK(error == 0);
		CHECK(handled == 1);
		CHECK(writer.error == 0);
		CHECK(get64(0) == 1);

		/* memoryTypeCount, the array's length, then each type's flags and heap. */
		CHECK(get32(8) == (versions[pass] == 7U ? 2U : 1U));
		CHECK(get64(12) == VK_MAX_MEMORY_TYPES);
		CHECK(get32(20) == coherent);
		CHECK(get32(24) == 0);
		if (versions[pass] == 7U) {
			CHECK(get32(28) == cached);
			CHECK(get32(32) == 0);
		}
	}
}

/* Which resources may use the cached type. */
static void
test_requirements(void)
{
	const VkImageUsageFlags sampled = VK_IMAGE_USAGE_SAMPLED_BIT;
	const VkImageUsageFlags source = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	static const unsigned versions[2] = { 7U, 2U };
	unsigned pass;
	uint32_t picture;

	for (pass = 0; pass < 2U; pass++) {
		start(versions[pass]);
		picture = versions[pass] == 7U ? 3U : 1U;
		image_create(10, (VkFormat)BCM2711_VIDEO_FORMAT_NV12, sampled);
		image_create(11, (VkFormat)BCM2711_VIDEO_FORMAT_NV12, source);
		image_create(12, (VkFormat)BCM2711_VIDEO_FORMAT_NV12, sampled | source);
		image_create(13, (VkFormat)BCM2711_VIDEO_FORMAT_NV12, sampled | BCM2711_VIDEO_USAGE_DECODE_DST);
		image_create(14, (VkFormat)BCM2711_VIDEO_FORMAT_NV12, BCM2711_VIDEO_USAGE_DECODE_DPB);
		image_create(15, VK_FORMAT_R8G8B8A8_UNORM, sampled);
		buffer_create(16);
		CHECK(type_bits(I915_VK_OBJ_IMAGE, 10) == picture);
		CHECK(type_bits(I915_VK_OBJ_IMAGE, 11) == picture);
		CHECK(type_bits(I915_VK_OBJ_IMAGE, 12) == picture);
		CHECK(type_bits(I915_VK_OBJ_IMAGE, 13) == 1U);
		CHECK(type_bits(I915_VK_OBJ_IMAGE, 14) == 1U);
		CHECK(type_bits(I915_VK_OBJ_IMAGE, 15) == 1U);
		CHECK(type_bits(I915_VK_OBJ_BUFFER, 16) == 1U);
	}
}

/* Which types an allocation may name. */
static void
test_allocate(void)
{
	start(7U);
	CHECK(allocate(100, PICTURE_BYTES, 0, 0) == 0);
	CHECK(allocate(101, PICTURE_BYTES, 1, 0) == 0);
	CHECK(memory_of(100)->memory_type == 0);
	CHECK(memory_of(101)->memory_type == 1);
	CHECK(allocate(102, PICTURE_BYTES, 2, 0) == EINVAL);

	start(2U);
	CHECK(allocate(100, PICTURE_BYTES, 0, 0) == 0);
	CHECK(allocate(101, PICTURE_BYTES, 1, 0) == EINVAL);
}

/* The first export of each type, and what is cleaned. */
static void
test_blob(void)
{
	struct bcm2711_buffer *buffer;
	struct bcm2711_buffer *again;
	unsigned index;

	/* The coherent run is non-cacheable and nothing is cleaned for it. */
	start(7U);
	CHECK(allocate(100, PICTURE_BYTES, 0, 0) == 0);
	CHECK(blob(100, PICTURE_BYTES, GPU_PLACEMENT_CONTIGUOUS | GPU_PLACEMENT_COHERENT, &buffer) == 0);
	CHECK(buffer->uncached);
	CHECK(cleans == 0);

	/* A cached run is zeroed, then the whole run is cleaned before anyone sees it. */
	CHECK(allocate(101, PICTURE_BYTES, 1, 0) == 0);
	CHECK(blob(101, PICTURE_BYTES, GPU_PLACEMENT_CONTIGUOUS | GPU_PLACEMENT_COHERENT, &buffer) == ENOTSUP);
	CHECK(memory_of(101)->view == NULL);
	CHECK(blob(101, PICTURE_BYTES, GPU_PLACEMENT_CONTIGUOUS, &buffer) == 0);
	CHECK(!buffer->uncached);
	CHECK(cleans == 1);
	CHECK(cleaned_address == buffer->address);
	CHECK(cleaned_bytes == PICTURE_BYTES);
	for (index = 0; index < PICTURE_BYTES; index++)
		CHECK(((const unsigned char *)buffer->address)[index] == 0);

	/* A repeated export is the same run, not cleaned again. */
	CHECK(blob(101, PICTURE_BYTES, 0, &again) == 0);
	CHECK(again == buffer);
	CHECK(cleans == 1);
	CHECK(blob(101, PICTURE_BYTES, GPU_PLACEMENT_COHERENT, &again) == ENOTSUP);
}

/* An import must name the type that matches the run's CPU mapping. */
static void
test_import(void)
{
	struct bcm2711_render_resource coherent_resource;
	struct bcm2711_render_resource cached_resource;
	struct bcm2711_buffer *coherent;
	struct bcm2711_buffer *cached;
	struct bcm2711_v3d_view *coherent_view;
	struct bcm2711_v3d_view *cached_view;

	start(7U);
	CHECK(bcm2711_buffer_create_uncached(PICTURE_BYTES, 0x3fffffffU, 4096, &coherent) == 0);
	CHECK(bcm2711_buffer_create(PICTURE_BYTES, 0x3fffffffU, 4096, &cached) == 0);
	CHECK(bcm2711_v3d_memory_map(&controller.space, coherent, &coherent_view) == 0);
	CHECK(bcm2711_v3d_memory_map(&controller.space, cached, &cached_view) == 0);
	memset(&coherent_resource, 0, sizeof(coherent_resource));
	memset(&cached_resource, 0, sizeof(cached_resource));
	coherent_resource.identifier = 5;
	coherent_resource.blob = true;
	coherent_resource.view = coherent_view;
	cached_resource.identifier = 6;
	cached_resource.blob = true;
	cached_resource.view = cached_view;
	coherent_resource.next = &cached_resource;
	render.resources = &coherent_resource;

	/* A type that is not the run's refuses the handle; no allocation is made. */
	CHECK(allocate(100, PICTURE_BYTES, 1, 5) == 0);
	CHECK(get32(0) == (uint32_t)VK_ERROR_INVALID_EXTERNAL_HANDLE);
	CHECK(bcm2711_vulkan_object_find(&session, I915_VK_OBJ_MEMORY, 100) == NULL);
	CHECK(allocate(101, PICTURE_BYTES, 0, 6) == 0);
	CHECK(get32(0) == (uint32_t)VK_ERROR_INVALID_EXTERNAL_HANDLE);
	CHECK(bcm2711_vulkan_object_find(&session, I915_VK_OBJ_MEMORY, 101) == NULL);
	CHECK(allocate(102, PICTURE_BYTES, 0, 5) == 0);
	CHECK(cleans == 0);

	/* An import of a cached run cleans it, whatever filled it. */
	CHECK(allocate(103, PICTURE_BYTES, 1, 6) == 0);
	CHECK(cleans == 1);
	CHECK(cleaned_address == cached->address);
	CHECK(cleaned_bytes == PICTURE_BYTES);
}

/* Only the picture the GPU samples binds to a cached allocation, and only it reaches a cached run. */
static void
test_bind(void)
{
	struct bcm2711_vulkan_resource *picture;
	struct bcm2711_vulkan_resource *decode;
	struct bcm2711_vulkan_resource *plain;
	struct bcm2711_vulkan_resource *colour;
	struct bcm2711_buffer *buffer;
	struct bcm2711_v3d_view *view;
	uint32_t address;
	uint32_t status;
	void *cpu;

	start(7U);
	CHECK(allocate(100, PICTURE_BYTES, 0, 0) == 0);
	CHECK(allocate(101, PICTURE_BYTES, 1, 0) == 0);
	CHECK(blob(100, PICTURE_BYTES, 0, &buffer) == 0);
	CHECK(blob(101, PICTURE_BYTES, 0, &buffer) == 0);
	picture = image_create(10, (VkFormat)BCM2711_VIDEO_FORMAT_NV12, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
	decode = image_create(11, (VkFormat)BCM2711_VIDEO_FORMAT_NV12, VK_IMAGE_USAGE_SAMPLED_BIT | BCM2711_VIDEO_USAGE_DECODE_DST);
	colour = image_create(12, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT);
	plain = buffer_create(13);

	CHECK(bind(I915_VK_OBJ_IMAGE, 11, 101, &status) == 0);
	CHECK(status == (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY);
	CHECK(decode->memory == NULL);
	CHECK(bind(I915_VK_OBJ_IMAGE, 12, 101, &status) == 0);
	CHECK(status == (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY);
	CHECK(colour->memory == NULL);
	CHECK(bind(I915_VK_OBJ_BUFFER, 13, 101, &status) == 0);
	CHECK(status == (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY);
	CHECK(plain->memory == NULL);
	CHECK(bind(I915_VK_OBJ_IMAGE, 10, 101, &status) == 0);
	CHECK(status == VK_SUCCESS);
	CHECK(picture->memory != NULL);
	CHECK(bcm2711_vulkan_resource_backing(picture, 0, PICTURE_BYTES, &view, &address, &cpu) == 0);
	CHECK(!view->buffer->uncached);

	/* The coherent allocation takes any of them. */
	CHECK(bind(I915_VK_OBJ_IMAGE, 11, 100, &status) == 0);
	CHECK(status == VK_SUCCESS);
	CHECK(bcm2711_vulkan_resource_backing(decode, 0, PICTURE_BYTES, &view, &address, &cpu) == 0);
	CHECK(view->buffer->uncached);

	/* Were a cached run reached by another resource, the backing would refuse it. */
	colour->memory = bcm2711_vulkan_object_find(&session, I915_VK_OBJ_MEMORY, 101);
	CHECK(bcm2711_vulkan_resource_backing(colour, 0, PICTURE_BYTES, &view, &address, &cpu) == EIO);
}

/* Sends vkBindVideoSessionMemoryKHR of one binding and reports its VkResult. */
static uint32_t
video_bind(
	uint32_t index,
	uint64_t memory)
{
	begin();
	put64(DEVICE_ID);
	put64(50);
	put32(0);
	put64(1);
	put32(1000023004U);
	put64(0);
	put32(index);
	put64(memory);
	put64(0);
	put64(PICTURE_BYTES);
	open_command();
	CHECK(cached_hevc_session_bind(&session, &reader, &writer) == 0);
	CHECK(writer.error == 0);
	return get32(0);
}

/* The video block writes the pictures: only a coherent run may hold them. */
static void
test_video(void)
{
	struct bcm2711_vulkan_object *object;
	struct bcm2711_vulkan_object *entry;
	struct bcm2711_buffer *buffer;
	void *video;
	uint64_t physical;
	uint32_t native;

	start(7U);
	video = cached_hevc_video_create(PICTURE_BYTES);
	CHECK(video != NULL);
	CHECK(bcm2711_vulkan_object_publish(&session, I915_VK_OBJ_VIDEO_SESSION, 50, video, NULL, &object) == 0);
	CHECK(allocate(100, PICTURE_BYTES, 0, 0) == 0);
	CHECK(allocate(101, PICTURE_BYTES, 1, 0) == 0);
	CHECK(blob(100, PICTURE_BYTES, 0, &buffer) == 0);
	CHECK(blob(101, PICTURE_BYTES, 0, &buffer) == 0);

	CHECK(video_bind(0, 101) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
	CHECK(cached_hevc_video_memory(video, 0) == NULL);
	CHECK(video_bind(0, 100) == VK_SUCCESS);
	entry = bcm2711_vulkan_object_find(&session, I915_VK_OBJ_MEMORY, 100);
	CHECK(cached_hevc_video_memory(video, 0) == entry);
	CHECK(cached_hevc_picture_address(video, 0, &physical, &native) == 0);
	CHECK(native == memory_of(100)->view->address);

	/* Were a cached run bound anyway, no address is handed out. */
	cached_hevc_video_force(video, 1, bcm2711_vulkan_object_find(&session, I915_VK_OBJ_MEMORY, 101));
	CHECK(cached_hevc_picture_address(video, 1, &physical, &native) == EIO);
}

/* An export describes the run's own type, or is refused. */
static void
test_export(void)
{
	struct bcm2711_render_resource resource;
	struct gpu_image_descriptor image;
	struct bcm2711_buffer *buffer;
	struct bcm2711_v3d_view *view;
	void *shared;
	unsigned pass;
	uint32_t type;

	start(7U);
	for (pass = 0; pass < 2U; pass++) {
		if (pass == 0U)
			CHECK(bcm2711_buffer_create_uncached(PICTURE_BYTES, 0x3fffffffU, 4096, &buffer) == 0);
		else
			CHECK(bcm2711_buffer_create(PICTURE_BYTES, 0x3fffffffU, 4096, &buffer) == 0);
		CHECK(bcm2711_v3d_memory_map(&controller.space, buffer, &view) == 0);
		memset(&resource, 0, sizeof(resource));
		resource.owner = &render;
		resource.blob = true;
		resource.shareable = true;
		resource.view = view;
		memset(&image, 0, sizeof(image));
		image.width = SIDE;
		image.height = SIDE;
		image.format = GPU_PIXEL_NV12;
		image.stride = SIDE;
		image.allocation_bytes = PICTURE_BYTES;
		image.tiling = GPU_IMAGE_LINEAR;
		image.layout_parameter = (SIDE * SIDE) >> GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
		type = pass;
		image.memory_type = 1U - type;
		CHECK(cached_render_export(&controller, &render, &resource, &image, &shared) == EINVAL);
		CHECK(shared == NULL);
		image.memory_type = type;
		CHECK(cached_render_export(&controller, &render, &resource, &image, &shared) == 0);
		CHECK(shared != NULL);
		bcm2711_shared_release(shared);

		/* An allocation-only export describes no type. */
		CHECK(cached_render_export(&controller, &render, &resource, NULL, &shared) == 0);
		bcm2711_shared_release(shared);
	}
}
