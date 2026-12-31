/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The instance, physical-device, device and queue commands (see
 * vk-instance.h).
 *
 * Minimal connection, happy path only.  The wire of every command here was
 * read from the library that sends it (userland/desktop/libvulkan: instance.c,
 * device.c, objects.c), and the records travel through the generated codec,
 * so the two ends cannot drift.
 *
 * XXX: the limits and the format table are what the connectivity check
 * needs, not a survey of the hardware; each is marked where it is filled.
 */

#include "vk-instance.h"
#include "drivers/gpu/compiler/ir.h"
#include "../../i915/vk/vk-codec.h"
#include "vk-format.h"
#include "vk-gen.h"
#include "vk-gfx.h"
#include "vk-object.h"
#include <kern/kcrt.h>
#include <drivers/kapi/pmem.h>

#include "../session.h"

#include <uapi/errno.h>
#include <stdint.h>
#include <libc/vulkan/vulkan_video.h>

#include "../../i915/vk/vk-codec.inc"

/* The bits of the float constants the limits are filled with. */
#define XE_VK_F32_ONE		0x3f800000U	/* 1.0f */
#define XE_VK_F32_16		0x41800000U	/* 16.0f */
#define XE_VK_F32_EIGHTH		0x3e000000U	/* 0.125f */
#define XE_VK_F32_MINUS_32768	0xc7000000U	/* -32768.0f */
#define XE_VK_F32_32767		0x46fffe00U	/* 32767.0f */
#define XE_VK_F32_255_875	0x437fe000U	/* 255.875f */

/* The least bytes of the one memory heap (half of the system's memory when that is more), which holds the largest allocation. */
#define XE_VK_HEAP_BYTES		(1024ULL * 1024ULL * 1024ULL)
_Static_assert(XE_VK_HEAP_BYTES >= XE_MAX_RESOURCE_BYTES, "the heap must hold the largest allocation");

/*
 * The fewest storage buffers of one stage, and the fewest colour targets,
 * storage buffers and storage images together of one fragment shader, a
 * device names: what a device of an unlisted generation, or none, names.
 */
#define XE_VK_INSTANCE_STORAGE_BUFFERS		4U
#define XE_VK_INSTANCE_OUTPUT_RESOURCES		8U

/* The sample counts an attachment or a sampled image may have: one, two or four (Tile64, vk-image.c). */
#define XE_VK_INSTANCE_ATTACHMENT_SAMPLES \
	(VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_2_BIT | VK_SAMPLE_COUNT_4_BIT)

/*
 * The numbers one generation names for the storage buffers of one stage and
 * for the output resources of a fragment shader: the numbers checked on
 * that generation's hardware, which may be fewer than the compiler takes.
 */
struct xe_instance_reported {
	const struct xe_vk_gen *gen;
	uint32_t storage_buffers;
	uint32_t output_resources;
};

/*
 * A row for each generation the executor runs, read when the limits are
 * filled; it is constant.
 */
static const struct xe_instance_reported xe_instance_reported[] = {
	{ &xe_vk_gen_xe2, 4U, 8U },
	{ &xe_vk_gen_gen125, 4U, 8U },
};

/*
 * What the object table records for an instance, a physical device, a
 * device and a queue.
 *
 * The identities are the library's; the executor only remembers that they
 * were created, so every one of them points at this token.  It is static
 * and never freed.
 */
static int xe_instance_token;

/*
 * What the object table records for a queue of the video decode family
 * (family 1), so that a submission can tell its queue's family.  Like the
 * token above it is static and never freed.
 */
static int xe_instance_video_queue_token;

static int xe_instance_create(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_instance_enumerate_physical_devices(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_instance_properties(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_instance_properties2(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static VkPhysicalDeviceProperties *xe_instance_describe(struct xe_vk_session *session, struct i915_wire_reader *reader);
static uint32_t xe_instance_ratio_bits(uint64_t numerator, uint64_t denominator);
static void xe_instance_limits(VkPhysicalDeviceLimits *limits, const struct xe_vk_gen *gen);
static int xe_instance_features(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static VkPhysicalDeviceFeatures *xe_instance_feature_record(struct xe_vk_session *session, struct i915_wire_reader *reader);
static int xe_instance_features2(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static void xe_instance_core11(struct i915_vkc_core11 *core11);
static void xe_instance_core12(struct i915_vkc_core12 *core12);
static int xe_instance_identity_reply(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_instance_memory_properties(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static VkDeviceSize xe_instance_heap_bytes(void);
static int xe_instance_queue_families(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static void xe_instance_format_features(uint32_t format, int video, VkFormatProperties *properties);
static uint32_t xe_instance_storage_features(uint32_t format);
static uint32_t xe_instance_usage_features(uint32_t usage);
static int xe_instance_format_properties(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_instance_image_format_properties(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static void xe_instance_video_image_properties(uint32_t type, uint32_t tiling, uint32_t usage, uint32_t features, struct i915_wire_writer *reply);
static int xe_instance_create_device(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_instance_get_device_queue2(struct xe_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int xe_instance_destroy(struct xe_vk_session *session, enum xe_vk_object_kind kind, struct i915_wire_reader *reader);
static int xe_instance_wait_idle(struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static void xe_instance_set_float(float *destination, uint32_t bits);
static uint32_t xe_instance_name_append(char *name, uint32_t size, uint32_t used, const char *text);

/*
 * Executes an instance, physical-device, device or queue command.
 *
 * handled is cleared for an opcode this part does not own.
 */
int
drv_xe_vk_instance_dispatch(
	struct xe_vk_session *session,
	uint32_t opcode,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply,
	int *handled)
{
	int error;

	/* Picks the command, or reports the opcode as someone else's. */
	*handled = 1;
	switch (opcode) {
	case GPU_OP_CREATE_INSTANCE:
		/* vkCreateInstance */
		error = xe_instance_create(session, reader, reply);
		break;
	case GPU_OP_DESTROY_INSTANCE:
		/* vkDestroyInstance */
		error = xe_instance_destroy(session, XE_VK_OBJ_INSTANCE, reader);
		break;
	case GPU_OP_ENUMERATE_PHYSICAL_DEVICES:
		/* vkEnumeratePhysicalDevices */
		error = xe_instance_enumerate_physical_devices(session, reader, reply);
		break;
	case GPU_OP_GET_PHYSICAL_DEVICE_FEATURES:
		/* vkGetPhysicalDeviceFeatures */
		error = xe_instance_features(session, reader, reply);
		break;
	case GPU_OP_GET_PHYSICAL_DEVICE_FEATURES2:
		/* vkGetPhysicalDeviceFeatures2 with the Vulkan 1.1 features chained */
		error = xe_instance_features2(session, reader, reply);
		break;
	case GPU_OP_GET_PHYSICAL_DEVICE_FORMAT_PROPERTIES:
		/* vkGetPhysicalDeviceFormatProperties */
		error = xe_instance_format_properties(session, reader, reply);
		break;
	case GPU_OP_GET_PHYSICAL_DEVICE_IMAGE_FORMAT_PROPERTIES:
		/* vkGetPhysicalDeviceImageFormatProperties */
		error = xe_instance_image_format_properties(session, reader, reply);
		break;
	case GPU_OP_GET_PHYSICAL_DEVICE_PROPERTIES:
		/* vkGetPhysicalDeviceProperties */
		error = xe_instance_properties(session, reader, reply);
		break;
	case GPU_OP_GET_PHYSICAL_DEVICE_PROPERTIES2:
		/*
		 * vkGetPhysicalDeviceProperties2 with the device's identity (the
		 * export of memory names it) or its Vulkan 1.1 properties
		 */
		error = xe_instance_properties2(session, reader, reply);
		break;
	case GPU_OP_GET_PHYSICAL_DEVICE_QUEUE_FAMILY_PROPERTIES:
		/* vkGetPhysicalDeviceQueueFamilyProperties */
		error = xe_instance_queue_families(session, reader, reply);
		break;
	case GPU_OP_GET_PHYSICAL_DEVICE_MEMORY_PROPERTIES:
		/* vkGetPhysicalDeviceMemoryProperties */
		error = xe_instance_memory_properties(session, reader, reply);
		break;
	case GPU_OP_CREATE_DEVICE:
		/* vkCreateDevice */
		error = xe_instance_create_device(session, reader, reply);
		break;
	case GPU_OP_DESTROY_DEVICE:
		/* vkDestroyDevice */
		error = xe_instance_destroy(session, XE_VK_OBJ_DEVICE, reader);
		break;
	case GPU_OP_QUEUE_WAIT_IDLE:
	case GPU_OP_DEVICE_WAIT_IDLE:
		/* vkQueueWaitIdle and vkDeviceWaitIdle */
		error = xe_instance_wait_idle(reader, reply);
		break;
	case GPU_OP_GET_DEVICE_QUEUE2:
		/* vkGetDeviceQueue2 */
		error = xe_instance_get_device_queue2(session, reader, reply);
		break;
	default:
		*handled = 0;
		return 0;
	}

	/* Reports why the command was refused. */
	if (error != 0)
		return error;

	/* Succeeded: the command was executed. */
	return 0;
}

/* vkCreateInstance: [pCreateInfo][allocator = 0][pInstance: id] -> [result][present][id]. */
static int
xe_instance_create(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkInstanceCreateInfo info;
	uint64_t present;
	uint64_t identity;
	int error;

	/* Decodes the create info when it is present; nothing of it is kept. */
	kern_memset(&info, 0, sizeof(info));
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U)
		i915_vkc_dec_VkInstanceCreateInfo(reader, &session->arena, &info);

	/* Skips pAllocator and the pInstance present word, and reads the identity. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Remembers that the instance exists. */
	error = drv_xe_vk_object_insert(session, XE_VK_OBJ_INSTANCE, identity, &xe_instance_token);
	if (error != 0)
		return error;

	/* Replies VK_SUCCESS and the identity. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u64(reply, identity);

	/* Succeeded: the instance is known. */
	return 0;
}

/*
 * vkEnumeratePhysicalDevices: [instance][pCount present][count][array count][ids]
 * -> [result][present][count][array count][ids].
 */
static int
xe_instance_enumerate_physical_devices(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	uint64_t array_count;
	uint64_t identity;
	uint64_t index;
	uint32_t count;

	/* Skips the instance and the pPhysicalDeviceCount present word, and reads the counts. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	count = drv_i915_wire_read_u32(reader);
	array_count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* There is one physical device, so an array longer than one is malformed. */
	if (array_count > 1U)
		return EINVAL;

	/* An array must come with a count of one. */
	if (array_count != 0U && count != 1U)
		return EINVAL;

	/* Replies VK_SUCCESS and a count of one physical device. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u32(reply, 1U);
	drv_i915_wire_reply_u64(reply, array_count);

	/* Remembers and echoes the identity the library chose for the physical device. */
	for (index = 0U; index < array_count; index++) {
		identity = drv_i915_wire_read_u64(reader);
		if (reader->error != 0)
			return EINVAL;

		/* A failure to remember the identity is not reported; the reply is the same. */
		(void)drv_xe_vk_object_insert(session, XE_VK_OBJ_PHYSICAL_DEVICE, identity, &xe_instance_token);
		drv_i915_wire_reply_u64(reply, identity);
	}

	/* Succeeded: the one physical device is reported. */
	return 0;
}

/* vkGetPhysicalDeviceProperties: [physical][present] -> [present][VkPhysicalDeviceProperties]. */
static int
xe_instance_properties(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkPhysicalDeviceProperties *properties;

	/* Skips the physical device and the present word. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* The record. */
	properties = xe_instance_describe(session, reader);
	if (properties == NULL)
		return ENOMEM;

	/* Replies the present word and the record. */
	drv_i915_wire_reply_u64(reply, 1U);
	i915_vkc_enc_VkPhysicalDeviceProperties(reply, properties);

	/* Succeeded: the properties are reported. */
	return 0;
}

/*
 * vkGetPhysicalDeviceProperties2 as libvulkan asks it when memory is
 * exported: [physical][present][PROPERTIES_2][link][ID_PROPERTIES][end] ->
 * [present] the two headers, the device and driver UUIDs, the LUID, the
 * node mask, whether the LUID is valid, then the properties.  Another
 * chain is refused.  The UUIDs name this executor and the PCI product, so
 * two contexts of the same device agree.
 */
static int
xe_instance_properties2(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct i915_vkc_core11 core11;
	struct i915_vkc_core12 core12;
	VkPhysicalDeviceProperties *properties;
	int form;
	int error;

	/* The physical device, then the output chain, which says which form is asked for. */
	(void)drv_i915_wire_read_u64(reader);
	error = i915_vkc_read_properties2(reader, &form);
	if (error != 0) {
		reader->error = 1;
		return error;
	}

	/* The identity, which the export of memory names. */
	if (form == I915_VKC_PROPERTIES2_IDENTITY) {
		error = xe_instance_identity_reply(session, reader, reply);
		if (error != 0)
			return error;

		/* Succeeded: the identity is reported. */
		return 0;
	}

	/* The Vulkan 1.1 or 1.2 properties, then the record. */
	properties = xe_instance_describe(session, reader);
	if (properties == NULL)
		return ENOMEM;
	if (form == I915_VKC_PROPERTIES2_CORE12) {
		xe_instance_core12(&core12);
		i915_vkc_reply_core12_properties(reply, &core12);
	} else {
		xe_instance_core11(&core11);
		i915_vkc_reply_core11_properties(reply, &core11);
	}
	i915_vkc_enc_VkPhysicalDeviceProperties(reply, properties);

	/* Succeeded: the properties are reported. */
	return 0;
}

/* Replies the device's identity: the headers, the identifiers and the properties. */
static int
xe_instance_identity_reply(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	static const uint8_t driver_uuid[VK_UUID_SIZE] = {
		'z', 'e', 'd', 'B', 'S', 'D', '-', 'i', '9', '1', '5', '-', 'v', 'k', '0', '1'
	};
	uint8_t device_uuid[VK_UUID_SIZE] = {
		'z', 'e', 'd', 'B', 'S', 'D', '-', 'i', '9', '1', '5', '-', 0, 0, 0, 0
	};
	static const uint8_t luid[VK_LUID_SIZE] = { 0 };
	VkPhysicalDeviceProperties *properties;

	/* The record, and the PCI product in the device's UUID. */
	properties = xe_instance_describe(session, reader);
	if (properties == NULL)
		return ENOMEM;
	device_uuid[12] = (uint8_t)properties->deviceID;
	device_uuid[13] = (uint8_t)(properties->deviceID >> 8);
	device_uuid[14] = (uint8_t)properties->vendorID;
	device_uuid[15] = (uint8_t)(properties->vendorID >> 8);

	/* The headers, the identifiers and the properties. */
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u32(reply, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u32(reply, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES);
	drv_i915_wire_reply_u64(reply, 0U);
	drv_i915_wire_reply_u64(reply, VK_UUID_SIZE);
	i915_vkc_reply_bytes(reply, device_uuid, VK_UUID_SIZE);
	drv_i915_wire_reply_u64(reply, VK_UUID_SIZE);
	i915_vkc_reply_bytes(reply, driver_uuid, VK_UUID_SIZE);
	drv_i915_wire_reply_u64(reply, VK_LUID_SIZE);
	i915_vkc_reply_bytes(reply, luid, VK_LUID_SIZE);
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u32(reply, VK_FALSE);
	i915_vkc_enc_VkPhysicalDeviceProperties(reply, properties);

	/* Succeeded: the identity is reported. */
	return 0;
}

/*
 * Fills the device's Vulkan 1.1 answers.
 *
 * Multiview renders each view of a subpass into its own layer of the
 * attachments, with kernels compiled for the view (vk-command.c:
 * xe_execute_views); there is no tessellation stage, and multiviewGeometryShader
 * stays false (the geometry kernel does not read the view).  Instances are numbered as
 * without multiview, so the instance index is the hardware's.  A set holds
 * XE_GFX_MAX_SET_DESCRIPTORS descriptors; an allocation is at most one
 * session object (XE_MAX_RESOURCE_BYTES).
 */
static void
xe_instance_core11(
	struct i915_vkc_core11 *core11)
{
	/* What every executor starts from: the subgroup of one invocation. */
	i915_vkc_core11_defaults(core11);

	/* Multiview. */
	core11->multiview.multiview = VK_TRUE;
	core11->multiview_limits.maxMultiviewViewCount = XE_GFX_MAX_VIEWS;
	core11->multiview_limits.maxMultiviewInstanceIndex = (1U << 27) - 1U;

	/* The descriptors of one set and the largest allocation (one session object). */
	core11->maintenance3.maxPerSetDescriptors = XE_GFX_MAX_SET_DESCRIPTORS;
	core11->maintenance3.maxMemoryAllocationSize = XE_MAX_RESOURCE_BYTES;

	/* The viewport's sides do not clip a point: only the near and far planes and the shader's clip distances do. */
	core11->point_clipping.pointClippingBehavior = VK_POINT_CLIPPING_BEHAVIOR_USER_CLIP_PLANES_ONLY;
}

/* Fills the device's Vulkan 1.2 answers: those every executor starts from, under its name. */
static void
xe_instance_core12(
	struct i915_vkc_core12 *core12)
{
	/* The shaders' features, the limits and the name. */
	i915_vkc_core12_defaults(core12, "zedBSD xe");

	/* The end of a subpass resolves sample 0 of the depth and stencil (vk-command.c). */
	core12->properties.supportedDepthResolveModes = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
	core12->properties.supportedStencilResolveModes = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
}

/* The device's properties in a zeroed record from the command's arena (too large for the stack); NULL when it is full. */
static VkPhysicalDeviceProperties *
xe_instance_describe(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader)
{
	VkPhysicalDeviceProperties *properties;
	uint32_t used;
	uint32_t hz;

	/* Takes the zeroed record from the arena. */
	properties = i915_vkc_array(reader, &session->arena, 1U, sizeof(*properties));
	if (properties == NULL)
		return NULL;

	/* Names the device: the Vulkan 1.2 queries are answered. */
	properties->apiVersion = VK_MAKE_VERSION(1, 2, 0);
	properties->driverVersion = 1U;
	properties->vendorID = 0x8086U;
	properties->deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;

	/*
	 * The name is the executor's and the generation's: "zedBSD xe (Xe2)".
	 * The record is zeroed, so the name ends with a zero whatever its
	 * length; a device without a generation is named by the executor alone.
	 */
	used = xe_instance_name_append(properties->deviceName, sizeof(properties->deviceName), 0U, "zedBSD xe");
	if (session->vk->gen != NULL) {
		used = xe_instance_name_append(properties->deviceName, sizeof(properties->deviceName), used, " (");
		used = xe_instance_name_append(properties->deviceName, sizeof(properties->deviceName), used, session->vk->gen->name);
		used = xe_instance_name_append(properties->deviceName, sizeof(properties->deviceName), used, ")");
	}

	/* Reports the PCI product. */
	properties->deviceID = session->vk->xe->product;

	/* Fills the limits of the device's generation. */
	xe_instance_limits(&properties->limits, session->vk->gen);

	/*
	 * The timestamps a vkCmdWriteTimestamp takes are the command
	 * streamer's, a tick every timestampPeriod nanoseconds, on the graphics
	 * queue (which computes too); none when the rate is not known.
	 */
	hz = session->vk->xe->gts[XE_GT_PRIMARY].timestamp_hz;
	if (hz != 0U) {
		xe_instance_set_float(&properties->limits.timestampPeriod, xe_instance_ratio_bits(1000000000ULL, hz));
		properties->limits.timestampComputeAndGraphics = VK_TRUE;
	}

	/* Succeeded: the record is filled. */
	return properties;
}

/*
 * Appends text to the name of `size` bytes that holds `used` characters,
 * keeping the last byte for the terminating zero: what does not fit is cut.
 * Returns the characters the name holds afterwards.
 */
static uint32_t
xe_instance_name_append(
	char *name,
	uint32_t size,
	uint32_t used,
	const char *text)
{
	uint32_t index;

	/* Copies the characters of the text while the name has room for them and the zero. */
	for (index = 0U; text[index] != '\0'; index++) {
		if (used + 1U >= size)
			break;
		name[used] = text[index];
		used++;
	}

	/* Ends the name where the text ended. */
	name[used] = '\0';

	/* Succeeded: the name holds the characters. */
	return used;
}

/*
 * The float bits of numerator / denominator for a quotient of at least
 * one and a numerator below 2^30 (rounded down to the 24 bits a float
 * keeps), without the FPU; 1.0 for a smaller quotient.
 */
static uint32_t
xe_instance_ratio_bits(
	uint64_t numerator,
	uint64_t denominator)
{
	uint64_t quotient;
	int32_t shift;

	/* A quotient below one, or none, is not asked for. */
	if (denominator == 0U || numerator < denominator)
		return XE_VK_F32_ONE;

	/* Scales the quotient to 24 bits: up while it has fewer, down while it has more. */
	shift = 0U;
	quotient = numerator / denominator;
	while (quotient < (1ULL << 23) && shift < 33) {
		shift++;
		quotient = (numerator << shift) / denominator;
	}
	while (quotient >= (1ULL << 24)) {
		quotient >>= 1;
		shift--;
	}

	/* Succeeded: the exponent of 2^(23 - shift) and the 23 bits below the leading one. */
	return ((uint32_t)(127 + 23 - shift) << 23) | ((uint32_t)quotient & 0x7fffffU);
}

/*
 * Fills the limits: the values the executor and its compiler meet and the
 * standard application reads, not a transcription of the hardware's maxima.
 */
static void
xe_instance_limits(
	VkPhysicalDeviceLimits *limits,
	const struct xe_vk_gen *gen)
{
	uint32_t storage_buffers;
	uint32_t output_resources;
	uint32_t index;

	/* Takes the numbers this generation names, the fewest where it has no row. */
	storage_buffers = XE_VK_INSTANCE_STORAGE_BUFFERS;
	output_resources = XE_VK_INSTANCE_OUTPUT_RESOURCES;
	for (index = 0U; index < sizeof(xe_instance_reported) / sizeof(xe_instance_reported[0]); index++) {
		if (xe_instance_reported[index].gen == gen) {
			storage_buffers = xe_instance_reported[index].storage_buffers;
			output_resources = xe_instance_reported[index].output_resources;
		}
	}

	/* Image, buffer and allocation sizes. */
	limits->maxImageDimension1D = 16384U;
	limits->maxImageDimension2D = 16384U;
	limits->maxImageDimension3D = 2048U;
	limits->maxImageDimensionCube = 16384U;
	limits->maxImageArrayLayers = 2048U;
	limits->maxTexelBufferElements = 1U << 27;
	/*
	 * A uniform block past what a stage's push data holds is read from
	 * memory a word at a time (XE_SHADER_MAX_PUSH_BYTES), which has no
	 * smaller limit of its own; 64 KiB is reported, the uniform block size
	 * OpenGL implementations commonly give.
	 */
	limits->maxUniformBufferRange = 65536U;
	limits->maxStorageBufferRange = 1U << 30;
	limits->maxPushConstantsSize = 128U;
	limits->maxMemoryAllocationCount = 4096U;
	limits->maxSamplerAllocationCount = 4000U;
	limits->bufferImageGranularity = 1U;

	/* Descriptor counts per stage and per set. */
	limits->maxBoundDescriptorSets = 4U;
	limits->maxPerStageDescriptorSamplers = 16U;
	limits->maxPerStageDescriptorUniformBuffers = 12U;
	limits->maxPerStageDescriptorStorageBuffers = storage_buffers;
	limits->maxPerStageDescriptorSampledImages = 16U;
	limits->maxPerStageDescriptorStorageImages = 4U;
	limits->maxPerStageDescriptorInputAttachments = 4U;
	limits->maxPerStageResources = 128U;
	limits->maxDescriptorSetSamplers = 96U;
	limits->maxDescriptorSetUniformBuffers = 72U;
	limits->maxDescriptorSetUniformBuffersDynamic = 8U;
	limits->maxDescriptorSetStorageBuffers = 24U;
	limits->maxDescriptorSetStorageBuffersDynamic = 4U;
	limits->maxDescriptorSetSampledImages = 96U;
	limits->maxDescriptorSetStorageImages = 24U;
	limits->maxDescriptorSetInputAttachments = 4U;

	/* Vertex input and the stage interfaces. */
	limits->maxVertexInputAttributes = 16U;
	limits->maxVertexInputBindings = 16U;
	limits->maxVertexInputAttributeOffset = 2047U;
	limits->maxVertexInputBindingStride = 2048U;
	limits->maxVertexOutputComponents = 64U;

	/*
	 * The geometry stage: 32 invocations (3DSTATE_GS Instance Control), 16 vec4 in and out as the
	 * vertex stage, 256 vertices, Vulkan's least total output.
	 */
	limits->maxGeometryShaderInvocations = DRV_GPU_IR_MAX_GEOMETRY_INVOCATIONS;
	limits->maxGeometryInputComponents = 64U;
	limits->maxGeometryOutputComponents = 64U;
	limits->maxGeometryOutputVertices = 256U;
	limits->maxGeometryTotalOutputComponents = 1024U;
	limits->maxFragmentInputComponents = 64U;
	limits->maxFragmentOutputAttachments = 4U;
	limits->maxFragmentDualSrcAttachments = 1U;
	limits->maxFragmentCombinedOutputResources = output_resources;

	/* Compute. */
	limits->maxComputeSharedMemorySize = 16384U;
	limits->maxComputeWorkGroupCount[0] = XE_GFX_MAX_GROUP_COUNT;
	limits->maxComputeWorkGroupCount[1] = XE_GFX_MAX_GROUP_COUNT;
	limits->maxComputeWorkGroupCount[2] = XE_GFX_MAX_GROUP_COUNT;
	limits->maxComputeWorkGroupInvocations = 128U;
	limits->maxComputeWorkGroupSize[0] = 128U;
	limits->maxComputeWorkGroupSize[1] = 128U;
	limits->maxComputeWorkGroupSize[2] = 64U;

	/* Precision, draws and sampling. */
	limits->subPixelPrecisionBits = 4U;
	limits->subTexelPrecisionBits = 4U;
	limits->mipmapPrecisionBits = 4U;
	limits->maxDrawIndexedIndexValue = 0xffffffffU;
	limits->maxDrawIndirectCount = 0xffffffffU;
	xe_instance_set_float(&limits->maxSamplerLodBias, XE_VK_F32_16);
	xe_instance_set_float(&limits->maxSamplerAnisotropy, XE_VK_F32_16);

	/* Viewports. */
	limits->maxViewports = 1U;
	limits->maxViewportDimensions[0] = 16384U;
	limits->maxViewportDimensions[1] = 16384U;
	xe_instance_set_float(&limits->viewportBoundsRange[0], XE_VK_F32_MINUS_32768);
	xe_instance_set_float(&limits->viewportBoundsRange[1], XE_VK_F32_32767);

	/* Alignments and texel offsets. */
	limits->minMemoryMapAlignment = 4096U;
	limits->minTexelBufferOffsetAlignment = 16U;
	limits->minUniformBufferOffsetAlignment = 64U;
	limits->minStorageBufferOffsetAlignment = 64U;
	limits->minTexelOffset = -8;
	limits->maxTexelOffset = 7U;
	limits->minTexelGatherOffset = -8;
	limits->maxTexelGatherOffset = 7U;
	limits->subPixelInterpolationOffsetBits = 4U;

	/*
	 * Framebuffers and sample counts: attachments and sampled images of
	 * one, two or four samples (vk-image.c, the sampler's multisample
	 * fetch); a storage image has one.
	 */
	limits->maxFramebufferWidth = 16384U;
	limits->maxFramebufferHeight = 16384U;
	limits->maxFramebufferLayers = 2048U;
	limits->framebufferColorSampleCounts = XE_VK_INSTANCE_ATTACHMENT_SAMPLES;
	limits->framebufferDepthSampleCounts = XE_VK_INSTANCE_ATTACHMENT_SAMPLES;
	limits->framebufferStencilSampleCounts = XE_VK_INSTANCE_ATTACHMENT_SAMPLES;
	limits->framebufferNoAttachmentsSampleCounts = XE_VK_INSTANCE_ATTACHMENT_SAMPLES;
	limits->maxColorAttachments = 4U;
	limits->sampledImageColorSampleCounts = XE_VK_INSTANCE_ATTACHMENT_SAMPLES;
	limits->sampledImageIntegerSampleCounts = XE_VK_INSTANCE_ATTACHMENT_SAMPLES;
	limits->sampledImageDepthSampleCounts = XE_VK_INSTANCE_ATTACHMENT_SAMPLES;
	limits->sampledImageStencilSampleCounts = XE_VK_INSTANCE_ATTACHMENT_SAMPLES;
	limits->storageImageSampleCounts = VK_SAMPLE_COUNT_1_BIT;
	limits->maxSampleMaskWords = 1U;

	/*
	 * Clipping, queue priorities, points and lines: a point's width is the
	 * setup's U8.3, clamped by 3DSTATE_CLIP to 0.125 .. 255.875.
	 */
	limits->maxClipDistances = 8U;
	limits->maxCullDistances = 8U;
	limits->maxCombinedClipAndCullDistances = 8U;
	limits->discreteQueuePriorities = 2U;
	xe_instance_set_float(&limits->pointSizeRange[0], XE_VK_F32_EIGHTH);
	xe_instance_set_float(&limits->pointSizeRange[1], XE_VK_F32_255_875);
	xe_instance_set_float(&limits->pointSizeGranularity, XE_VK_F32_EIGHTH);
	xe_instance_set_float(&limits->lineWidthRange[0], XE_VK_F32_ONE);
	xe_instance_set_float(&limits->lineWidthRange[1], XE_VK_F32_ONE);
	limits->strictLines = VK_FALSE;
	limits->standardSampleLocations = VK_TRUE;

	/* Copy and coherence granularities. */
	limits->optimalBufferCopyOffsetAlignment = 64U;
	limits->optimalBufferCopyRowPitchAlignment = 64U;
	limits->nonCoherentAtomSize = 64U;
}

/*
 * vkGetPhysicalDeviceFeatures: [physical][present] -> [present][VkPhysicalDeviceFeatures].
 * The optional features claimed are vertexPipelineStoresAndAtomics and
 * fragmentStoresAndAtomics (a vertex or fragment shader stores to, loads
 * from and changes atomically words of storage buffers, with the same A64
 * messages as a compute shader), logicOp (the blend's logic operation),
 * shaderInt16 (16-bit integers carried in 32-bit values), geometryShader
 * (the geometry stage) and shaderTessellationAndGeometryPointSize (its
 * point size), largePoints
 * (points wider than one pixel, up to 255.875), independentBlend (an
 * equation for each colour attachment), dualSrcBlend (a fragment shader's
 * second colour), depthClamp and depthBiasClamp (3DSTATE_RASTER),
 * fillModeNonSolid (polygons outlined or dotted), alphaToOne,
 * multiDrawIndirect and drawIndirectFirstInstance (each indirect draw loads
 * its record when it runs), imageCubeArray (a cube array view's surface),
 * samplerAnisotropy (the sampler's anisotropic filter, up to 16) and
 * occlusionQueryPrecise (the depth count is exact).
 */
static int
xe_instance_features(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkPhysicalDeviceFeatures *features;

	/* Skips the physical device and the present word. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* The record of the device's features. */
	features = xe_instance_feature_record(session, reader);
	if (features == NULL)
		return ENOMEM;

	/* Replies the present word and the record. */
	drv_i915_wire_reply_u64(reply, 1U);
	i915_vkc_enc_VkPhysicalDeviceFeatures(reply, features);

	/* Succeeded: the features are reported. */
	return 0;
}

/*
 * vkGetPhysicalDeviceFeatures2 with the Vulkan 1.1 features chained:
 * [physical device][output chain] -> [present][chain][1.1 fields]
 * [VkPhysicalDeviceFeatures].
 */
static int
xe_instance_features2(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct i915_vkc_core11 core11;
	struct i915_vkc_core12 core12;
	VkPhysicalDeviceFeatures *features;
	int form;
	int error;

	/* The physical device, then the output chain of the 1.1 or 1.2 feature structures. */
	(void)drv_i915_wire_read_u64(reader);
	error = i915_vkc_read_features2(reader, &form);
	if (error != 0) {
		reader->error = 1;
		return error;
	}

	/* The record of the device's features. */
	features = xe_instance_feature_record(session, reader);
	if (features == NULL)
		return ENOMEM;

	/* The 1.1 or 1.2 features, then the record. */
	if (form == I915_VKC_FEATURES2_CORE12) {
		xe_instance_core12(&core12);
		i915_vkc_reply_core12_features(reply, &core12);
	} else {
		xe_instance_core11(&core11);
		i915_vkc_reply_core11_features(reply, &core11);
	}
	i915_vkc_enc_VkPhysicalDeviceFeatures(reply, features);

	/* Succeeded: the features are reported. */
	return 0;
}

/* Makes the record of the device's core features in the command's arena; NULL when it has no room. */
static VkPhysicalDeviceFeatures *
xe_instance_feature_record(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader)
{
	VkPhysicalDeviceFeatures *features;

	/* Takes a zeroed record from the arena: every feature is off but the ones named below. */
	features = i915_vkc_array(reader, &session->arena, 1U, sizeof(*features));
	if (features == NULL)
		return NULL;
	features->vertexPipelineStoresAndAtomics = VK_TRUE;
	features->fragmentStoresAndAtomics = VK_TRUE;
	features->logicOp = VK_TRUE;
	features->shaderInt16 = VK_TRUE;
	features->geometryShader = VK_TRUE;
	features->shaderTessellationAndGeometryPointSize = VK_TRUE;
	features->largePoints = VK_TRUE;
	features->independentBlend = VK_TRUE;
	features->dualSrcBlend = VK_TRUE;
	features->depthClamp = VK_TRUE;
	features->depthBiasClamp = VK_TRUE;
	features->fillModeNonSolid = VK_TRUE;
	features->alphaToOne = VK_TRUE;
	features->multiDrawIndirect = VK_TRUE;
	features->drawIndirectFirstInstance = VK_TRUE;
	features->imageCubeArray = VK_TRUE;
	features->samplerAnisotropy = VK_TRUE;
	features->occlusionQueryPrecise = VK_TRUE;

	/* Succeeded: the record lives until the command returns. */
	return features;
}

/*
 * vkGetPhysicalDeviceMemoryProperties: [physical][present][type extent][heap extent]
 * -> [present][VkPhysicalDeviceMemoryProperties].
 */
static int
xe_instance_memory_properties(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkPhysicalDeviceMemoryProperties *memory;

	/* Skips the physical device, the present word and the two extents. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Takes the zeroed record from the arena. */
	memory = i915_vkc_array(reader, &session->arena, 1U, sizeof(*memory));
	if (memory == NULL)
		return ENOMEM;

	/*
	 * Describes the two types: the GPU shares the system's memory, so both
	 * are device-local and host-coherent; the first is cached on the CPU
	 * (the GPU snoops it), the second uncached (the GPU does not).
	 */
	memory->memoryTypeCount = XE_GFX_MEMORY_TYPES;
	memory->memoryTypes[XE_GFX_MEMORY_CACHED].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
		VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
	memory->memoryTypes[XE_GFX_MEMORY_CACHED].heapIndex = 0U;
	memory->memoryTypes[XE_GFX_MEMORY_WRITE_COMBINE].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	memory->memoryTypes[XE_GFX_MEMORY_WRITE_COMBINE].heapIndex = 0U;

	/* Describes one heap of the budget the GPU's share of the system's memory is given. */
	memory->memoryHeapCount = 1U;
	memory->memoryHeaps[0].size = xe_instance_heap_bytes();
	memory->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;

	/* Replies the present word and the record. */
	drv_i915_wire_reply_u64(reply, 1U);
	i915_vkc_enc_VkPhysicalDeviceMemoryProperties(reply, memory);

	/* Succeeded: the memory properties are reported. */
	return 0;
}

/* The bytes of the memory heap: half of the system's memory, never less than XE_VK_HEAP_BYTES. */
static VkDeviceSize
xe_instance_heap_bytes(void)
{
	struct kern_memstat memory;
	VkDeviceSize bytes;

	/* Half of the memory of the machine, which the GPU shares with the CPU. */
	kern_memstat(&memory);
	bytes = (VkDeviceSize)(memory.physical_total / 2U);
	if (bytes < XE_VK_HEAP_BYTES)
		bytes = XE_VK_HEAP_BYTES;

	/* The budget. */
	return bytes;
}

/*
 * vkGetPhysicalDeviceQueueFamilyProperties: [physical][present][count][array count]
 * -> [present][count][array count][families].
 */
static int
xe_instance_queue_families(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkQueueFamilyProperties family;
	VkQueueFamilyProperties video;
	uint64_t array_count;
	uint32_t count;

	/* Skips the physical device, the present word and the count, and reads the array count. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	array_count = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* A device that offers video decode has its video family after the graphics one. */
	count = 1U;
	if (session->vk->video != 0)
		count = 2U;

	/* An array longer than the families is malformed. */
	if (array_count > count)
		return EINVAL;

	/* Describes one family of one queue: graphics, with the compute and transfer it implies, on the render engine. */
	kern_memset(&family, 0, sizeof(family));
	family.queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
	family.queueCount = 1U;
	family.minImageTransferGranularity.width = 1U;
	family.minImageTransferGranularity.height = 1U;
	family.minImageTransferGranularity.depth = 1U;

	/*
	 * Its timestamps (vkCmdWriteTimestamp) count in the command streamer's
	 * 36-bit timestamp, when its rate is known.
	 *
	 * Values referenced: Mesa 25.0.7 src/intel/vulkan/anv_physical_device.c
	 * (timestampValidBits of the render queue families).
	 */
	if (session->vk->xe->gts[XE_GT_PRIMARY].timestamp_hz != 0U)
		family.timestampValidBits = 36U;

	/*
	 * Describes the video family: one queue of video decode and encode on
	 * the media GT's first video engine, with no timestamps and no image
	 * transfer.
	 */
	kern_memset(&video, 0, sizeof(video));
	video.queueFlags = VK_QUEUE_VIDEO_DECODE_BIT_KHR | VK_QUEUE_VIDEO_ENCODE_BIT_KHR;
	video.queueCount = 1U;

	/* Replies the present word, the count and as many families as the array holds. */
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u32(reply, count);
	drv_i915_wire_reply_u64(reply, array_count);
	if (array_count >= 1U)
		i915_vkc_enc_VkQueueFamilyProperties(reply, &family);
	if (array_count >= 2U)
		i915_vkc_enc_VkQueueFamilyProperties(reply, &video);

	/* Succeeded: the queue family is reported. */
	return 0;
}

/*
 * Reports what the executor does with a format: render to it, sample it,
 * copy it; on a device with video decode, decode into NV12.
 */
static void
xe_instance_format_features(
	uint32_t format,
	int video,
	VkFormatProperties *properties)
{
	uint32_t surface_format;
	uint32_t texel_bytes;
	uint32_t storage;
	int supported;
	int error;

	/* A format not listed below has no feature. */
	kern_memset(properties, 0, sizeof(*properties));

	/*
	 * XXX: the formats the executor lays out (vk-image.c); nothing else is
	 * claimed.  Every colour image is linear, so both tilings have the same
	 * features.  D24_UNORM_S8_UINT and X8_D24_UNORM_PACK32 are not claimed:
	 * D32_SFLOAT_S8_UINT is the depth and stencil format (the hardware keeps the
	 * stencil in a plane of its own either way).
	 */
	switch (format) {
	case VK_FORMAT_G8_B8R8_2PLANE_420_UNORM:
		/*
		 * Decode output and reference pictures in Tile4, copied to and from
		 * buffers; and linear images for the GPU's NV12 input.  The planes
		 * are sampled through views of their own R8 and R8G8 formats, so the
		 * format itself is not a sampled image.
		 */
		if (video != 0) {
			properties->optimalTilingFeatures = VK_FORMAT_FEATURE_VIDEO_DECODE_OUTPUT_BIT_KHR |
				VK_FORMAT_FEATURE_VIDEO_DECODE_DPB_BIT_KHR |
				VK_FORMAT_FEATURE_VIDEO_ENCODE_INPUT_BIT_KHR |
				VK_FORMAT_FEATURE_VIDEO_ENCODE_DPB_BIT_KHR |
				VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
				VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
			properties->linearTilingFeatures = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
				VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
				VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
		}
		break;
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_B8G8R8A8_UNORM:
	case VK_FORMAT_R8G8B8A8_SRGB:
	case VK_FORMAT_B8G8R8A8_SRGB:
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_R8_UNORM:
	case VK_FORMAT_R8G8_UNORM:
	case VK_FORMAT_R16G16B16A16_SFLOAT:
	case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
		/*
		 * Colour targets that blend, sampled images read nearest or linear
		 * (between texels and between mip levels), and GPU rectangle copies
		 * and blits, a linear blit included.
		 */
		properties->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
			VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
			VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
			VK_FORMAT_FEATURE_BLIT_SRC_BIT |
			VK_FORMAT_FEATURE_BLIT_DST_BIT;
		properties->linearTilingFeatures = properties->optimalTilingFeatures;
		break;
	case VK_FORMAT_R16_UNORM:
	case VK_FORMAT_R16_SNORM:
	case VK_FORMAT_R16_SFLOAT:
	case VK_FORMAT_R16G16_UNORM:
	case VK_FORMAT_R16G16_SNORM:
	case VK_FORMAT_R16G16_SFLOAT:
	case VK_FORMAT_R16G16B16A16_UNORM:
	case VK_FORMAT_R16G16B16A16_SNORM:
	case VK_FORMAT_R8_SNORM:
	case VK_FORMAT_R8G8_SNORM:
	case VK_FORMAT_R8G8B8A8_SNORM:
	case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
	case VK_FORMAT_R32G32_SFLOAT:
	case VK_FORMAT_R32G32B32A32_SFLOAT:
		/*
		 * The 16-bit, 32-bit float, signed normalized and packed colours:
		 * targets that blend, sampled images read nearest or linear, copied
		 * bit for bit and blitted.
		 *
		 * Values referenced: Mesa 25.0.7 src/intel/isl/isl_format.c
		 * (format_info: R32G32B32A32_FLOAT and R32G32_FLOAT filter from
		 * the fifth generation on).
		 */
		properties->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
			VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
			VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
			VK_FORMAT_FEATURE_BLIT_SRC_BIT |
			VK_FORMAT_FEATURE_BLIT_DST_BIT;
		properties->linearTilingFeatures = properties->optimalTilingFeatures;
		break;
	case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
		/* A shared exponent colour, which the sampler reads (filtered) and the render path does not write. */
		properties->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
			VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
			VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
		properties->linearTilingFeatures = properties->optimalTilingFeatures;
		break;
	case VK_FORMAT_R8_UINT:
	case VK_FORMAT_R8_SINT:
	case VK_FORMAT_R8G8_UINT:
	case VK_FORMAT_R8G8_SINT:
	case VK_FORMAT_R16_UINT:
	case VK_FORMAT_R16_SINT:
	case VK_FORMAT_R16G16_UINT:
	case VK_FORMAT_R16G16_SINT:
	case VK_FORMAT_R16G16B16A16_UINT:
	case VK_FORMAT_R16G16B16A16_SINT:
	case VK_FORMAT_R32G32_UINT:
	case VK_FORMAT_R32G32_SINT:
	case VK_FORMAT_R32G32B32A32_UINT:
	case VK_FORMAT_R32G32B32A32_SINT:
	case VK_FORMAT_A2B10G10R10_UINT_PACK32:
	case VK_FORMAT_R8G8B8A8_UINT:
	case VK_FORMAT_R8G8B8A8_SINT:
	case VK_FORMAT_R32_UINT:
	case VK_FORMAT_R32_SINT:
		/* Integer colour targets and sampled images, read nearest, copied bit for bit (no blit, which filters). */
		properties->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
			VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
			VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
		properties->linearTilingFeatures = properties->optimalTilingFeatures;
		break;
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
	case VK_FORMAT_S8_UINT:
		/*
		 * A depth and stencil, or a stencil, target whose planes are copied
		 * to and from buffers; the depth plane may be sampled (Y-tiled,
		 * optimal only).
		 */
		properties->optimalTilingFeatures = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
			VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
			VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
		if (format == VK_FORMAT_D32_SFLOAT_S8_UINT)
			properties->optimalTilingFeatures |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
		break;
	case VK_FORMAT_D32_SFLOAT:
	case VK_FORMAT_D16_UNORM:
		/*
		 * A depth target, which may also be sampled (and compared against)
		 * and copied to and from buffers; Y-tiled, so optimal only.
		 */
		properties->optimalTilingFeatures = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
			VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
			VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
		break;
	default:
		break;
	}

	/*
	 * The formats Vulkan requires storage images of are storage images:
	 * the shaders read and write them as buffers of their linear texels
	 * (DRV_GPU_SPIRV_FEATURE_LOWER_STORAGE_IMAGES), with atomics on the
	 * 32-bit integers of one channel.
	 */
	storage = xe_instance_storage_features(format);
	properties->optimalTilingFeatures |= storage;
	properties->linearTilingFeatures |= storage;

	/*
	 * A format the vertex fetcher reads may be a vertex buffer's.  Without
	 * the feature a client copies the vertices out of its own bytes, which
	 * miss what the device wrote into the buffer (transform feedback).
	 */
	supported = drv_xe_gfx_vertex_format_supported(format);
	if (supported != 0)
		properties->bufferFeatures |= VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT;

	/* A format the sampler reads from a buffer may be a uniform texel buffer's (a GL buffer texture). */
	error = drv_xe_gfx_texel_buffer_format(format, &surface_format, &texel_bytes);
	if (error == 0)
		properties->bufferFeatures |= VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
}

/*
 * Reports the storage image features of a format: the sixteen formats
 * Vulkan requires storage images of (Required Format Support, the 4-byte,
 * 16-bit and 32-bit tables), with atomics for R32_UINT and R32_SINT; none
 * for any other.
 */
static uint32_t
xe_instance_storage_features(
	uint32_t format)
{
	/* By the format. */
	switch (format) {
	case VK_FORMAT_R32_UINT:
	case VK_FORMAT_R32_SINT:
		/* A storage image of atomics. */
		return VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT;
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_R8G8B8A8_SNORM:
	case VK_FORMAT_R8G8B8A8_UINT:
	case VK_FORMAT_R8G8B8A8_SINT:
	case VK_FORMAT_R16G16B16A16_UINT:
	case VK_FORMAT_R16G16B16A16_SINT:
	case VK_FORMAT_R16G16B16A16_SFLOAT:
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_R32G32_UINT:
	case VK_FORMAT_R32G32_SINT:
	case VK_FORMAT_R32G32_SFLOAT:
	case VK_FORMAT_R32G32B32A32_UINT:
	case VK_FORMAT_R32G32B32A32_SINT:
	case VK_FORMAT_R32G32B32A32_SFLOAT:
		/* A storage image. */
		return VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
	default:
		break;
	}

	/* Not a storage image. */
	return 0U;
}

/*
 * Reports the format features an image usage needs: sampling, rendering and
 * copying each need their own.  A storage image needs the storage feature.
 * XXX: an input or transient attachment is not mapped to a feature.
 */
static uint32_t
xe_instance_usage_features(
	uint32_t usage)
{
	uint32_t required;

	/* A copy out of the image needs the transfer source feature. */
	required = 0U;
	if ((usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0U)
		required |= VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;

	/* A copy into the image needs the transfer destination feature. */
	if ((usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0U)
		required |= VK_FORMAT_FEATURE_TRANSFER_DST_BIT;

	/* Sampling needs the sampled image feature. */
	if ((usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0U)
		required |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;

	/* A storage image needs the storage feature. */
	if ((usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0U)
		required |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;

	/* Rendering colour into the image needs the colour attachment feature. */
	if ((usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0U)
		required |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;

	/* Rendering depth into the image needs the depth attachment feature. */
	if ((usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0U)
		required |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;

	/* Succeeded: the features the usage needs. */
	return required;
}

/* vkGetPhysicalDeviceFormatProperties: [physical][format][present] -> [present][VkFormatProperties]. */
static int
xe_instance_format_properties(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkFormatProperties properties;
	uint32_t format;

	/* Skips the physical device and the present word, and reads the format. */
	(void)drv_i915_wire_read_u64(reader);
	format = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Looks the format up and replies the present word and the record. */
	xe_instance_format_features(format, session->vk->video, &properties);
	drv_i915_wire_reply_u64(reply, 1U);
	i915_vkc_enc_VkFormatProperties(reply, &properties);

	/* Succeeded: the format's features are reported. */
	return 0;
}

/*
 * vkGetPhysicalDeviceImageFormatProperties: [physical][format][type][tiling][usage][flags][present]
 * -> [result][present][VkImageFormatProperties].
 */
static int
xe_instance_image_format_properties(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkImageFormatProperties image;
	VkFormatProperties properties;
	uint32_t format;
	uint32_t type;
	uint32_t tiling;
	uint32_t usage;
	uint32_t features;
	uint32_t required;
	uint32_t flags;
	int depth;

	/* Reads the format, the type, the tiling, the usage and the create flags. */
	(void)drv_i915_wire_read_u64(reader);
	format = drv_i915_wire_read_u32(reader);
	type = drv_i915_wire_read_u32(reader);
	tiling = drv_i915_wire_read_u32(reader);
	usage = drv_i915_wire_read_u32(reader);
	flags = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Looks the format up and takes the features of the tiling asked about. */
	xe_instance_format_features(format, session->vk->video, &properties);
	kern_memset(&image, 0, sizeof(image));
	features = properties.optimalTilingFeatures;
	if (tiling == VK_IMAGE_TILING_LINEAR)
		features = properties.linearTilingFeatures;

	/*
	 * An NV12 picture of the video decoder has its own limits.  XXX: the
	 * create flags are not consulted here; image creation refuses flags
	 * other than mutable format and extended usage, which a query cannot
	 * say.
	 */
	if (format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) {
		xe_instance_video_image_properties(type, tiling, usage, features, reply);
		return 0;
	}

	/* Finds the features the usage needs; a usage the executor never implements needs a feature no format has. */
	required = xe_instance_usage_features(usage);

	/*
	 * A format without features in that tiling, an image that is not 1D, 2D
	 * or 3D (a depth image 2D) and a usage the features do not cover reply
	 * VK_ERROR_FORMAT_NOT_SUPPORTED.  XXX: the create flags are consulted
	 * only for the sample counts; a cube compatible image is otherwise a
	 * 2D one.
	 */
	depth = 0;
	if (format == VK_FORMAT_D32_SFLOAT || format == VK_FORMAT_D16_UNORM ||
	    format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_S8_UINT)
		depth = 1;
	if (features == 0U ||
	    (type != VK_IMAGE_TYPE_1D && type != VK_IMAGE_TYPE_2D && type != VK_IMAGE_TYPE_3D) ||
	    (depth != 0 && type != VK_IMAGE_TYPE_2D) ||
	    (features & required) != required) {
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_FORMAT_NOT_SUPPORTED);
		drv_i915_wire_reply_u64(reply, 1U);
		i915_vkc_enc_VkImageFormatProperties(reply, &image);
		return 0;
	}

	/*
	 * Describes an image of one sample (vk-image.c): a 1D image is one texel
	 * high, a 3D one up to 2048 deep with one layer, the others up to 2048
	 * layers; a colour image has its levels down to one texel (15 for
	 * 16384), a depth image one level and one layer.
	 */
	image.maxExtent.width = 16384U;
	image.maxExtent.height = 16384U;
	if (type == VK_IMAGE_TYPE_1D)
		image.maxExtent.height = 1U;
	image.maxExtent.depth = 1U;
	if (type == VK_IMAGE_TYPE_3D)
		image.maxExtent.depth = 2048U;
	image.maxMipLevels = 15U;
	image.maxArrayLayers = 2048U;
	if (type == VK_IMAGE_TYPE_3D)
		image.maxArrayLayers = 1U;
	if (depth != 0)
		image.maxMipLevels = 1U;

	/*
	 * One sample; two or four for an optimal 2D image that is rendered to
	 * and not stored, nor cube compatible, which is laid out in Tile64 and
	 * may also be sampled (texelFetch of a sampler2DMS is the sampler's
	 * multisample fetch); a resource of up to 1 GiB.
	 */
	image.sampleCounts = VK_SAMPLE_COUNT_1_BIT;
	if (type == VK_IMAGE_TYPE_2D &&
	    tiling == VK_IMAGE_TILING_OPTIMAL &&
	    (usage & VK_IMAGE_USAGE_STORAGE_BIT) == 0U &&
	    (flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) == 0U &&
	    (features & (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) != 0U)
		image.sampleCounts = XE_VK_INSTANCE_ATTACHMENT_SAMPLES;
	image.maxResourceSize = 1ULL << 30;

	/* Replies VK_SUCCESS, the present word and the record. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	i915_vkc_enc_VkImageFormatProperties(reply, &image);

	/* Succeeded: the image format's properties are reported. */
	return 0;
}

/*
 * Replies the properties of an NV12 image: a 2D picture in Tile4 (or linear
 * rows) of one level, one layer and one sample, at most 4096 a side, used
 * only as the uses of its tiling list.  The uses are the ones image creation
 * takes.
 */
static void
xe_instance_video_image_properties(
	uint32_t type,
	uint32_t tiling,
	uint32_t usage,
	uint32_t features,
	struct i915_wire_writer *reply)
{
	VkImageFormatProperties image;
	uint32_t video_usage;

	/* The uses each tiling has. */
	kern_memset(&image, 0, sizeof(image));
	if (tiling == VK_IMAGE_TILING_LINEAR) {
		video_usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
			      VK_IMAGE_USAGE_TRANSFER_DST_BIT |
			      VK_IMAGE_USAGE_STORAGE_BIT |
			      VK_IMAGE_USAGE_SAMPLED_BIT;
	} else {
		video_usage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
			      VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |
			      VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR |
			      VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR |
			      VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
			      VK_IMAGE_USAGE_TRANSFER_DST_BIT |
			      VK_IMAGE_USAGE_SAMPLED_BIT;
	}

	/* Refuses a device without video (no features), another type or tiling, and another usage. */
	if (features == 0U ||
	    type != VK_IMAGE_TYPE_2D ||
	    (tiling != VK_IMAGE_TILING_OPTIMAL && tiling != VK_IMAGE_TILING_LINEAR) ||
	    usage == 0U ||
	    (usage & ~video_usage) != 0U) {
		drv_i915_wire_reply_u32(reply, (uint32_t)VK_ERROR_FORMAT_NOT_SUPPORTED);
		drv_i915_wire_reply_u64(reply, 1U);
		i915_vkc_enc_VkImageFormatProperties(reply, &image);
		return;
	}

	/* One picture of one sample, at most 4096 a side, within 1 GiB. */
	image.maxExtent.width = 4096U;
	image.maxExtent.height = 4096U;
	image.maxExtent.depth = 1U;
	image.maxMipLevels = 1U;
	image.maxArrayLayers = 1U;
	image.sampleCounts = VK_SAMPLE_COUNT_1_BIT;
	image.maxResourceSize = 1ULL << 30;

	/* Replies VK_SUCCESS, the present word and the record. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	i915_vkc_enc_VkImageFormatProperties(reply, &image);
}

/* vkCreateDevice: [physical][present][VkDeviceCreateInfo][allocator][present][id] -> [result][present][id]. */
static int
xe_instance_create_device(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct i915_vkc_core11 core11;
	struct i915_vkc_core12 core12;
	VkDeviceCreateInfo info;
	uint64_t present;
	uint64_t identity;
	int error;

	/* Skips the physical device and decodes the create info when it is present; only its 1.1 and 1.2 features are checked. */
	kern_memset(&info, 0, sizeof(info));
	(void)drv_i915_wire_read_u64(reader);
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U)
		i915_vkc_dec_VkDeviceCreateInfo(reader, &session->arena, &info);

	/* Skips pAllocator and the pDevice present word, and reads the identity. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Refuses a Vulkan 1.1 or 1.2 feature the device does not report (libvulkan refuses it first). */
	xe_instance_core11(&core11);
	error = i915_vkc_core11_check_device(&info, &core11);
	if (error != 0)
		return error;
	xe_instance_core12(&core12);
	error = i915_vkc_core12_check_device(&info, &core12);
	if (error != 0)
		return error;

	/* Remembers that the device exists. */
	error = drv_xe_vk_object_insert(session, XE_VK_OBJ_DEVICE, identity, &xe_instance_token);
	if (error != 0)
		return error;

	/* Replies VK_SUCCESS and the identity. */
	drv_i915_wire_reply_u32(reply, 0U);
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u64(reply, identity);

	/* Succeeded: the device is known. */
	return 0;
}

/*
 * Reports the queue family of a queue: 1 for a queue of the video decode
 * family, 0 for any other identity, a queue of the graphics family or one
 * the executor does not know (a submission then runs as before).
 */
uint32_t
drv_xe_vk_queue_family(
	struct xe_vk_session *session,
	uint64_t identity)
{
	void *token;

	/* The token the queue was recorded with tells its family. */
	token = drv_xe_vk_object_lookup(session, XE_VK_OBJ_QUEUE, identity);
	if (token == &xe_instance_video_queue_token)
		return 1U;

	/* Every other queue is of the graphics family. */
	return 0U;
}

/*
 * vkGetDeviceQueue2 as device.c sends it: [device][present][sType DEVICE_QUEUE_INFO_2]
 * [pNext present][sType of the timeline record][pNext = 0][timeline index][flags][family]
 * [index][present][id] -> [present][id].  The command has no result.
 */
static int
xe_instance_get_device_queue2(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	uint64_t identity;
	uint32_t family;
	void *token;

	/*
	 * Skips the device, the queue info and its chained timeline record up
	 * to the family, reads the family, skips the queue index and the
	 * present word, and reads the identity.  Every timeline is served on
	 * the render engine, where the streams run to their end in order, so
	 * the timeline index needs no check.
	 */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	family = drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u32(reader);
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* The family is the graphics family, or the video family of a device that offers it. */
	token = &xe_instance_token;
	if (family == 1U && session->vk->video != 0)
		token = &xe_instance_video_queue_token;
	else if (family != 0U)
		return EINVAL;

	/* Remembers the queue; a failure to remember it is not reported, and the reply is the same. */
	(void)drv_xe_vk_object_insert(session, XE_VK_OBJ_QUEUE, identity, token);

	/* Replies the present word and the identity. */
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u64(reply, identity);

	/* Succeeded: the queue is known. */
	return 0;
}

/* vkDestroyInstance and vkDestroyDevice: [handle][allocator], no reply body. */
static int
xe_instance_destroy(
	struct xe_vk_session *session,
	enum xe_vk_object_kind kind,
	struct i915_wire_reader *reader)
{
	uint64_t identity;

	/* Reads the identity and skips pAllocator. */
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Forgets the object; the token it named is not freed. */
	drv_xe_vk_object_remove(session, kind, identity);

	/* Succeeded: the identity is forgotten. */
	return 0;
}

/* vkQueueWaitIdle and vkDeviceWaitIdle: [handle] -> [result]. */
static int
xe_instance_wait_idle(
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	/* Skips the queue or device. */
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/*
	 * Replies VK_SUCCESS: every stream's work has finished on the GPU when
	 * its execution returns, and this command travels the same ordered
	 * streams, so by the time it is decoded the queue is idle.
	 */
	drv_i915_wire_reply_u32(reply, 0U);

	/* Succeeded: the queue is idle. */
	return 0;
}

/* Fills a float field by its bits: this translation unit never touches an FP register. */
static void
xe_instance_set_float(
	float *destination,
	uint32_t bits)
{
	/* Stores the bits unchanged. */
	kern_memcpy(destination, &bits, sizeof(bits));
}
