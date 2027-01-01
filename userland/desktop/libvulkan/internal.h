/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shares Vulkan ownership and transport contracts between library modules.
 */

#ifndef VULKAN_INTERNAL_H
#define VULKAN_INTERNAL_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>

/*
 * The internal names of the public commands whose results lost.c keeps to
 * the specification's lists after a lost device; before the Vulkan header,
 * so its declarations take them too.
 */
#include "lost-names.h"

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_wayland.h>
#include "include/libc/vulkan/vulkan_zedbsd.h"
#include <uapi/gpu.h>
#include <uapi/gpu-op.h>
#include "version.h"

/*
 * The highest Vulkan version the library implements: the instance's
 * version, and the most a device names (version.c decides each device's
 * version from its renderer's answers).
 */
#define VULKAN_LIBRARY_VERSION		VK_MAKE_VERSION(1, 2, 0)

#if ATOMIC_LLONG_LOCK_FREE != 2
/*
 * Where an 8-byte atomic is not lock-free (i386), the C library's runtime
 * serializes the library's 8-byte counters, serials and timelines under a
 * lock.  Clang notes that such an operation is slower than a lock-free one,
 * which that target accepts.  The counters stay within this process.
 */
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/* The pinned renderer reserves ring zero and owns at most sixty-three device timelines. */
#define VULKAN_QUEUE_TIMELINE_COUNT 64U

/*
 * The queue flags a family has only on a renderer with video coding.  The
 * encode flag (0x40) is a beta enumerant in the pinned 1.3.269 header, so it
 * is written by value.
 */
#define VULKAN_VIDEO_QUEUE_FLAGS ((uint32_t)VK_QUEUE_VIDEO_DECODE_BIT_KHR | 0x40U)

/*
 * The format features that name video decode and encode pictures.  The two
 * encode features (0x08000000, 0x10000000) are beta enumerants in the
 * pinned 1.3.269 header, so they are written by value.
 */
#define VULKAN_VIDEO_FORMAT_FEATURES ((uint32_t)VK_FORMAT_FEATURE_VIDEO_DECODE_OUTPUT_BIT_KHR | \
	(uint32_t)VK_FORMAT_FEATURE_VIDEO_DECODE_DPB_BIT_KHR | \
	0x08000000U | \
	0x10000000U)

struct vulkan_context;
struct vulkan_transport_storage;
struct vulkan_instance_context;
struct vulkan_object;
struct vulkan_memory;
struct gpu_placement;
struct vulkan_image;
struct vulkan_command_pool;
struct vulkan_writer;
struct vulkan_queue_fence;
struct vulkan_reader;

/* Internal kinds are independent of later-core VkObjectType declarations. */
enum vulkan_object_kind {
	VULKAN_OBJECT_INSTANCE,
	VULKAN_OBJECT_PHYSICAL_DEVICE,
	VULKAN_OBJECT_DEVICE,
	VULKAN_OBJECT_QUEUE,
	VULKAN_OBJECT_SEMAPHORE,
	VULKAN_OBJECT_COMMAND_BUFFER,
	VULKAN_OBJECT_FENCE,
	VULKAN_OBJECT_DEVICE_MEMORY,
	VULKAN_OBJECT_BUFFER,
	VULKAN_OBJECT_IMAGE,
	VULKAN_OBJECT_EVENT,
	VULKAN_OBJECT_QUERY_POOL,
	VULKAN_OBJECT_BUFFER_VIEW,
	VULKAN_OBJECT_IMAGE_VIEW,
	VULKAN_OBJECT_SHADER_MODULE,
	VULKAN_OBJECT_PIPELINE_CACHE,
	VULKAN_OBJECT_PIPELINE_LAYOUT,
	VULKAN_OBJECT_RENDER_PASS,
	VULKAN_OBJECT_PIPELINE,
	VULKAN_OBJECT_DESCRIPTOR_SET_LAYOUT,
	VULKAN_OBJECT_SAMPLER,
	VULKAN_OBJECT_DESCRIPTOR_POOL,
	VULKAN_OBJECT_DESCRIPTOR_SET,
	VULKAN_OBJECT_FRAMEBUFFER,
	VULKAN_OBJECT_COMMAND_POOL,
	VULKAN_OBJECT_SURFACE,
	VULKAN_OBJECT_SWAPCHAIN,
	VULKAN_OBJECT_DISPLAY,
	VULKAN_OBJECT_DISPLAY_MODE,
	VULKAN_OBJECT_VIDEO_SESSION,
	VULKAN_OBJECT_VIDEO_SESSION_PARAMETERS,
	VULKAN_OBJECT_DESCRIPTOR_UPDATE_TEMPLATE
};

/* Retains the application callbacks used for one ownership lifetime. */
struct vulkan_allocator {
	VkAllocationCallbacks callbacks;
	VkBool32 has_callbacks;
};

/* Local and remote identities have distinct lifetimes. */
struct vulkan_object {
	enum vulkan_object_kind kind;
	struct vulkan_object *parent;
	struct vulkan_context *context;
	uint64_t wire_id;
	struct vulkan_allocator allocator;
	VkSystemAllocationScope scope;
	struct vulkan_object *first_child;
	struct vulkan_object *next_sibling;
	VkBool32 published;
	void (*release_storage)(struct vulkan_object *object);
};

/* One local instance can contain a remote instance for each compatible GPU. */
struct VkInstance_T {
	struct vulkan_object object;
	uint32_t api_version;
	uint64_t enabled_extensions;
	struct vulkan_instance_context *contexts;
	struct VkPhysicalDevice_T **physical_devices;
	uint32_t physical_device_count;
	pthread_mutex_t mutex;
};

/* The number of VkBool32 fields of VkPhysicalDeviceVulkan12Features. */
#define VULKAN_CORE12_FEATURE_COUNT	47U

/*
 * The feature records a device creation tells its renderer of, made by
 * core11.c: vulkan_core12_device_chain from what the caller chained.  It
 * lives on the creating call's stack until the creation is encoded.
 */
struct vulkan_device_chain {
	VkPhysicalDeviceMultiviewFeatures multiview;
	VkPhysicalDevice16BitStorageFeatures storage;
	VkPhysicalDeviceVariablePointersFeatures pointers;
	VkPhysicalDeviceShaderDrawParametersFeatures parameters;
	VkPhysicalDeviceVulkan12Features core12;
};

/* Caches one renderer physical device owned by its public instance. */
struct VkPhysicalDevice_T {
	struct vulkan_object object;
	struct VkInstance_T *instance;
	struct vulkan_instance_context *instance_context;
	VkPhysicalDeviceProperties properties;
	VkPhysicalDeviceFeatures features;
	VkPhysicalDeviceMemoryProperties memory;
	VkQueueFamilyProperties *queue_families;
	uint32_t queue_family_count;
	uint64_t supported_extensions;
	/*
	 * What the renderer reports of the Vulkan 1.1 core (reported VK_FALSE
	 * when it was not asked or did not answer), and the version the device
	 * names from it, which properties.apiVersion holds.
	 */
	struct vulkan_core11_facts core11;
	/*
	 * What the renderer reports of the Vulkan 1.2 core (reported VK_FALSE
	 * when it was not asked or did not answer).
	 */
	struct vulkan_core12_facts core12;
	/*
	 * The video codec operations of each queue family, by family index.
	 * They are asked of the renderer once, and only when its native word
	 * promises video decode; otherwise every entry stays zero.
	 */
	VkVideoCodecOperationFlagsKHR queue_video_operations[VULKAN_QUEUE_TIMELINE_COUNT];
	/*
	 * What the renderer reports of kernels built for its instruction set,
	 * asked once and only when its native word promises them; otherwise
	 * every word stays zero and the extension is not named.
	 */
	struct gpu_native_properties native_properties;
};

/* Owns logical-device children and briefly serializes host sync state. */
struct VkDevice_T {
	struct vulkan_object object;
	struct VkPhysicalDevice_T *physical;
	VkPhysicalDeviceFeatures enabled_features;
	uint64_t enabled_extensions;
	struct VkQueue_T **queues;
	uint32_t queue_count;
	pthread_mutex_t mutex;
	VkResult error;
	/*
	 * Advances (atomically) whenever an accepted submission may have written
	 * swapchain images this library could not name, so a presentation that
	 * compares it with the value it saw at its last copy copies again.
	 */
	_Alignas(8) uint64_t content_epoch;
};

/* Retains one requested queue and serializes internal submission users. */
struct VkQueue_T {
	struct vulkan_object object;
	struct VkDevice_T *device;
	uint32_t family;
	uint32_t index;
	uint32_t timeline_index;
	struct vulkan_queue_fence *private_fences;
	pthread_mutex_t mutex;
	/* The places of the queue's fence-less submissions handed to the recording thread, made at the first (sender.c). */
	struct vulkan_handoff_ring *handoffs;
};

struct vulkan_sync;
struct vulkan_notification;

/*
 * A queue submission sent as one supervised job (GPU_JOB_SUBMIT): the
 * payload's descriptor and generation and the queue's timeline (in), the
 * job's sequence, outcome and the stream's error the kernel reported (out,
 * outcome 0 when the call failed before native work).  notification is
 * the ledger entry made for it, and sync the fence it completes.
 */
struct vulkan_queue_job {
	int fd;
	uint64_t generation;
	uint32_t timeline;
	uint64_t sequence;
	uint32_t outcome;
	int error;
	struct vulkan_notification *notification;
	struct vulkan_sync *sync;
};

/*
 * Keeps one encoded command independent of other recording threads; a
 * queue submission's transaction goes as job when it is set.
 *
 * refusable says the command creates objects, so that the executor
 * turning it down with an errno instead of a reply (a feature it lacks,
 * memory it has no room in, a shape it does not take) fails the command
 * alone: such a refusal leaves nothing behind and the session goes on
 * (context.c: vulkan_command_refused names the result).  A queue
 * submission is refusable when its transaction carries a recording whose
 * End waited for it: the executor turns down a submission naming a
 * command buffer whose End failed, before any of its work reaches the
 * GPU.  A descriptor update is refusable too: it changes only the sets it
 * names, and its call has no result, so the refusal is logged and the
 * session goes on.  Every other command's refusal still loses the session.
 */
struct vulkan_writer {
	struct vulkan_allocator allocator;
	VkSystemAllocationScope scope;
	uint32_t opcode;
	uint32_t external_memory_type;
	uint8_t *data;
	size_t bytes;
	size_t capacity;
	VkResult error;
	VkBool32 refusable;
	struct vulkan_queue_job *job;
	/*
	 * The renderer reads the Vulkan 1.1 structures chained to a device or
	 * render pass creation (its context's core11_queries; core11.c).
	 */
	VkBool32 core11_chains;
};

/*
 * One piece of work waiting for the recording thread (sender.c): a long
 * recording's batch or a fence-less submission handed off.  The thread
 * takes the pieces in the order they were queued, runs send without its
 * lock, then sent with it; waiting is set while the piece is queued or
 * being sent, and, like next, belongs to the thread's lock.
 */
struct vulkan_sender_item {
	struct vulkan_sender_item *next;
	VkResult (*send)(struct vulkan_sender_item *item);
	void (*sent)(struct vulkan_sender_item *item, VkResult status);
	VkBool32 waiting;
};

/*
 * A batch of a long recording waiting for the recording thread: the
 * command buffer, its bytes (the storage stays the batch's place's) and
 * the replies its head asks for.
 */
#define VULKAN_RECORDING_BATCHES 2U
struct vulkan_recording_batch {
	struct vulkan_sender_item item;
	struct VkCommandBuffer_T *command;
	struct vulkan_writer part;
	uint32_t expected[2];
	uint32_t count;
};

/*
 * The fence-less submissions one queue may have handed to the recording
 * thread and not yet seen sent, and the command buffers one of them may
 * name: a submission naming more goes the synchronous way.  Each named
 * command buffer asks for at most three replies (a reset, a Begin and an
 * End), the submission for one more.
 */
#define VULKAN_HANDOFF_SLOTS 64U
#define VULKAN_HANDOFF_COMMANDS 16U
#define VULKAN_HANDOFF_REPLIES (VULKAN_HANDOFF_COMMANDS * 3U + 1U)

struct vulkan_handoff_ring;

/*
 * A fence-less submission handed to the recording thread: its whole
 * transaction (the recordings written ahead of it, then QUEUE_SUBMIT) and
 * the opcode of each reply it asks for, in order.  The transaction's
 * storage is kept for the place's next submission.
 */
struct vulkan_handoff {
	struct vulkan_sender_item item;
	struct vulkan_handoff_ring *ring;
	struct vulkan_context *context;
	struct vulkan_writer transaction;
	uint32_t replies;
	uint32_t expected[VULKAN_HANDOFF_REPLIES];
};

/*
 * A queue's places for handed-off submissions, used in turn.  next is the
 * queue's (its mutex); busy (the places queued or being sent) and
 * room_waiting (a submitter sleeps on room until half of them are free
 * again) belong to the recording thread's lock.
 */
struct vulkan_handoff_ring {
	struct vulkan_handoff slots[VULKAN_HANDOFF_SLOTS];
	uint32_t next;
	uint32_t busy;
	VkBool32 room_waiting;
	pthread_cond_t room;
};

/* The swapchain images one command buffer may name as written before it counts them unknown. */
#define VULKAN_CONTENT_IMAGES 8U

/* Tracks a command buffer whose storage is owned by its allocating pool. */
/*
 * A framebuffer a recording made for a render pass begun with an imageless
 * framebuffer (resources.c: vulkan_framebuffer_for_begin); the recording
 * owns it until it is discarded.
 */
struct vulkan_command_framebuffer {
	struct vulkan_command_framebuffer *next;
	VkFramebuffer framebuffer;
};

/* What a recording does with an event of a native driver, which the library keeps (core12.c). */
enum vulkan_event_action {
	VULKAN_EVENT_SET,
	VULKAN_EVENT_RESET,
	VULKAN_EVENT_WAIT
};

/* One action on an event (its VkEvent handle) a recording made, in recording order. */
struct vulkan_event_record {
	uint64_t event;
	enum vulkan_event_action action;
};

/* Tracks a command pool's implicit command-buffer lifetime and native queue family. */
struct vulkan_command_pool {
	struct vulkan_object object;
	struct VkDevice_T *device;
	VkCommandPoolCreateFlags flags;
	uint32_t family;
};

/*
 * What a dispatch of a native kernel is checked against while it is
 * recorded: taken from the program when the pipeline is made.  native is
 * VK_FALSE for every ordinary pipeline, and then the other words are zero.
 */
struct vulkan_native_facts {
	VkBool32 native;
	uint32_t flags;
	uint32_t shared_bytes;
	uint32_t push_bytes;
	uint32_t required_local_size[3];
};

/* A pipeline retains only the metadata needed to validate derivative base ownership and native dispatches. */
struct vulkan_pipeline {
	struct vulkan_object object;
	VkPipelineCreateFlags flags;
	VkPipelineBindPoint bind_point;
	VkBool32 created;
	struct vulkan_native_facts native;
};

struct VkCommandBuffer_T {
	struct vulkan_object object;
	struct vulkan_command_pool *pool;
	VkCommandBufferLevel level;
	/* The framebuffers the recording made for imageless framebuffers, freed when it is discarded. */
	struct vulkan_command_framebuffer *framebuffers;
	struct vulkan_writer recording;
	/* Where the record being encoded straight into recording begins. */
	size_t record_start;
	/*
	 * The recording's head: a Reset left for the next Begin
	 * (reset_pending, with reset_flags) and the Begin, encoded at the
	 * recording's start (head_bytes) and sent with its first bytes; their
	 * replies (head_opcodes, head_replies of them) are read there.
	 */
	VkBool32 reset_pending;
	uint32_t reset_flags;
	size_t head_bytes;
	uint32_t head_opcodes[2];
	uint32_t head_replies;
	/*
	 * A primary command buffer's End, kept with its recording for the
	 * submission that names it (end_pending): the recording travels in
	 * that submission's transaction, ahead of the submit.  end_serial is
	 * the submission attempt that last wrote it, so a command buffer named
	 * twice travels once.
	 */
	VkBool32 end_pending;
	uint64_t end_serial;
	uint32_t state;
	VkResult error;
	/*
	 * The swapchain images the recording writes with a transfer command,
	 * without repeats, and whether it wrote more (or executed a secondary
	 * that did) than the table holds.  Begin and reset empty it; only an
	 * accepted submission reads it, while valid usage keeps every named
	 * image alive.
	 */
	struct vulkan_image *content_images[VULKAN_CONTENT_IMAGES];
	uint32_t content_count;
	VkBool32 content_unknown;
	/*
	 * A long recording's batches sent by the recording thread
	 * (commands.c): two places a batch's bytes wait in while the thread
	 * sends them, the place the next batch takes, how many batches are
	 * still to be sent, and the first failure they met, which the next
	 * Begin, End or reset makes the command buffer's.  The places' storage
	 * is kept for the next batches.  sent_pending and sent_error, and a
	 * place while it waits, belong to the recording thread's lock.
	 */
	struct vulkan_recording_batch batches[VULKAN_RECORDING_BATCHES];
	uint32_t batch_next;
	uint32_t sent_pending;
	VkResult sent_error;
	/*
	 * A native driver's secondary command buffer is the library's alone
	 * (local): the renderer never sees it, its records stay in recording,
	 * each from one of record_starts (record_count of them), and
	 * vkCmdExecuteCommands copies them into the primary's recording.
	 */
	VkBool32 local;
	size_t *record_starts;
	uint32_t record_count;
	uint32_t record_capacity;
	/*
	 * The actions on a native driver's events the recording made, in
	 * order (event_count of them), which its submission reads; those of
	 * the secondaries it executed included.
	 */
	struct vulkan_event_record *events;
	uint32_t event_count;
	uint32_t event_capacity;
	/*
	 * The render pass begun last, for vkCmdNextSubpass of a native
	 * driver's render pass the library split (resources.c): the render
	 * pass, the renderer's framebuffer it was begun with, the render
	 * area, the clear values (pass_clear_count of them, in storage of
	 * pass_clear_capacity) and the subpass it is in.
	 */
	VkRenderPass pass_begun;
	VkFramebuffer pass_framebuffer;
	VkRect2D pass_area;
	VkClearValue *pass_clears;
	uint32_t pass_clear_count;
	uint32_t pass_clear_capacity;
	uint32_t pass_subpass;
	/* True while vkCmdNextSubpass begins the next subpass's render pass. */
	VkBool32 pass_moving;
	/*
	 * The facts of the compute pipeline bound last, kept only when the
	 * device enables VK_ZEDBSD_native_compute: a copy, so a destroyed
	 * pipeline leaves nothing dangling.
	 */
	struct vulkan_native_facts native_bound;
};

/* Keeps one allocation alive independently of its active mapped view. */
struct vulkan_memory {
	struct vulkan_object object;
	VkDeviceSize bytes;
	uint32_t type_index;
	VkMemoryPropertyFlags properties;
	VkExternalMemoryHandleTypeFlags export_types;
	void *backing_private;
	void *mapped_base;
	VkDeviceSize mapped_offset;
	VkDeviceSize mapped_bytes;
	/*
	 * The image a dedicated import of an image capability was checked
	 * against (VK_KHR_dedicated_allocation), or 0.  Only that image may be
	 * bound to the memory, at offset 0, so the kernel's description the
	 * import compared stays the description of what is bound.
	 */
	uint64_t dedicated_image;
	/*
	 * Cached scanout descriptor for dedicated BLOB_FD-exportable allocations,
	 * queried once at vkAllocateMemory time for vkGetMemoryFdKHR(BLOB_FD).
	 * An NV12 picture's names no layout (tiling 0): the kernel answers the
	 * layout the renderer laid the bound picture out in.
	 */
	VkBool32 has_dedicated_desc;
	struct gpu_image_descriptor dedicated_desc;
	/*
	 * The description the kernel recorded at the last BLOB_FD export (with
	 * the layout it named and the device's identity), which
	 * vkGetMemoryImageDescriptorZEDBSD gives the exporter to hand on.
	 */
	VkBool32 has_exported_desc;
	struct gpu_image_descriptor exported_desc;
};

/* Retains ordinary image properties required by resource and WSI operations. */
struct vulkan_image {
	struct vulkan_object object;
	VkFormat format;
	VkImageType type;
	VkExtent3D extent;
	uint32_t mip_levels;
	uint32_t array_layers;
	VkSampleCountFlagBits samples;
	VkImageUsageFlags usage;
	VkImageTiling tiling;
	VkSharingMode sharing_mode;
	/*
	 * The layout the image was placed in (VkImageLayoutZEDBSD at its
	 * creation): a GPU_IMAGE_* tiling and its parameter; zero for none.
	 */
	uint32_t layout_tiling;
	uint32_t layout_parameter;
	VkBool32 swapchain_owned;
	/*
	 * The renderer's answers about this image, kept after the first query:
	 * its memory requirements, and the layout of its first color
	 * subresource (level 0, layer 0).  An image's answers never change, and
	 * an importer asks them twice (itself, then libvulkan's check of a
	 * dedicated import), which on a remote renderer is a round trip each.
	 */
	VkBool32 requirements_known;
	VkMemoryRequirements requirements;
	VkBool32 color_layout_known;
	VkSubresourceLayout color_layout;
	/*
	 * For a swapchain image, advances (atomically) with every accepted
	 * submission that writes it with a transfer command; a presentation
	 * whose last copy saw the same value may show that copy again.
	 */
	_Alignas(8) uint64_t content_serial;
};

/* Renderer external-storage declaration; never exposed as a guest fd ABI. */
#define VULKAN_EXTERNAL_MEMORY_BLOBFD 0x200U
#define VULKAN_EXTERNAL_MEMORY_OPAQUE 0x1U

/*
 * A memory type that is not coherent is offered to the application only where
 * this library can write the CPU's caches back to RAM for
 * vkFlushMappedMemoryRanges: arm64 zedBSD, which lets a program clean by
 * address.
 */
#if defined(__aarch64__) && defined(__ZEDBSD__)
#define VULKAN_NONCOHERENT_FLUSH 1
#endif

/* Private WSI creation chain following the pinned Vulkan declaration layout. */
struct vulkan_external_image_info {
	VkStructureType sType;
	const void *pNext;
	uint32_t handle_types;
};

/*
 * The layout a WSI image is placed in (a GPU_IMAGE_* tiling and its
 * parameter), chained after the external-image declaration: the renderer
 * places an optimal-tiling image so.  Sent only to a context whose device
 * names its own layouts (GPU_CAP_IMAGE_LAYOUTS); its type is the library's
 * own, the native executor's private record.
 */
#define VULKAN_STRUCTURE_TYPE_IMAGE_LAYOUT VK_STRUCTURE_TYPE_IMAGE_LAYOUT_ZEDBSD
struct vulkan_image_layout_info {
	VkStructureType sType;
	const void *pNext;
	uint32_t tiling;
	uint32_t parameter;
};

/* Private buffer storage declaration uses the renderer's external-memory ABI. */
struct vulkan_external_buffer_info {
	VkStructureType sType;
	const void *pNext;
	uint32_t handle_types;
};

struct gpu_image_descriptor;
struct gpu_allocation_descriptor;

VkResult vulkan_resource_blob_flags(struct vulkan_context *context, uint64_t bytes, uint64_t blob_id, uint32_t flags, uint64_t *handle, uint32_t *resource_id);
VkResult vulkan_memory_allocate(VkDevice device, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *allocator, VkBool32 shared, VkDeviceMemory *memory);
VkResult vulkan_memory_allocate_placed(VkDevice device, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *allocator, const struct gpu_placement *placement, VkDeviceMemory *memory);
VkResult vulkan_memory_image_fd(struct VkDevice_T *device, VkDeviceMemory memory, struct gpu_image_descriptor *image, int *fd);

/*
 * The fd of an exportable swapchain's image (wsi-image.c), which
 * vkGetMemoryFdKHR gives for a swapchain image.  It is weak because the
 * host tests of the memory family link no WSI; a null one exports nothing.
 */
extern VkResult vulkan_wsi_swapchain_image_fd(struct VkDevice_T *device, VkImage image, int *fd) __attribute__((weak));
VkResult vulkan_memory_allocation_fd(struct VkDevice_T *device, VkDeviceMemory memory, struct gpu_allocation_descriptor *allocation, int *fd);
VkResult vulkan_memory_import(struct VkDevice_T *device, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *allocator, uint32_t resource, uint64_t alias, VkDeviceMemory *memory);
void vulkan_encode_image_external(struct vulkan_writer *writer, const void *chain);
void vulkan_encode_buffer_external(struct vulkan_writer *writer, const void *chain);
VkResult vulkan_physical_identity(struct VkPhysicalDevice_T *physical, VkPhysicalDeviceIDProperties *identity);

/* Instance capabilities are enabled explicitly by VkInstanceCreateInfo. */
enum vulkan_instance_extension_bits {
	VULKAN_INSTANCE_SURFACE = 1,
	VULKAN_INSTANCE_DISPLAY = 2,
	VULKAN_INSTANCE_WAYLAND = 4,
	VULKAN_INSTANCE_PROPERTIES2 = 8,
	VULKAN_INSTANCE_EXTERNAL_MEMORY = 16,
	VULKAN_INSTANCE_EXTERNAL_FENCE = 32,
	VULKAN_INSTANCE_SURFACE_COUNTER = 64,
	VULKAN_INSTANCE_SURFACE_CAPABILITIES2 = 128,
	VULKAN_INSTANCE_SURFACE_MAINTENANCE1 = 256,
	VULKAN_INSTANCE_DISPLAY_PROPERTIES2 = 512,
	VULKAN_INSTANCE_DISPLAY_EDID = 1024
};

/* Device capabilities are enabled explicitly by VkDeviceCreateInfo. */
enum vulkan_device_extension_bits {
	VULKAN_DEVICE_SWAPCHAIN = 1,
	VULKAN_DEVICE_DISPLAY_SWAPCHAIN = 2,
	VULKAN_DEVICE_EXTERNAL_MEMORY = 4,
	VULKAN_DEVICE_EXTERNAL_MEMORY_FD = 8,
	VULKAN_DEVICE_EXTERNAL_FENCE = 16,
	VULKAN_DEVICE_EXTERNAL_FENCE_FD = 32,
	VULKAN_DEVICE_MEMORY_REQUIREMENTS2 = 64,
	VULKAN_DEVICE_DEDICATED_ALLOCATION = 128,
	VULKAN_DEVICE_SYNCHRONIZATION2 = 256,
	VULKAN_DEVICE_VIDEO_QUEUE = 512,
	VULKAN_DEVICE_VIDEO_DECODE_QUEUE = 1024,
	VULKAN_DEVICE_VIDEO_DECODE_H264 = 2048,
	VULKAN_DEVICE_DISPLAY_CONTROL = 4096,
	VULKAN_DEVICE_INCREMENTAL_PRESENT = 8192,
	VULKAN_DEVICE_VIDEO_DECODE_H265 = 16384,
	VULKAN_DEVICE_SWAPCHAIN_MAINTENANCE1 = 32768,
	VULKAN_DEVICE_VIDEO_ENCODE_QUEUE = 65536,
	VULKAN_DEVICE_VIDEO_ENCODE_H264 = 131072,
	VULKAN_DEVICE_NATIVE_COMPUTE = 262144,
	VULKAN_DEVICE_VIDEO_DECODE_VP9 = 524288
};

/* The device extensions vkEnumerateDeviceExtensionProperties can name at once: one for each bit above. */
#define VULKAN_DEVICE_EXTENSION_COUNT 20U

/*
 * Owns a completed reply after the transport transaction unlocks.
 * refused says the executor turned a refusable transaction down with an
 * errno in an ordinary way (context.c: vulkan_command_refused): the
 * commands before the refused one ran, and no reply is read.
 */
struct vulkan_reader {
	struct vulkan_allocator allocator;
	uint8_t *data;
	size_t bytes;
	size_t cursor;
	VkResult error;
	VkBool32 refused;
};

/* Retains one supervised job until terminal observation or context close. */
struct vulkan_notification {
	struct vulkan_notification *next;
	uint64_t sequence;
	unsigned waiters;
};

/*
 * One blocked operation owns independent error and image-transition wake storage.
 *
 * A fence wait's wake also names the fences it waits for (fences, borrowed
 * from the caller for the length of the wait): it is armed by the device's
 * and the context's errors and by a change of one of those fences, never by
 * an image transition or by another fence's submission.  An image wait has
 * no fences and names the swapchain it acquires from (swapchain, an opaque
 * identity): it is armed by errors, by a transition of that swapchain's
 * images, and by a window system's release of an image, which names no
 * swapchain.
 */
struct vulkan_wake {
	struct vulkan_wake *next;
	struct VkDevice_T *device;
	struct vulkan_context *context;
	const VkFence *fences;
	uint32_t fence_count;
	const void *swapchain;
	int read_fd;
	int write_fd;
};

VkResult vulkan_wake_create(struct vulkan_wake *wake, struct VkDevice_T *device, const void *swapchain);
VkResult vulkan_wake_create_fences(struct vulkan_wake *wake, struct VkDevice_T *device, uint32_t count, const VkFence *fences);
void vulkan_wake_destroy(struct vulkan_wake *wake);
void vulkan_wake_notify(struct VkDevice_T *device, struct vulkan_context *context);
void vulkan_wake_notify_fence(struct VkDevice_T *device, VkFence fence);
void vulkan_wake_notify_swapchain(const void *swapchain);
void vulkan_wake_drain(struct vulkan_wake *wake);
void vulkan_context_error_at(struct vulkan_context *context, VkResult error, const char *file, int line);
void vulkan_sync_reap_locked(struct vulkan_context *context);
void vulkan_sync_job_submitted_locked(struct vulkan_context *context, struct vulkan_queue_job *job);
void vulkan_device_error_at(struct VkDevice_T *device, VkResult error, const char *file, int line);
void vulkan_lost_report(const char *kind, const char *file, int line, VkResult error);
void vulkan_lost_detail(struct VkDevice_T *device, const char *what, int error);

/* The loss line names the call that fixed the failure, so the caller's place is passed down. */
#define vulkan_context_error(context, error) vulkan_context_error_at((context), (error), __FILE__, __LINE__)
#define vulkan_device_error(device, error) vulkan_device_error_at((device), (error), __FILE__, __LINE__)

/* Serializes a single GPU session without serializing GPU completion waits. */
struct vulkan_context {
	int fd;
	char device_path[262];

	/*
	 * The logical devices made on the session (atomic), and whether a new
	 * session replaced this one after its loss (vulkan_instance_recover,
	 * under the instance's mutex): a replaced session is shut when its
	 * last device goes, and freed with the instance (replaced_next links
	 * the instance context's replaced sessions).
	 */
	uint32_t devices;
	VkBool32 replaced;
	struct vulkan_context *replaced_next;
	struct vulkan_transport_storage *storage;
	struct vulkan_notification *notifications;
	void *reply_mapping;
	void *stream_mapping;
	VkBool32 mutex_ready;
	pthread_mutex_t mutex;
	VkResult error;
	_Alignas(8) uint64_t queue_timelines;
	uint32_t wire_version;
	uint32_t xml_version;
	uint32_t external_memory_type;
	VkBool32 strict_queue;
	VkBool32 native_quiescence;
	VkBool32 copy_display;
	/* An unmodified Venus renderer: no vendor suffix, fence-retire completion, no quiescence. */
	VkBool32 stock_venus;
	/* The paired renderer maps native scanout memory for its display. */
	VkBool32 host_scanout;
	/*
	 * The native renderer's promises of an H.264, of an H.265 and of a
	 * VP9 decode queue family.  Only a session whose capability record carries the
	 * native word can set them, and one of them is what lets the video
	 * extensions be named at all.
	 */
	VkBool32 video_h264;
	VkBool32 video_h265;
	VkBool32 video_vp9;
	VkBool32 video_encode_h264;
	/*
	 * The native renderer's promise that it takes kernels already built
	 * for its instruction set (VK_ZEDBSD_native_compute).
	 */
	VkBool32 native_compute;
	/*
	 * The native renderer's promise that GPU_COMMAND runs a transaction at
	 * once on the caller's thread, its replies written when the call
	 * returns (EAGAIN while earlier work of the session is queued).
	 */
	VkBool32 sync_command;
	/*
	 * The renderer answers vkGetPhysicalDeviceFeatures2 and
	 * vkGetPhysicalDeviceProperties2 with the Vulkan 1.1 structures
	 * chained (instance.c: physical_load_core11): a Venus host always
	 * (it is Vulkan 1.1 or later), a native renderer when its native word
	 * promises it.
	 */
	VkBool32 core11_queries;
	/*
	 * The renderer answers the same queries with the Vulkan 1.2 structures
	 * chained (instance.c: physical_load_core12), reads the Vulkan 1.2
	 * feature structure chained to a device creation and creates the render
	 * passes of vkCreateRenderPass2 that resolve depth or stencil: a Venus
	 * host whose device is Vulkan 1.2 or later, a native renderer when its
	 * native word promises it.
	 */
	VkBool32 core12_queries;
	/*
	 * The renderer is a native driver (its capset carries the native
	 * word), not a Venus host: objects a native driver need not keep, as
	 * the pipeline caches, the events and the secondary command buffers,
	 * are the library's own (pipeline.c, core12.c, commands.c).
	 */
	VkBool32 native;
	uint64_t max_resource_bytes;
	uint32_t capabilities;
	uint64_t stream_handle;
	uint32_t stream_resource;
	size_t stream_capacity;
	uint64_t reply_handle;
	uint32_t reply_resource;
	size_t reply_capacity;
	/*
	 * The context's fence-less submissions handed to the recording thread
	 * (counted under that thread's lock) and those it has sent (counted by
	 * the thread alone), both read atomically: a transaction waits until
	 * the second reaches what the first was when it began (sender.c).
	 */
	_Alignas(8) uint64_t handoff_queued;
	_Alignas(8) uint64_t handoff_sent;
};

/* Associates one composite public instance with one renderer instance. */
struct vulkan_instance_context {
	struct VkInstance_T *instance;
	struct vulkan_context *context;
	uint64_t wire_id;
	struct vulkan_instance_context *next;

	/*
	 * What the renderer instance was made with, for a new session after a
	 * loss: the application's versions (its names are not kept) and the
	 * creation flags; and the sessions a new one replaced.
	 */
	VkApplicationInfo application;
	VkInstanceCreateFlags flags;
	struct vulkan_context *replaced;
};

/*
 * Separates global, instance, and device function lookup rules.
 * VULKAN_ENTRY_PHYSICAL is a physical-device command of a device
 * extension (vkGetPhysicalDeviceVideoCapabilitiesKHR): instance-level, but
 * visible when a physical device supports its device extension, which no
 * instance enables.
 */
enum vulkan_entry_scope {
	VULKAN_ENTRY_GLOBAL,
	VULKAN_ENTRY_INSTANCE,
	VULKAN_ENTRY_DEVICE,
	VULKAN_ENTRY_PHYSICAL
};

/*
 * The core version a command belongs to: a command of Vulkan 1.1 or 1.2
 * is visible only where that version is in effect (dispatch.c).
 */
#define VULKAN_CORE_1_0			VK_MAKE_VERSION(1, 0, 0)
#define VULKAN_CORE_1_1			VK_MAKE_VERSION(1, 1, 0)
#define VULKAN_CORE_1_2			VK_MAKE_VERSION(1, 2, 0)

/* Describes a callable name without advertising unimplemented capabilities. */
struct vulkan_entrypoint {
	const char *name;
	PFN_vkVoidFunction function;
	uint32_t scope;
	uint64_t extension;
	uint32_t version;
};

/* Handles from standard public types are converted in exactly one place. */
struct VkInstance_T *
vulkan_instance(
	VkInstance instance);

struct VkPhysicalDevice_T *
vulkan_physical_device(
	VkPhysicalDevice physical);

struct VkDevice_T *
vulkan_device(
	VkDevice device);

struct VkQueue_T *
vulkan_queue(
	VkQueue queue);

struct vulkan_image *
vulkan_image(
	VkImage image);

struct vulkan_memory *
vulkan_memory(
	VkDeviceMemory memory);

/* The kernel's description of an image capability (uapi/gpu.h). */
struct gpu_image_descriptor;

VkResult
vulkan_dedicated_check(
	const struct vulkan_image *image,
	const VkMemoryAllocateInfo *info,
	const VkMemoryRequirements *requirements,
	const VkSubresourceLayout *layout,
	const struct gpu_image_descriptor *described);

/* The Vulkan result of an import the kernel refused with an errno. */
VkResult
vulkan_import_refused(
	int error);

struct vulkan_object *
vulkan_nondispatchable_object(
	uint64_t handle);

uint64_t
vulkan_nondispatchable_handle(
	struct vulkan_object *object);

/* Selects the command allocator, then the effective policy of its owning parent. */
VkResult
vulkan_object_alloc(
	size_t bytes,
	size_t alignment,
	enum vulkan_object_kind kind,
	struct vulkan_object *parent,
	struct vulkan_context *context,
	const VkAllocationCallbacks *allocator,
	VkSystemAllocationScope scope,
	struct vulkan_object **result);

void
vulkan_object_free(
	struct vulkan_object *object);

void
vulkan_object_free_with_allocator(
	struct vulkan_object *object,
	const VkAllocationCallbacks *allocator);

VkResult
vulkan_object_create_complete(
	struct VkDevice_T *device,
	struct vulkan_object *object,
	struct vulkan_writer *writer,
	uint32_t destroy_opcode);

VkResult
vulkan_object_destroy_remote(
	struct VkDevice_T *device,
	struct vulkan_object *object,
	uint32_t opcode);

VkResult
vulkan_reply_finish(
	struct vulkan_context *context,
	struct vulkan_reader *reader,
	VkResult status);

VkBool32
vulkan_reply_pointer(
	struct vulkan_reader *reader);

VkResult
vulkan_object_reserve_id(
	struct vulkan_object *object);

VkResult
vulkan_object_publish(
	struct vulkan_object *object);

void
vulkan_object_unpublish(
	struct vulkan_object *object);

uint64_t
vulkan_object_wire_id(
	const struct vulkan_object *object);

void *
vulkan_allocate(
	const struct vulkan_allocator *allocator,
	size_t bytes,
	size_t alignment,
	VkSystemAllocationScope scope);

void
vulkan_free(
	const struct vulkan_allocator *allocator,
	void *allocation);

/* These acquire internal locks; callers must hold no queue or context lock. */
VkResult
vulkan_queue_submit(
	struct VkQueue_T *queue,
	uint32_t count,
	const VkSubmitInfo *submits,
	VkFence fence);

VkResult
vulkan_queue_idle(
	struct VkQueue_T *queue);

VkResult
vulkan_fences_wait(
	struct VkDevice_T *device,
	uint32_t count,
	const VkFence *fences,
	VkBool32 all,
	uint64_t timeout_ns);

VkResult
vulkan_wsi_acquire_signal(
	struct VkDevice_T *device,
	VkSemaphore semaphore,
	VkFence fence);

/* Records which swapchain images a command buffer writes; the device mutex is not needed. */
void
vulkan_content_note_image(
	struct VkCommandBuffer_T *command,
	VkImage image);

void
vulkan_content_note_secondaries(
	struct VkCommandBuffer_T *command,
	uint32_t count,
	const VkCommandBuffer *buffers);

void
vulkan_content_clear(
	struct VkCommandBuffer_T *command);

/* Counts the writes of an accepted submission; the caller holds the device mutex. */
void
vulkan_content_commit(
	struct VkDevice_T *device,
	uint32_t count,
	const VkSubmitInfo *submits);

/* WSI helpers are called outside wire locks and own only presentation state. */
int
vulkan_wsi_display_prepare(
	void);

int
vulkan_wsi_swapchain_prepare(
	void);

VkResult
vulkan_wsi_queue_idle(
	struct VkQueue_T *queue);

VkResult
vulkan_wsi_device_idle(
	struct VkDevice_T *device);

void
vulkan_wsi_device_finish(
	struct VkDevice_T *device);

void
vulkan_wsi_instance_finish(
	struct VkInstance_T *instance);

/* Queries attachment use without exposing native renderer objects. */
VkResult
vulkan_render_pass_subpass(
	VkRenderPass render_pass,
	uint32_t index,
	VkBool32 *color,
	VkBool32 *depth_stencil);

const VkAttachmentDescription *
vulkan_render_pass_attachment(
	VkRenderPass render_pass,
	uint32_t index);

/*
 * The barrier the move into a subpass of a render pass the library split
 * makes (resources.c): the stages, accesses and flags of the dependencies
 * of earlier subpasses on it.
 */
struct vulkan_subpass_barrier {
	VkPipelineStageFlags source;
	VkPipelineStageFlags destination;
	VkAccessFlags source_access;
	VkAccessFlags destination_access;
};

void
vulkan_render_pass_part(
	VkRenderPass render_pass,
	uint32_t subpass,
	VkRenderPass *part,
	uint32_t *index);

const struct vulkan_subpass_barrier *
vulkan_render_pass_barrier(
	VkRenderPass render_pass,
	uint32_t subpass);

VkBool32
vulkan_render_pass_members(
	VkRenderPass render_pass,
	uint32_t subpass,
	const uint32_t **members,
	uint32_t *count);

VkFramebuffer
vulkan_framebuffer_part(
	VkFramebuffer framebuffer,
	uint32_t subpass);

/* The resolve of depth or stencil a subpass of a 1.2 render pass does, NULL when none (core12.c). */
const VkSubpassDescriptionDepthStencilResolve *
vulkan_render_pass2_resolve(
	const VkSubpassDescription2 *subpass);

/* Both ordinary and WSI command recording use one backend layout conversion. */
uint32_t
vulkan_wire_image_layout(
	VkImageLayout layout);

/* A reply is independently owned after execute releases the context lock. */
void
vulkan_writer_init(
	struct vulkan_writer *writer);

void
vulkan_writer_init_for_object(
	struct vulkan_writer *writer,
	const struct vulkan_object *object);

void
vulkan_writer_finish(
	struct vulkan_writer *writer);

void
vulkan_write_u32(
	struct vulkan_writer *writer,
	uint32_t value);

void
vulkan_write_u64(
	struct vulkan_writer *writer,
	uint64_t value);

void
vulkan_write_bytes(
	struct vulkan_writer *writer,
	const void *bytes,
	size_t count);

VkResult
vulkan_context_execute(
	struct vulkan_context *context,
	const struct vulkan_writer *writer,
	size_t reply_capacity,
	struct vulkan_reader *reply);

void
vulkan_reader_finish(
	struct vulkan_reader *reader);

VkResult
vulkan_context_open(
	struct vulkan_context *context,
	const char *path);

VkBool32
vulkan_context_jobs_usable(
	const struct vulkan_context *context);

VkResult
vulkan_context_shut(
	struct vulkan_context *context);

void
vulkan_context_device_add(
	struct vulkan_context *context);

void
vulkan_context_device_remove(
	struct vulkan_context *context);

VkResult
vulkan_instance_recover(
	struct VkPhysicalDevice_T *physical);

VkResult
vulkan_context_close(
	struct vulkan_context *context);

void
vulkan_context_lock(
	struct vulkan_context *context);

void
vulkan_context_unlock(
	struct vulkan_context *context);

VkResult
vulkan_resource_blob(
	struct vulkan_context *context,
	uint64_t bytes,
	uint64_t blob_id,
	uint64_t *handle,
	uint32_t *resource_id);

VkResult
vulkan_resource_destroy(
	struct vulkan_context *context,
	uint64_t handle);

VkResult
vulkan_resource_copy(
	struct vulkan_context *context,
	uint64_t handle,
	uint64_t offset,
	void *bytes,
	size_t count,
	VkBool32 write);

VkBool32
vulkan_instance_extension(
	struct VkInstance_T *instance,
	uint64_t bits);

VkBool32
vulkan_device_extension(
	struct VkDevice_T *device,
	uint64_t bits);

uint32_t
vulkan_instance_version(
	struct VkInstance_T *instance);

void
vulkan_core11_features(
	struct VkPhysicalDevice_T *physical,
	VkBaseOutStructure *chain);

void
vulkan_core11_properties(
	struct VkPhysicalDevice_T *physical,
	VkBaseOutStructure *chain);

VkResult
vulkan_core11_device_check(
	struct VkPhysicalDevice_T *physical,
	const VkDeviceCreateInfo *info,
	const VkPhysicalDeviceFeatures **features);

VkBool32 *
vulkan_core12_feature(
	VkPhysicalDeviceVulkan12Features *features,
	uint32_t index);

void
vulkan_core12_features(
	struct VkPhysicalDevice_T *physical,
	VkBaseOutStructure *chain);

void
vulkan_core12_properties(
	struct VkPhysicalDevice_T *physical,
	VkBaseOutStructure *chain);

VkResult
vulkan_core12_device_check(
	struct VkPhysicalDevice_T *physical,
	const VkDeviceCreateInfo *info);

VkResult
vulkan_render_pass_create(
	struct VkDevice_T *owner,
	const VkRenderPassCreateInfo *info,
	const VkRenderPassCreateInfo2 *info2,
	const VkAllocationCallbacks *allocator,
	VkRenderPass *result);

void
vulkan_render_pass2_encode(
	struct vulkan_writer *writer,
	const VkRenderPassCreateInfo2 *info,
	const VkRenderPassCreateInfo *converted);

VkResult
vulkan_framebuffer_for_begin(
	struct VkDevice_T *device,
	const VkRenderPassBeginInfo *info,
	VkFramebuffer *result,
	VkBool32 *made);

void
vulkan_framebuffer_release(
	struct VkDevice_T *device,
	VkFramebuffer framebuffer);

const void *
vulkan_core12_device_chain(
	struct VkPhysicalDevice_T *physical,
	const VkDeviceCreateInfo *info,
	struct vulkan_device_chain *storage);

void
vulkan_encode_device_chain(
	struct vulkan_writer *writer,
	const void *chain);

void
vulkan_encode_render_pass_chain(
	struct vulkan_writer *writer,
	const void *chain);

uint32_t
vulkan_device_version(
	struct VkDevice_T *device);

uint32_t
vulkan_physical_version(
	struct VkPhysicalDevice_T *physical);

void
vulkan_command_begin(
	struct vulkan_writer *writer,
	uint32_t opcode);

VkResult
vulkan_command_execute(
	struct vulkan_context *context,
	const struct vulkan_writer *writer,
	size_t reply_capacity,
	struct vulkan_reader *reply,
	VkBool32 has_result);

void
vulkan_writer_reserve(
	struct vulkan_writer *writer,
	size_t additional);

/*
 * Appends a little-endian 32-bit protocol word as vulkan_write_u32() does,
 * inline: the storage grows (out of line) only when the word does not
 * fit.  The vkCmd* recordings write through here, several words a
 * command.
 */
static __inline void
vulkan_record_u32(
	struct vulkan_writer *writer,
	uint32_t word)
{
	uint8_t *bytes;

	/* Reserves the complete scalar before modifying the stream length; an earlier failure stays. */
	if (writer->error != VK_SUCCESS || writer->capacity - writer->bytes < 4U) {
		vulkan_writer_reserve(writer, 4);
		if (writer->error != VK_SUCCESS)
			return;
	}

	/* Stores wire byte order independently of host alignment or endianness. */
	bytes = writer->data + writer->bytes;
	bytes[0] = (uint8_t)word;
	bytes[1] = (uint8_t)(word >> 8);
	bytes[2] = (uint8_t)(word >> 16);
	bytes[3] = (uint8_t)(word >> 24);
	writer->bytes += 4;
}

/*
 * Appends a little-endian 64-bit protocol scalar as vulkan_write_u64()
 * does, inline, the storage grown out of line only when it does not fit.
 */
static __inline void
vulkan_record_u64(
	struct vulkan_writer *writer,
	uint64_t number)
{
	uint8_t *bytes;

	/* Reserves both words atomically before exposing any scalar bytes; an earlier failure stays. */
	if (writer->error != VK_SUCCESS || writer->capacity - writer->bytes < 8U) {
		vulkan_writer_reserve(writer, 8);
		if (writer->error != VK_SUCCESS)
			return;
	}

	/* Stores every byte without requiring 64-bit host alignment. */
	bytes = writer->data + writer->bytes;
	bytes[0] = (uint8_t)number;
	bytes[1] = (uint8_t)(number >> 8);
	bytes[2] = (uint8_t)(number >> 16);
	bytes[3] = (uint8_t)(number >> 24);
	bytes[4] = (uint8_t)(number >> 32);
	bytes[5] = (uint8_t)(number >> 40);
	bytes[6] = (uint8_t)(number >> 48);
	bytes[7] = (uint8_t)(number >> 56);
	writer->bytes += 8;
}

/*
 * Appends a non-dispatchable or dispatchable handle's renderer identity
 * (0 for the null handle) as vulkan_encode_handle() does, inline.
 */
static __inline void
vulkan_record_handle(
	struct vulkan_writer *writer,
	uint64_t handle)
{
	const struct vulkan_object *object;
	uint64_t identity;

	/* The standard null handle is 0 on the wire; another is its object's identity. */
	object = (const struct vulkan_object *)(uintptr_t)handle;
	identity = 0;
	if (object != NULL)
		identity = object->wire_id;
	vulkan_record_u64(writer, identity);
}

void
vulkan_write_float(
	struct vulkan_writer *writer,
	float number);

void
vulkan_write_pointer(
	struct vulkan_writer *writer,
	const void *pointer);

void
vulkan_write_string(
	struct vulkan_writer *writer,
	const char *text);

void
vulkan_reader_init(
	struct vulkan_reader *reader,
	uint8_t *owned_data,
	size_t bytes);

uint32_t
vulkan_read_u32(
	struct vulkan_reader *reader);

uint64_t
vulkan_read_u64(
	struct vulkan_reader *reader);

float
vulkan_read_float(
	struct vulkan_reader *reader);

void
vulkan_read_bytes(
	struct vulkan_reader *reader,
	void *destination,
	size_t bytes);

VkResult
vulkan_read_result(
	struct vulkan_reader *reader);

/* Video coding and native kernel commands are recorded with the same framing as the ordinary vkCmd* calls. */
VkBool32
vulkan_command_record_begin(
	struct VkCommandBuffer_T *command,
	struct vulkan_writer *writer,
	uint32_t opcode);

void
vulkan_command_record_finish(
	struct VkCommandBuffer_T *command,
	struct vulkan_writer *writer);

/*
 * A command buffer whose End waits for its submission: its recording is
 * written ahead of the submit (one serial per attempt), then its replies
 * read in the same order; the caller holds the device mutex.
 */
VkResult
vulkan_command_pending_write(
	struct VkCommandBuffer_T *command,
	struct vulkan_writer *writer,
	uint64_t serial,
	uint32_t *replies);

VkResult
vulkan_command_pending_read(
	struct VkCommandBuffer_T *command,
	struct vulkan_reader *reader,
	uint64_t serial);

/*
 * A recording written ahead of the submission attempt serial whose
 * replies the recording thread reads: their opcodes go to expected (room
 * for three), and the recording has travelled.  Returns how many.
 */
uint32_t
vulkan_command_pending_handoff(
	struct VkCommandBuffer_T *command,
	uint64_t serial,
	uint32_t *expected);

/*
 * A recording written ahead of the submission attempt serial whose
 * transaction the executor turned down: the recording has travelled, and
 * the command buffer is invalid with result.
 */
void
vulkan_command_pending_refused(
	struct VkCommandBuffer_T *command,
	uint64_t serial,
	VkResult result);

/*
 * The recording thread (sender.c), which sends long recordings' batches
 * and handed-off submissions in the order they were given to it.
 * vulkan_sender_running() starts it once and says whether it runs (never
 * in a forked child), vulkan_sender_started() only whether it runs;
 * vulkan_sender_lock() and _unlock() take its lock,
 * under which vulkan_sender_queue_locked() hands a piece over and
 * vulkan_sender_wait_locked() sleeps until the thread has sent one.
 */
VkBool32 vulkan_sender_running(void);
VkBool32 vulkan_sender_started(void);
void vulkan_sender_lock(void);
void vulkan_sender_unlock(void);
void vulkan_sender_queue_locked(struct vulkan_sender_item *item);
void vulkan_sender_wait_locked(void);

/*
 * Whether a fence-less submission may be handed off: the environment
 * does not turn it off (VULKAN_ZEDBSD_SUBMIT_HANDOFF=0), the machine has
 * more than one processor, and the recording thread runs.
 */
VkBool32 vulkan_handoff_allowed(void);

/*
 * Makes a queue's places for handed-off submissions, and releases them
 * once nothing handed off from the queue is left unsent.
 */
VkResult vulkan_handoff_ring_create(struct vulkan_handoff_ring **ring, const struct vulkan_allocator *allocator);
void vulkan_handoff_ring_destroy(struct vulkan_handoff_ring *ring, const struct vulkan_allocator *allocator);

/*
 * The ring's next place, once the thread has sent what it held (the
 * caller sleeps until half of the ring is free); the caller holds the
 * queue's mutex and fills the place's transaction and replies.
 */
struct vulkan_handoff *vulkan_handoff_take(struct vulkan_handoff_ring *ring);

/* Hands a filled place to the recording thread, after every earlier one. */
void vulkan_handoff_publish(struct vulkan_handoff_ring *ring, struct vulkan_handoff *slot, struct vulkan_context *context);

/*
 * Waits until the recording thread has sent every submission of the
 * context handed off before the call (not on the thread itself), so a
 * transaction never overtakes one; the caller must hold no context's
 * mutex.  Every transaction calls it first.
 */
void vulkan_sender_drain(struct vulkan_context *context);

/* How many context mutexes the calling thread holds through vulkan_context_lock(). */
uint32_t vulkan_context_held(void);

/* Checks a video profile list on an image query against the supported decode profiles. */
VkResult
vulkan_video_profile_list_check(
	struct VkPhysicalDevice_T *physical,
	const VkVideoProfileListInfoKHR *list);

/*
 * The submission timing, a diagnostic that is off unless the environment
 * names VULKAN_ZEDBSD_SUBMIT_TIMING: where vkQueueSubmit and the
 * presentations' submissions spend their time, and how long transactions
 * wait for and hold the context lock, said to stderr every five seconds.
 */
enum vulkan_timing_part {
	VULKAN_TIMING_SUBMIT,
	VULKAN_TIMING_QUIESCE,
	VULKAN_TIMING_QUEUE_LOCK,
	VULKAN_TIMING_DEVICE_LOCK,
	VULKAN_TIMING_PREPARE,
	VULKAN_TIMING_RESERVE,
	VULKAN_TIMING_EXECUTE,
	VULKAN_TIMING_FINISH,
	VULKAN_TIMING_CAPACITY,
	VULKAN_TIMING_CONTEXT_WAIT,
	VULKAN_TIMING_CONTEXT_HOLD,
	VULKAN_TIMING_PRESENT_PREPARE,
	VULKAN_TIMING_PRESENT_RECORD,
	VULKAN_TIMING_PRESENT_SUBMIT,
	VULKAN_TIMING_PRESENT,
	VULKAN_TIMING_PRIVATE_FENCE,
	VULKAN_TIMING_REAP,
	VULKAN_TIMING_COMMAND_RAN,
	VULKAN_TIMING_COMMAND_DEFERRED,
	VULKAN_TIMING_HANDOFF,
	VULKAN_TIMING_HANDOFF_ROOM,
	VULKAN_TIMING_SENDER_SLEEP,
	VULKAN_TIMING_SENDER_WAKE,
	VULKAN_TIMING_DRAIN,
	VULKAN_TIMING_PARTS
};

/* The clock now in nanoseconds when the timing is on, else 0 (a part started at 0 is not added). */
uint64_t vulkan_timing_start(void);

/* Adds the time since start to a part; opcode names the transaction of a context hold. */
void vulkan_timing_add(enum vulkan_timing_part part, uint64_t start, uint32_t opcode);

/* Says the sums when five seconds passed since the last report, and clears them. */
void vulkan_timing_report(void);

/* The caller owns queue->mutex across submission and presentation publication. */
void vulkan_queue_finish(struct VkQueue_T *queue);
VkResult vulkan_queue_submit_locked(struct VkQueue_T *queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence);

/*
 * Native kernels (native-compute.c): the report of a physical device that
 * is promised them, and the facts a command buffer keeps of the compute
 * pipeline bound to it.
 */
VkResult vulkan_native_compute_load(struct VkPhysicalDevice_T *physical);
void vulkan_native_compute_bind(struct VkCommandBuffer_T *command, VkPipelineBindPoint bind_point, VkPipeline pipeline);

#include "codec.h"

#endif
