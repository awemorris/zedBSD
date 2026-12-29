/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for libOpenCL runtime and SPIR-V frontend under ASan and UBSan:
 *  1. binary container format/bounds validation and clSetKernelArg overflow guard;
 *  2. event lifetime retaining its command queue across clReleaseCommandQueue;
 *  3. clBuildProgram refusal while kernel objects are attached to the program;
 *  4. 64-bit signed integer to float32 conversion;
 *  5. work-group X-axis splitting preserving get_global_offset and get_group_id;
 *  6. safe handling of a failed second vkEnumeratePhysicalDevices call;
 *  7. EMBEDDED_PROFILE reporting on platform and device queries;
 *  8. OpenCL.std fma refusal, mad acceptance, and 16-byte float3 argument size.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <CL/opencl.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_zedbsd.h>

#include "drivers/gpu/compiler/ir.h"
#include "userland/desktop/libopencl/api/ocl-internal.h"
#include "userland/desktop/libopencl/front/ocl-front.h"
#include <uapi/errno.h>

/* Capacity of SPIR-V builder word array, mock dispatch recorder, and OpenCL.std op numbers. */
#define SPV_MAX_WORDS		512U
#define MOCK_DISPATCH_MAX	64U
#define EVAL_MEM_WORDS		256U
#define EVAL_MAX_VALUES		512U
#define TEST_OCL_STD_FMA	26U
#define TEST_OCL_STD_MAD	42U

/* Builder buffer for small test SPIR-V modules. */
struct spv_buf {
	uint32_t words[SPV_MAX_WORDS];
	size_t count;
};

/* Stand-in Vulkan buffer backing mock memory operations. */
struct mock_buf {
	size_t size;
	uint8_t *data;
};

/* Snapshot of one recorded vkCmdDispatchNativeZEDBSD call. */
struct mock_dispatch {
	uint32_t groups[3];
	uint32_t local[3];
	uint32_t push_bytes;
	uint8_t push[OCL_MAX_PUSH_BYTES];
};

/* Count of assertions run and failed. */
static int g_checks;
static int g_failures;

/* Mock Vulkan state shared across tests in this process. */
static struct mock_dispatch g_dispatches[MOCK_DISPATCH_MAX];
static uint32_t g_dispatch_count;
static int g_mock_fail_second_enum;
static int g_mock_null_phys_seen;
static int g_mock_fail_create_buf_lost;
static uint32_t g_mock_flush_count;
static uint32_t g_mock_invalidate_count;

static void check_cond(const char *name, int ok);
static void put_le32(uint8_t *dst, uint32_t value);
static uint32_t get_le32(const uint8_t *src);
static void spv_emit(struct spv_buf *buf, uint32_t word);
static void spv_op(struct spv_buf *buf, uint32_t code, uint32_t wc);
static void build_noop_spv(struct spv_buf *buf);
static void build_s64_to_f32_spv(struct spv_buf *buf);
static void build_split_builtins_spv(struct spv_buf *buf);
static void build_float3_ext_spv(struct spv_buf *buf, uint32_t ext_op);
static int eval_scalar_ir(const struct drv_gpu_shader_ir *ir, const uint8_t *push, uint32_t push_bytes, uint32_t wgx, uint32_t lidx, uint32_t *mem_words, uint32_t mem_base);
static void test_device_enum_failure_child(void);
static void test_profile_queries(cl_platform_id plat, cl_device_id dev);
static void test_binary_validation_and_arg_overflow(cl_context ctx, cl_device_id dev, cl_program valid_prog);
static void test_event_retains_queue(cl_context ctx, cl_device_id dev, cl_program prog);
static void test_build_refused_with_live_kernel(cl_device_id dev, cl_program prog);
static void test_s64_to_f32_conversion(void);
static void test_group_split_offsets(cl_context ctx, cl_device_id dev);
static void test_fma_mad_and_float3_arg(cl_context ctx, cl_device_id dev);
static void test_recommended_fixes(cl_platform_id plat, cl_device_id dev, cl_context ctx, cl_program prog);

/* Mock Vulkan native properties query (16 KiB shared memory, 32-bit GSI1). */
static VkResult VKAPI_CALL
mock_get_native_props(
	VkPhysicalDevice phys,
	VkPhysicalDeviceNativeComputePropertiesZEDBSD *props)
{
	(void)phys;
	memset(props, 0, sizeof(*props));
	props->sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NATIVE_COMPUTE_PROPERTIES_ZEDBSD;
	props->properties.version = GPU_NATIVE_VERSION;
	props->properties.isa_family = GPU_NATIVE_ISA_GSI1;
	props->properties.isa_version = 1U;
	props->properties.abi_version = 1U;
	props->properties.address_bits = 32U;
	props->properties.lane_widths = 32U;
	props->properties.hardware_lanes = 32U;
	props->properties.max_push_bytes = 1024U;
	props->properties.max_code_bytes = 65536U;
	props->properties.max_registers = 63U;
	props->properties.max_shared_bytes = 16384U;
	props->properties.max_local_size[0] = 256U;
	props->properties.max_local_size[1] = 256U;
	props->properties.max_local_size[2] = 64U;
	props->properties.max_local_invocations = 256U;
	props->properties.max_group_count[0] = 65535U;
	props->properties.max_group_count[1] = 65535U;
	props->properties.max_group_count[2] = 65535U;
	props->properties.watchdog_ms = 2000U;
	return VK_SUCCESS;
}

/* Mock Vulkan native pipeline creation. */
static VkResult VKAPI_CALL
mock_create_native_pipeline(
	VkDevice dev,
	size_t blob_size,
	const void *blob,
	const VkAllocationCallbacks *alloc,
	VkPipeline *out)
{
	void *handle;

	(void)dev;
	(void)blob_size;
	(void)blob;
	(void)alloc;
	handle = malloc(16U);
	if (handle == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	*out = (VkPipeline)(uintptr_t)handle;
	return VK_SUCCESS;
}

/* Mock Vulkan native dispatch recorder. */
static void VKAPI_CALL
mock_cmd_dispatch_native(
	VkCommandBuffer cb,
	const VkNativeDispatchInfoZEDBSD *info)
{
	struct mock_dispatch *rec;

	(void)cb;
	if (g_dispatch_count >= MOCK_DISPATCH_MAX)
		return;
	rec = &g_dispatches[g_dispatch_count];
	g_dispatch_count++;
	memcpy(rec->groups, info->groupCount, sizeof(rec->groups));
	memcpy(rec->local, info->localSize, sizeof(rec->local));
	rec->push_bytes = info->pushBytes;
	memset(rec->push, 0, sizeof(rec->push));
	if (info->pushBytes <= sizeof(rec->push) && info->pPush != NULL)
		memcpy(rec->push, info->pPush, info->pushBytes);
}

/* Mock Vulkan buffer native address query. */
static VkResult VKAPI_CALL
mock_get_buffer_addr(
	VkDevice dev,
	VkBuffer buffer,
	uint64_t *addr)
{
	uintptr_t raw;

	(void)dev;
	raw = (uintptr_t)buffer;
	*addr = (uint64_t)(0x100000U + (raw & 0xffff0U));
	return VK_SUCCESS;
}

/* Mock Vulkan instance creation. */
VkResult VKAPI_CALL
vkCreateInstance(
	const VkInstanceCreateInfo *ci,
	const VkAllocationCallbacks *alloc,
	VkInstance *out)
{
	(void)ci;
	(void)alloc;
	*out = (VkInstance)(uintptr_t)0x1001U;
	return VK_SUCCESS;
}

/* Mock Vulkan instance destruction. */
void VKAPI_CALL
vkDestroyInstance(
	VkInstance inst,
	const VkAllocationCallbacks *alloc)
{
	(void)inst;
	(void)alloc;
}

/* Mock Vulkan physical device enumeration with optional second-call failure injection. */
VkResult VKAPI_CALL
vkEnumeratePhysicalDevices(
	VkInstance inst,
	uint32_t *count,
	VkPhysicalDevice *devs)
{
	(void)inst;
	if (devs == NULL) {
		*count = 1U;
		return VK_SUCCESS;
	}
	if (g_mock_fail_second_enum != 0)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (*count >= 1U) {
		devs[0] = (VkPhysicalDevice)(uintptr_t)0x2001U;
		*count = 1U;
	}
	return VK_SUCCESS;
}

/* Mock Vulkan device extension enumeration; detects null physical device handles. */
VkResult VKAPI_CALL
vkEnumerateDeviceExtensionProperties(
	VkPhysicalDevice phys,
	const char *layer,
	uint32_t *count,
	VkExtensionProperties *props)
{
	(void)layer;
	if (phys == VK_NULL_HANDLE) {
		g_mock_null_phys_seen = 1;
		*count = 0U;
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	if (props == NULL) {
		*count = 1U;
		return VK_SUCCESS;
	}
	if (*count >= 1U) {
		memset(&props[0], 0, sizeof(props[0]));
		strcpy(props[0].extensionName, VK_ZEDBSD_NATIVE_COMPUTE_EXTENSION_NAME);
		props[0].specVersion = 1U;
		*count = 1U;
	}
	return VK_SUCCESS;
}

/* Mock Vulkan physical device properties. */
void VKAPI_CALL
vkGetPhysicalDeviceProperties(
	VkPhysicalDevice phys,
	VkPhysicalDeviceProperties *props)
{
	(void)phys;
	memset(props, 0, sizeof(*props));
	props->vendorID = 0x1234U;
	strcpy(props->deviceName, "Mock-Native-GPU");
}

/* Mock Vulkan memory properties. */
void VKAPI_CALL
vkGetPhysicalDeviceMemoryProperties(
	VkPhysicalDevice phys,
	VkPhysicalDeviceMemoryProperties *mp)
{
	(void)phys;
	memset(mp, 0, sizeof(*mp));
	mp->memoryHeapCount = 1U;
	mp->memoryHeaps[0].size = 256ULL * 1024ULL * 1024ULL;
	mp->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
	mp->memoryTypeCount = 1U;
	mp->memoryTypes[0].heapIndex = 0U;
	mp->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}

/* Mock Vulkan queue family properties. */
void VKAPI_CALL
vkGetPhysicalDeviceQueueFamilyProperties(
	VkPhysicalDevice phys,
	uint32_t *count,
	VkQueueFamilyProperties *q)
{
	(void)phys;
	if (q == NULL) {
		*count = 1U;
		return;
	}
	if (*count >= 1U) {
		q[0].queueFlags = VK_QUEUE_COMPUTE_BIT;
		q[0].queueCount = 1U;
		*count = 1U;
	}
}

/* Mock Vulkan instance extension dispatch lookup. */
PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(
	VkInstance inst,
	const char *name)
{
	(void)inst;
	if (strcmp(name, "vkGetPhysicalDeviceNativeComputePropertiesZEDBSD") == 0)
		return (PFN_vkVoidFunction)mock_get_native_props;
	return NULL;
}

/* Mock Vulkan device extension dispatch lookup. */
PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(
	VkDevice dev,
	const char *name)
{
	(void)dev;
	if (strcmp(name, "vkCreateNativePipelineZEDBSD") == 0)
		return (PFN_vkVoidFunction)mock_create_native_pipeline;
	if (strcmp(name, "vkCmdDispatchNativeZEDBSD") == 0)
		return (PFN_vkVoidFunction)mock_cmd_dispatch_native;
	if (strcmp(name, "vkGetBufferNativeAddressZEDBSD") == 0)
		return (PFN_vkVoidFunction)mock_get_buffer_addr;
	return NULL;
}

/* Mock Vulkan logical device creation. */
VkResult VKAPI_CALL
vkCreateDevice(
	VkPhysicalDevice phys,
	const VkDeviceCreateInfo *ci,
	const VkAllocationCallbacks *alloc,
	VkDevice *out)
{
	(void)phys;
	(void)ci;
	(void)alloc;
	*out = (VkDevice)(uintptr_t)0x3001U;
	return VK_SUCCESS;
}

/* Mock Vulkan logical device destruction. */
void VKAPI_CALL
vkDestroyDevice(
	VkDevice dev,
	const VkAllocationCallbacks *alloc)
{
	(void)dev;
	(void)alloc;
}

/* Mock Vulkan queue lookup. */
void VKAPI_CALL
vkGetDeviceQueue(
	VkDevice dev,
	uint32_t family,
	uint32_t idx,
	VkQueue *q)
{
	(void)dev;
	(void)family;
	(void)idx;
	*q = (VkQueue)(uintptr_t)0x4001U;
}

/* Mock Vulkan command pool creation. */
VkResult VKAPI_CALL
vkCreateCommandPool(
	VkDevice dev,
	const VkCommandPoolCreateInfo *ci,
	const VkAllocationCallbacks *alloc,
	VkCommandPool *out)
{
	(void)dev;
	(void)ci;
	(void)alloc;
	*out = (VkCommandPool)(uintptr_t)0x5001U;
	return VK_SUCCESS;
}

/* Mock Vulkan command pool destruction. */
void VKAPI_CALL
vkDestroyCommandPool(
	VkDevice dev,
	VkCommandPool pool,
	const VkAllocationCallbacks *alloc)
{
	(void)dev;
	(void)pool;
	(void)alloc;
}

/* Mock Vulkan command buffer allocation. */
VkResult VKAPI_CALL
vkAllocateCommandBuffers(
	VkDevice dev,
	const VkCommandBufferAllocateInfo *ai,
	VkCommandBuffer *cb)
{
	(void)dev;
	(void)ai;
	*cb = (VkCommandBuffer)(uintptr_t)0x6001U;
	return VK_SUCCESS;
}

/* Mock Vulkan command buffer free. */
void VKAPI_CALL
vkFreeCommandBuffers(
	VkDevice dev,
	VkCommandPool pool,
	uint32_t count,
	const VkCommandBuffer *cb)
{
	(void)dev;
	(void)pool;
	(void)count;
	(void)cb;
}

/* Mock Vulkan command buffer begin. */
VkResult VKAPI_CALL
vkBeginCommandBuffer(
	VkCommandBuffer cb,
	const VkCommandBufferBeginInfo *bi)
{
	(void)cb;
	(void)bi;
	return VK_SUCCESS;
}

/* Mock Vulkan command buffer end. */
VkResult VKAPI_CALL
vkEndCommandBuffer(
	VkCommandBuffer cb)
{
	(void)cb;
	return VK_SUCCESS;
}

/* Mock Vulkan command buffer reset. */
VkResult VKAPI_CALL
vkResetCommandBuffer(
	VkCommandBuffer cb,
	VkCommandBufferResetFlags flags)
{
	(void)cb;
	(void)flags;
	return VK_SUCCESS;
}

/* Mock Vulkan fence creation. */
VkResult VKAPI_CALL
vkCreateFence(
	VkDevice dev,
	const VkFenceCreateInfo *ci,
	const VkAllocationCallbacks *alloc,
	VkFence *out)
{
	(void)dev;
	(void)ci;
	(void)alloc;
	*out = (VkFence)(uintptr_t)0x7001U;
	return VK_SUCCESS;
}

/* Mock Vulkan fence destruction. */
void VKAPI_CALL
vkDestroyFence(
	VkDevice dev,
	VkFence fence,
	const VkAllocationCallbacks *alloc)
{
	(void)dev;
	(void)fence;
	(void)alloc;
}

/* Mock Vulkan fence reset. */
VkResult VKAPI_CALL
vkResetFences(
	VkDevice dev,
	uint32_t count,
	const VkFence *fences)
{
	(void)dev;
	(void)count;
	(void)fences;
	return VK_SUCCESS;
}

/* Mock Vulkan fence wait. */
VkResult VKAPI_CALL
vkWaitForFences(
	VkDevice dev,
	uint32_t count,
	const VkFence *fences,
	VkBool32 wait_all,
	uint64_t timeout)
{
	(void)dev;
	(void)count;
	(void)fences;
	(void)wait_all;
	(void)timeout;
	return VK_SUCCESS;
}

/* Mock Vulkan queue submit. */
VkResult VKAPI_CALL
vkQueueSubmit(
	VkQueue q,
	uint32_t count,
	const VkSubmitInfo *si,
	VkFence fence)
{
	(void)q;
	(void)count;
	(void)si;
	(void)fence;
	return VK_SUCCESS;
}

/* Mock Vulkan queue idle wait. */
VkResult VKAPI_CALL
vkQueueWaitIdle(
	VkQueue q)
{
	(void)q;
	return VK_SUCCESS;
}

/* Mock Vulkan buffer creation. */
VkResult VKAPI_CALL
vkCreateBuffer(
	VkDevice dev,
	const VkBufferCreateInfo *ci,
	const VkAllocationCallbacks *alloc,
	VkBuffer *out)
{
	struct mock_buf *mb;

	(void)dev;
	(void)alloc;
	if (g_mock_fail_create_buf_lost != 0)
		return VK_ERROR_DEVICE_LOST;
	mb = calloc(1U, sizeof(*mb));
	if (mb == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	mb->size = (size_t)ci->size;
	mb->data = calloc(1U, mb->size != 0U ? mb->size : 1U);
	if (mb->data == NULL) {
		free(mb);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	*out = (VkBuffer)(uintptr_t)mb;
	return VK_SUCCESS;
}

/* Mock Vulkan buffer destruction. */
void VKAPI_CALL
vkDestroyBuffer(
	VkDevice dev,
	VkBuffer buf,
	const VkAllocationCallbacks *alloc)
{
	struct mock_buf *mb;

	(void)dev;
	(void)alloc;
	mb = (struct mock_buf *)(uintptr_t)buf;
	if (mb != NULL) {
		free(mb->data);
		free(mb);
	}
}

/* Mock Vulkan mapped memory range flush. */
VkResult VKAPI_CALL
vkFlushMappedMemoryRanges(
	VkDevice dev,
	uint32_t count,
	const VkMappedMemoryRange *ranges)
{
	(void)dev;
	(void)ranges;
	g_mock_flush_count += count;
	return VK_SUCCESS;
}

/* Mock Vulkan mapped memory range invalidate. */
VkResult VKAPI_CALL
vkInvalidateMappedMemoryRanges(
	VkDevice dev,
	uint32_t count,
	const VkMappedMemoryRange *ranges)
{
	(void)dev;
	(void)ranges;
	g_mock_invalidate_count += count;
	return VK_SUCCESS;
}

/* Mock Vulkan buffer memory requirements. */
void VKAPI_CALL
vkGetBufferMemoryRequirements(
	VkDevice dev,
	VkBuffer buf,
	VkMemoryRequirements *mr)
{
	struct mock_buf *mb;

	(void)dev;
	mb = (struct mock_buf *)(uintptr_t)buf;
	mr->size = mb->size;
	mr->alignment = 64U;
	mr->memoryTypeBits = 1U;
}

/* Mock Vulkan device memory allocation. */
VkResult VKAPI_CALL
vkAllocateMemory(
	VkDevice dev,
	const VkMemoryAllocateInfo *ai,
	const VkAllocationCallbacks *alloc,
	VkDeviceMemory *out)
{
	void *mem;

	(void)dev;
	(void)alloc;
	mem = calloc(1U, ai->allocationSize != 0U ? (size_t)ai->allocationSize : 1U);
	if (mem == NULL)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	*out = (VkDeviceMemory)(uintptr_t)mem;
	return VK_SUCCESS;
}

/* Mock Vulkan device memory free. */
void VKAPI_CALL
vkFreeMemory(
	VkDevice dev,
	VkDeviceMemory mem,
	const VkAllocationCallbacks *alloc)
{
	(void)dev;
	(void)alloc;
	free((void *)(uintptr_t)mem);
}

/* Mock Vulkan buffer memory binding. */
VkResult VKAPI_CALL
vkBindBufferMemory(
	VkDevice dev,
	VkBuffer buf,
	VkDeviceMemory mem,
	VkDeviceSize offset)
{
	(void)dev;
	(void)buf;
	(void)mem;
	(void)offset;
	return VK_SUCCESS;
}

/* Mock Vulkan device memory map. */
VkResult VKAPI_CALL
vkMapMemory(
	VkDevice dev,
	VkDeviceMemory mem,
	VkDeviceSize offset,
	VkDeviceSize size,
	VkMemoryMapFlags flags,
	void **out)
{
	(void)dev;
	(void)size;
	(void)flags;
	*out = ((uint8_t *)(uintptr_t)mem) + offset;
	return VK_SUCCESS;
}

/* Mock Vulkan device memory unmap. */
void VKAPI_CALL
vkUnmapMemory(
	VkDevice dev,
	VkDeviceMemory mem)
{
	(void)dev;
	(void)mem;
}

/* Mock Vulkan pipeline destruction. */
void VKAPI_CALL
vkDestroyPipeline(
	VkDevice dev,
	VkPipeline pipe,
	const VkAllocationCallbacks *alloc)
{
	(void)dev;
	(void)alloc;
	free((void *)(uintptr_t)pipe);
}

/* Mock Vulkan pipeline bind. */
void VKAPI_CALL
vkCmdBindPipeline(
	VkCommandBuffer cb,
	VkPipelineBindPoint bp,
	VkPipeline pipe)
{
	(void)cb;
	(void)bp;
	(void)pipe;
}

/* Records one assertion outcome. */
static void
check_cond(
	const char *name,
	int ok)
{
	g_checks++;

	/* Prints each assertion result so logs can be audited item by item. */
	if (!ok) {
		printf("FAIL %s\n", name);
		g_failures++;
	} else {
		printf("PASS %s\n", name);
	}
}

/* Writes one 32-bit little-endian word into dst. */
static void
put_le32(
	uint8_t *dst,
	uint32_t value)
{
	dst[0] = (uint8_t)(value & 0xffU);
	dst[1] = (uint8_t)((value >> 8) & 0xffU);
	dst[2] = (uint8_t)((value >> 16) & 0xffU);
	dst[3] = (uint8_t)((value >> 24) & 0xffU);
}

/* Reads one 32-bit little-endian word from src. */
static uint32_t
get_le32(
	const uint8_t *src)
{
	uint32_t v;

	v = (uint32_t)src[0];
	v |= (uint32_t)src[1] << 8;
	v |= (uint32_t)src[2] << 16;
	v |= (uint32_t)src[3] << 24;
	return v;
}

/* Appends one 32-bit word to a SPIR-V module buffer. */
static void
spv_emit(
	struct spv_buf *buf,
	uint32_t word)
{
	buf->words[buf->count] = word;
	buf->count++;
}

/* Appends a SPIR-V opcode word with its word count. */
static void
spv_op(
	struct spv_buf *buf,
	uint32_t code,
	uint32_t wc)
{
	spv_emit(buf, (wc << 16) | code);
}

/* Builds minimal Physical32 OpenCL SPIR-V kernel: k(__global float *out). */
static void
build_noop_spv(
	struct spv_buf *buf)
{
	buf->count = 0U;
	spv_emit(buf, 0x07230203U);
	spv_emit(buf, 0x00010000U);
	spv_emit(buf, 0U);
	spv_emit(buf, 20U);
	spv_emit(buf, 0U);
	spv_op(buf, 17U, 2U);
	spv_emit(buf, 4U);
	spv_op(buf, 17U, 2U);
	spv_emit(buf, 6U);
	spv_op(buf, 14U, 3U);
	spv_emit(buf, 1U);
	spv_emit(buf, 2U);
	spv_op(buf, 15U, 4U);
	spv_emit(buf, 6U);
	spv_emit(buf, 10U);
	spv_emit(buf, 0x0000006bU);
	spv_op(buf, 19U, 2U);
	spv_emit(buf, 1U);
	spv_op(buf, 22U, 3U);
	spv_emit(buf, 2U);
	spv_emit(buf, 32U);
	spv_op(buf, 32U, 4U);
	spv_emit(buf, 3U);
	spv_emit(buf, 5U);
	spv_emit(buf, 2U);
	spv_op(buf, 33U, 4U);
	spv_emit(buf, 4U);
	spv_emit(buf, 1U);
	spv_emit(buf, 3U);
	spv_op(buf, 54U, 5U);
	spv_emit(buf, 1U);
	spv_emit(buf, 10U);
	spv_emit(buf, 0U);
	spv_emit(buf, 4U);
	spv_op(buf, 55U, 3U);
	spv_emit(buf, 3U);
	spv_emit(buf, 11U);
	spv_op(buf, 248U, 2U);
	spv_emit(buf, 12U);
	spv_op(buf, 253U, 1U);
	spv_op(buf, 56U, 1U);
}

/* Builds Physical32 OpenCL SPIR-V kernel: conv(__global long *in, __global float *out). */
static void
build_s64_to_f32_spv(
	struct spv_buf *buf)
{
	buf->count = 0U;
	spv_emit(buf, 0x07230203U);
	spv_emit(buf, 0x00010000U);
	spv_emit(buf, 0U);
	spv_emit(buf, 40U);
	spv_emit(buf, 0U);

	spv_op(buf, 17U, 2U);
	spv_emit(buf, 4U);
	spv_op(buf, 17U, 2U);
	spv_emit(buf, 6U);
	spv_op(buf, 17U, 2U);
	spv_emit(buf, 11U);
	spv_op(buf, 14U, 3U);
	spv_emit(buf, 1U);
	spv_emit(buf, 2U);
	spv_op(buf, 15U, 5U);
	spv_emit(buf, 6U);
	spv_emit(buf, 20U);
	spv_emit(buf, 0x766e6f63U);
	spv_emit(buf, 0U);
	spv_op(buf, 71U, 4U);
	spv_emit(buf, 12U);
	spv_emit(buf, 11U);
	spv_emit(buf, 28U);

	spv_op(buf, 19U, 2U);
	spv_emit(buf, 1U);
	spv_op(buf, 21U, 4U);
	spv_emit(buf, 2U);
	spv_emit(buf, 32U);
	spv_emit(buf, 0U);
	spv_op(buf, 21U, 4U);
	spv_emit(buf, 3U);
	spv_emit(buf, 64U);
	spv_emit(buf, 0U);
	spv_op(buf, 22U, 3U);
	spv_emit(buf, 4U);
	spv_emit(buf, 32U);
	spv_op(buf, 23U, 4U);
	spv_emit(buf, 5U);
	spv_emit(buf, 2U);
	spv_emit(buf, 3U);
	spv_op(buf, 32U, 4U);
	spv_emit(buf, 6U);
	spv_emit(buf, 1U);
	spv_emit(buf, 5U);
	spv_op(buf, 32U, 4U);
	spv_emit(buf, 7U);
	spv_emit(buf, 5U);
	spv_emit(buf, 3U);
	spv_op(buf, 32U, 4U);
	spv_emit(buf, 8U);
	spv_emit(buf, 5U);
	spv_emit(buf, 4U);
	spv_op(buf, 33U, 5U);
	spv_emit(buf, 9U);
	spv_emit(buf, 1U);
	spv_emit(buf, 7U);
	spv_emit(buf, 8U);
	spv_op(buf, 59U, 4U);
	spv_emit(buf, 6U);
	spv_emit(buf, 12U);
	spv_emit(buf, 1U);

	spv_op(buf, 54U, 5U);
	spv_emit(buf, 1U);
	spv_emit(buf, 20U);
	spv_emit(buf, 0U);
	spv_emit(buf, 9U);
	spv_op(buf, 55U, 3U);
	spv_emit(buf, 7U);
	spv_emit(buf, 21U);
	spv_op(buf, 55U, 3U);
	spv_emit(buf, 8U);
	spv_emit(buf, 22U);
	spv_op(buf, 248U, 2U);
	spv_emit(buf, 23U);
	spv_op(buf, 61U, 4U);
	spv_emit(buf, 5U);
	spv_emit(buf, 24U);
	spv_emit(buf, 12U);
	spv_op(buf, 81U, 5U);
	spv_emit(buf, 2U);
	spv_emit(buf, 25U);
	spv_emit(buf, 24U);
	spv_emit(buf, 0U);
	spv_op(buf, 67U, 5U);
	spv_emit(buf, 7U);
	spv_emit(buf, 26U);
	spv_emit(buf, 21U);
	spv_emit(buf, 25U);
	spv_op(buf, 61U, 4U);
	spv_emit(buf, 3U);
	spv_emit(buf, 27U);
	spv_emit(buf, 26U);
	spv_op(buf, 111U, 4U);
	spv_emit(buf, 4U);
	spv_emit(buf, 28U);
	spv_emit(buf, 27U);
	spv_op(buf, 67U, 5U);
	spv_emit(buf, 8U);
	spv_emit(buf, 29U);
	spv_emit(buf, 22U);
	spv_emit(buf, 25U);
	spv_op(buf, 62U, 3U);
	spv_emit(buf, 29U);
	spv_emit(buf, 28U);
	spv_op(buf, 253U, 1U);
	spv_op(buf, 56U, 1U);
}

/* Builds Physical32 kernel storing get_global_offset(0), get_group_id(0), get_global_id(0) into out[0..2]. */
static void
build_split_builtins_spv(
	struct spv_buf *buf)
{
	buf->count = 0U;
	spv_emit(buf, 0x07230203U);
	spv_emit(buf, 0x00010000U);
	spv_emit(buf, 0U);
	spv_emit(buf, 50U);
	spv_emit(buf, 0U);

	spv_op(buf, 17U, 2U);
	spv_emit(buf, 4U);
	spv_op(buf, 17U, 2U);
	spv_emit(buf, 6U);
	spv_op(buf, 14U, 3U);
	spv_emit(buf, 1U);
	spv_emit(buf, 2U);
	spv_op(buf, 15U, 5U);
	spv_emit(buf, 6U);
	spv_emit(buf, 20U);
	spv_emit(buf, 0x736469U);
	spv_emit(buf, 0U);

	/* BuiltIn decorations: 12=GlobalOffset(33), 13=WorkgroupId(26), 14=GlobalInvocationId(28). */
	spv_op(buf, 71U, 4U);
	spv_emit(buf, 12U);
	spv_emit(buf, 11U);
	spv_emit(buf, 33U);
	spv_op(buf, 71U, 4U);
	spv_emit(buf, 13U);
	spv_emit(buf, 11U);
	spv_emit(buf, 26U);
	spv_op(buf, 71U, 4U);
	spv_emit(buf, 14U);
	spv_emit(buf, 11U);
	spv_emit(buf, 28U);

	spv_op(buf, 19U, 2U);
	spv_emit(buf, 1U);
	spv_op(buf, 21U, 4U);
	spv_emit(buf, 2U);
	spv_emit(buf, 32U);
	spv_emit(buf, 0U);
	spv_op(buf, 23U, 4U);
	spv_emit(buf, 5U);
	spv_emit(buf, 2U);
	spv_emit(buf, 3U);
	spv_op(buf, 32U, 4U);
	spv_emit(buf, 6U);
	spv_emit(buf, 1U);
	spv_emit(buf, 5U);
	spv_op(buf, 32U, 4U);
	spv_emit(buf, 8U);
	spv_emit(buf, 5U);
	spv_emit(buf, 2U);
	spv_op(buf, 33U, 4U);
	spv_emit(buf, 9U);
	spv_emit(buf, 1U);
	spv_emit(buf, 8U);

	spv_op(buf, 43U, 4U);
	spv_emit(buf, 2U);
	spv_emit(buf, 15U);
	spv_emit(buf, 0U);
	spv_op(buf, 43U, 4U);
	spv_emit(buf, 2U);
	spv_emit(buf, 16U);
	spv_emit(buf, 1U);
	spv_op(buf, 43U, 4U);
	spv_emit(buf, 2U);
	spv_emit(buf, 17U);
	spv_emit(buf, 2U);

	spv_op(buf, 59U, 4U);
	spv_emit(buf, 6U);
	spv_emit(buf, 12U);
	spv_emit(buf, 1U);
	spv_op(buf, 59U, 4U);
	spv_emit(buf, 6U);
	spv_emit(buf, 13U);
	spv_emit(buf, 1U);
	spv_op(buf, 59U, 4U);
	spv_emit(buf, 6U);
	spv_emit(buf, 14U);
	spv_emit(buf, 1U);

	spv_op(buf, 54U, 5U);
	spv_emit(buf, 1U);
	spv_emit(buf, 20U);
	spv_emit(buf, 0U);
	spv_emit(buf, 9U);
	spv_op(buf, 55U, 3U);
	spv_emit(buf, 8U);
	spv_emit(buf, 21U);
	spv_op(buf, 248U, 2U);
	spv_emit(buf, 22U);

	/* out[0] = GlobalOffset.x */
	spv_op(buf, 61U, 4U);
	spv_emit(buf, 5U);
	spv_emit(buf, 23U);
	spv_emit(buf, 12U);
	spv_op(buf, 81U, 5U);
	spv_emit(buf, 2U);
	spv_emit(buf, 24U);
	spv_emit(buf, 23U);
	spv_emit(buf, 0U);
	spv_op(buf, 67U, 5U);
	spv_emit(buf, 8U);
	spv_emit(buf, 25U);
	spv_emit(buf, 21U);
	spv_emit(buf, 15U);
	spv_op(buf, 62U, 3U);
	spv_emit(buf, 25U);
	spv_emit(buf, 24U);

	/* out[1] = WorkgroupId.x */
	spv_op(buf, 61U, 4U);
	spv_emit(buf, 5U);
	spv_emit(buf, 26U);
	spv_emit(buf, 13U);
	spv_op(buf, 81U, 5U);
	spv_emit(buf, 2U);
	spv_emit(buf, 27U);
	spv_emit(buf, 26U);
	spv_emit(buf, 0U);
	spv_op(buf, 67U, 5U);
	spv_emit(buf, 8U);
	spv_emit(buf, 28U);
	spv_emit(buf, 21U);
	spv_emit(buf, 16U);
	spv_op(buf, 62U, 3U);
	spv_emit(buf, 28U);
	spv_emit(buf, 27U);

	/* out[2] = GlobalInvocationId.x */
	spv_op(buf, 61U, 4U);
	spv_emit(buf, 5U);
	spv_emit(buf, 29U);
	spv_emit(buf, 14U);
	spv_op(buf, 81U, 5U);
	spv_emit(buf, 2U);
	spv_emit(buf, 30U);
	spv_emit(buf, 29U);
	spv_emit(buf, 0U);
	spv_op(buf, 67U, 5U);
	spv_emit(buf, 8U);
	spv_emit(buf, 31U);
	spv_emit(buf, 21U);
	spv_emit(buf, 17U);
	spv_op(buf, 62U, 3U);
	spv_emit(buf, 31U);
	spv_emit(buf, 30U);

	spv_op(buf, 253U, 1U);
	spv_op(buf, 56U, 1U);
}

/* Builds Physical32 OpenCL SPIR-V kernel taking a float3 value and invoking OpenCL.std ext_op(a,b,c). */
static void
build_float3_ext_spv(
	struct spv_buf *buf,
	uint32_t ext_op)
{
	buf->count = 0U;
	spv_emit(buf, 0x07230203U);
	spv_emit(buf, 0x00010000U);
	spv_emit(buf, 0U);
	spv_emit(buf, 40U);
	spv_emit(buf, 0U);

	spv_op(buf, 17U, 2U);
	spv_emit(buf, 4U);
	spv_op(buf, 17U, 2U);
	spv_emit(buf, 6U);
	spv_op(buf, 11U, 5U);
	spv_emit(buf, 10U);
	spv_emit(buf, 0x6e65704fU);
	spv_emit(buf, 0x732e4c43U);
	spv_emit(buf, 0x00006474U);
	spv_op(buf, 14U, 3U);
	spv_emit(buf, 1U);
	spv_emit(buf, 2U);
	spv_op(buf, 15U, 5U);
	spv_emit(buf, 6U);
	spv_emit(buf, 20U);
	spv_emit(buf, 0x3364616dU);
	spv_emit(buf, 0U);

	spv_op(buf, 19U, 2U);
	spv_emit(buf, 1U);
	spv_op(buf, 22U, 3U);
	spv_emit(buf, 4U);
	spv_emit(buf, 32U);
	spv_op(buf, 23U, 4U);
	spv_emit(buf, 5U);
	spv_emit(buf, 4U);
	spv_emit(buf, 3U);
	spv_op(buf, 32U, 4U);
	spv_emit(buf, 8U);
	spv_emit(buf, 5U);
	spv_emit(buf, 4U);
	spv_op(buf, 33U, 5U);
	spv_emit(buf, 9U);
	spv_emit(buf, 1U);
	spv_emit(buf, 5U);
	spv_emit(buf, 8U);

	spv_op(buf, 54U, 5U);
	spv_emit(buf, 1U);
	spv_emit(buf, 20U);
	spv_emit(buf, 0U);
	spv_emit(buf, 9U);
	spv_op(buf, 55U, 3U);
	spv_emit(buf, 5U);
	spv_emit(buf, 21U);
	spv_op(buf, 55U, 3U);
	spv_emit(buf, 8U);
	spv_emit(buf, 22U);
	spv_op(buf, 248U, 2U);
	spv_emit(buf, 23U);
	spv_op(buf, 81U, 5U);
	spv_emit(buf, 4U);
	spv_emit(buf, 24U);
	spv_emit(buf, 21U);
	spv_emit(buf, 0U);
	spv_op(buf, 81U, 5U);
	spv_emit(buf, 4U);
	spv_emit(buf, 25U);
	spv_emit(buf, 21U);
	spv_emit(buf, 1U);
	spv_op(buf, 81U, 5U);
	spv_emit(buf, 4U);
	spv_emit(buf, 26U);
	spv_emit(buf, 21U);
	spv_emit(buf, 2U);
	spv_op(buf, 12U, 8U);
	spv_emit(buf, 4U);
	spv_emit(buf, 27U);
	spv_emit(buf, 10U);
	spv_emit(buf, ext_op);
	spv_emit(buf, 24U);
	spv_emit(buf, 25U);
	spv_emit(buf, 26U);
	spv_op(buf, 62U, 3U);
	spv_emit(buf, 22U);
	spv_emit(buf, 27U);
	spv_op(buf, 253U, 1U);
	spv_op(buf, 56U, 1U);
}

/* Evaluates a straight-line scalar compute IR for one invocation on a small host memory window. */
static int
eval_scalar_ir(
	const struct drv_gpu_shader_ir *ir,
	const uint8_t *push,
	uint32_t push_bytes,
	uint32_t wgx,
	uint32_t lidx,
	uint32_t *mem_words,
	uint32_t mem_base)
{
	uint32_t vals[EVAL_MAX_VALUES];
	const struct drv_gpu_shader_ir_inst *ins;
	uint32_t i;
	uint32_t a;
	uint32_t b;
	uint32_t addr;
	uint32_t word_idx;
	float fa;
	float fb;
	float fr;
	uint32_t bits;

	if (ir->value_count > EVAL_MAX_VALUES)
		return -1;
	memset(vals, 0, sizeof(vals));

	/* Steps sequentially through every IR instruction. */
	for (i = 0U; i < ir->instruction_count; i++) {
		ins = &ir->instructions[i];
		switch (ins->op) {
		case DRV_GPU_IR_CONST:
		case DRV_GPU_IR_ICONST:
		case DRV_GPU_IR_BOOL:
			vals[ins->dst] = ins->immediate;
			break;
		case DRV_GPU_IR_LOAD_PUSH:
			if (ins->immediate + 4U > push_bytes)
				return -1;
			vals[ins->dst] = get_le32(push + ins->immediate);
			break;
		case DRV_GPU_IR_LOAD_SYSTEM:
			if (ins->component == DRV_GPU_IR_SYSTEM_LOCAL_ID_X ||
			    ins->component == DRV_GPU_IR_SYSTEM_LOCAL_INDEX)
				vals[ins->dst] = lidx;
			else if (ins->component == DRV_GPU_IR_SYSTEM_GROUP_ID_X)
				vals[ins->dst] = wgx;
			else
				vals[ins->dst] = 0U;
			break;
		case DRV_GPU_IR_IADD:
			vals[ins->dst] = vals[ins->src[0]] + vals[ins->src[1]];
			break;
		case DRV_GPU_IR_ISUB:
			vals[ins->dst] = vals[ins->src[0]] - vals[ins->src[1]];
			break;
		case DRV_GPU_IR_IMUL:
			vals[ins->dst] = vals[ins->src[0]] * vals[ins->src[1]];
			break;
		case DRV_GPU_IR_IAND:
			vals[ins->dst] = vals[ins->src[0]] & vals[ins->src[1]];
			break;
		case DRV_GPU_IR_IOR:
			vals[ins->dst] = vals[ins->src[0]] | vals[ins->src[1]];
			break;
		case DRV_GPU_IR_IXOR:
			vals[ins->dst] = vals[ins->src[0]] ^ vals[ins->src[1]];
			break;
		case DRV_GPU_IR_SHL:
			vals[ins->dst] = vals[ins->src[0]] << (vals[ins->src[1]] & 31U);
			break;
		case DRV_GPU_IR_SHR:
			vals[ins->dst] = vals[ins->src[0]] >> (vals[ins->src[1]] & 31U);
			break;
		case DRV_GPU_IR_ASR:
			vals[ins->dst] = (uint32_t)((int32_t)vals[ins->src[0]] >> (vals[ins->src[1]] & 31U));
			break;
		case DRV_GPU_IR_ILT:
			vals[ins->dst] = ((int32_t)vals[ins->src[0]] < (int32_t)vals[ins->src[1]]) ? 0xffffffffU : 0U;
			break;
		case DRV_GPU_IR_ULT:
			vals[ins->dst] = (vals[ins->src[0]] < vals[ins->src[1]]) ? 0xffffffffU : 0U;
			break;
		case DRV_GPU_IR_IEQ:
			vals[ins->dst] = (vals[ins->src[0]] == vals[ins->src[1]]) ? 0xffffffffU : 0U;
			break;
		case DRV_GPU_IR_INE:
			vals[ins->dst] = (vals[ins->src[0]] != vals[ins->src[1]]) ? 0xffffffffU : 0U;
			break;
		case DRV_GPU_IR_SELECT:
			vals[ins->dst] = (vals[ins->src[0]] != 0U) ? vals[ins->src[1]] : vals[ins->src[2]];
			break;
		case DRV_GPU_IR_I2F:
			fr = (float)(int32_t)vals[ins->src[0]];
			memcpy(&bits, &fr, sizeof(bits));
			vals[ins->dst] = bits;
			break;
		case DRV_GPU_IR_U2F:
			fr = (float)vals[ins->src[0]];
			memcpy(&bits, &fr, sizeof(bits));
			vals[ins->dst] = bits;
			break;
		case DRV_GPU_IR_FNEG:
			a = vals[ins->src[0]];
			vals[ins->dst] = a ^ 0x80000000U;
			break;
		case DRV_GPU_IR_FADD:
			a = vals[ins->src[0]];
			b = vals[ins->src[1]];
			memcpy(&fa, &a, sizeof(fa));
			memcpy(&fb, &b, sizeof(fb));
			fr = fa + fb;
			memcpy(&bits, &fr, sizeof(bits));
			vals[ins->dst] = bits;
			break;
		case DRV_GPU_IR_FMUL:
			a = vals[ins->src[0]];
			b = vals[ins->src[1]];
			memcpy(&fa, &a, sizeof(fa));
			memcpy(&fb, &b, sizeof(fb));
			fr = fa * fb;
			memcpy(&bits, &fr, sizeof(bits));
			vals[ins->dst] = bits;
			break;
		case DRV_GPU_IR_LOAD_RAW:
			addr = vals[ins->src[0]];
			if (addr < mem_base || ((addr - mem_base) & 3U) != 0U)
				return -1;
			word_idx = (addr - mem_base) / 4U;
			if (word_idx >= EVAL_MEM_WORDS)
				return -1;
			vals[ins->dst] = mem_words[word_idx];
			break;
		case DRV_GPU_IR_STORE_RAW:
			addr = vals[ins->src[0]];
			if (addr < mem_base || ((addr - mem_base) & 3U) != 0U)
				return -1;
			word_idx = (addr - mem_base) / 4U;
			if (word_idx >= EVAL_MEM_WORDS)
				return -1;
			mem_words[word_idx] = vals[ins->src[2]];
			break;
		default:
			return -1;
		}
	}
	return 0;
}

/* Verifies a failed second vkEnumeratePhysicalDevices call does not pass VK_NULL_HANDLE. */
static void
test_device_enum_failure_child(void)
{
	pid_t pid;
	int status;
	int ok;

	/* Forks before platform initialization so g_platform_inited starts at zero. */
	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		cl_platform_id plat;
		cl_device_id dev;
		cl_uint count;
		cl_int err;

		g_mock_fail_second_enum = 1;
		g_mock_null_phys_seen = 0;
		plat = NULL;
		dev = NULL;
		count = 0U;
		err = clGetPlatformIDs(1U, &plat, &count);
		if (err != CL_SUCCESS || count != 1U)
			_exit(2);
		err = clGetDeviceIDs(plat, CL_DEVICE_TYPE_GPU, 1U, &dev, &count);
		if (err != CL_DEVICE_NOT_FOUND || g_mock_null_phys_seen != 0)
			_exit(1);
		_exit(0);
	}

	status = 0;
	ok = 0;
	if (pid > 0 && waitpid(pid, &status, 0) == pid) {
		if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
			ok = 1;
	}
	check_cond("device_enum_second_call_failure_safe", ok);
}

/* Verifies both platform and device profile queries report EMBEDDED_PROFILE. */
static void
test_profile_queries(
	cl_platform_id plat,
	cl_device_id dev)
{
	char plat_profile[64];
	char dev_profile[64];
	cl_int err1;
	cl_int err2;

	memset(plat_profile, 0, sizeof(plat_profile));
	memset(dev_profile, 0, sizeof(dev_profile));
	err1 = clGetPlatformInfo(plat, CL_PLATFORM_PROFILE, sizeof(plat_profile), plat_profile, NULL);
	err2 = clGetDeviceInfo(dev, CL_DEVICE_PROFILE, sizeof(dev_profile), dev_profile, NULL);

	check_cond("platform_profile_is_embedded", err1 == CL_SUCCESS && strcmp(plat_profile, "EMBEDDED_PROFILE") == 0);
	check_cond("device_profile_is_embedded", err2 == CL_SUCCESS && strcmp(dev_profile, "EMBEDDED_PROFILE") == 0);
}

/* Verifies binary container validation, version bump, and clSetKernelArg overflow protection. */
static void
test_binary_validation_and_arg_overflow(
	cl_context ctx,
	cl_device_id dev,
	cl_program valid_prog)
{
	size_t bin_sz;
	uint8_t *bin;
	unsigned char *bins[1];
	uint32_t bin_ver;
	uint8_t *v1_buf;
	size_t v1_sz;
	size_t v1_hdr_sz;
	size_t v1_ent_sz;
	size_t v1_blob_off;
	const unsigned char *ptrs[1];
	cl_int bin_status;
	cl_int err;
	cl_program prog;
	uint8_t *corrupt;
	uint32_t args_off;
	cl_kernel kern;
	cl_mem mem;
	struct ocl_front_kernel_info v1_info;

	/* Saves binary from a valid compiled program and inspects its version word. */
	bin_sz = 0U;
	err = clGetProgramInfo(valid_prog, CL_PROGRAM_BINARY_SIZES, sizeof(bin_sz), &bin_sz, NULL);
	check_cond("binary_query_size_ok", err == CL_SUCCESS && bin_sz >= 32U);
	bin = calloc(1U, bin_sz != 0U ? bin_sz : 32U);
	bins[0] = bin;
	err = clGetProgramInfo(valid_prog, CL_PROGRAM_BINARIES, sizeof(bins), bins, NULL);
	bin_ver = get_le32(bin + 4U);
	check_cond("binary_format_version_bumped", err == CL_SUCCESS && bin_ver >= 2U);

	/* Round-trips the saved binary through clCreateProgramWithBinary and clBuildProgram. */
	ptrs[0] = bin;
	bin_status = 0;
	prog = clCreateProgramWithBinary(ctx, 1U, &dev, &bin_sz, ptrs, &bin_status, &err);
	check_cond("binary_roundtrip_create_ok", prog != NULL && err == CL_SUCCESS && bin_status == CL_SUCCESS);
	if (prog != NULL) {
		err = clBuildProgram(prog, 1U, &dev, NULL, NULL, NULL);
		check_cond("binary_roundtrip_build_ok", err == CL_SUCCESS);
		kern = clCreateKernel(prog, "k", &err);
		mem = clCreateBuffer(ctx, CL_MEM_READ_WRITE, 64U, NULL, &err);
		if (kern != NULL && mem != NULL) {
			err = clSetKernelArg(kern, 0U, sizeof(cl_mem), &mem);
			check_cond("binary_roundtrip_set_arg_ok", err == CL_SUCCESS);
		}
		if (mem != NULL)
			(void)clReleaseMemObject(mem);
		if (kern != NULL)
			(void)clReleaseKernel(kern);
		(void)clReleaseProgram(prog);
	}

	/* Crafts a legacy v1 binary with push_offset=0xFFFFFFFC and size=8 (32-bit add wrap). */
	v1_hdr_sz = 32U;
	v1_ent_sz = sizeof(struct ocl_front_kernel_info) + 8U;
	v1_blob_off = (v1_hdr_sz + v1_ent_sz + 63U) & ~(size_t)63U;
	v1_sz = v1_blob_off + 192U;
	v1_buf = calloc(1U, v1_sz);
	put_le32(v1_buf + 0U, OCL_BIN_MAGIC);
	put_le32(v1_buf + 4U, 1U);
	put_le32(v1_buf + 8U, GPU_NATIVE_ISA_GSI1);
	put_le32(v1_buf + 12U, 1U);
	put_le32(v1_buf + 16U, 1U);
	put_le32(v1_buf + 20U, 1U);
	put_le32(v1_buf + 24U, (uint32_t)v1_sz);
	put_le32(v1_buf + 28U, 0U);
	memset(&v1_info, 0, sizeof(v1_info));
	strcpy(v1_info.name, "k");
	v1_info.arg_count = 1U;
	v1_info.push_bytes = 64U;
	v1_info.args[0].kind = OCL_ARG_VALUE;
	v1_info.args[0].size = 8U;
	v1_info.args[0].push_offset = 0xfffffffcU;
	memcpy(v1_buf + v1_hdr_sz, &v1_info, sizeof(v1_info));
	put_le32(v1_buf + v1_hdr_sz + sizeof(v1_info), (uint32_t)v1_blob_off);
	put_le32(v1_buf + v1_hdr_sz + sizeof(v1_info) + 4U, 192U);

	ptrs[0] = v1_buf;
	bin_status = 0;
	prog = clCreateProgramWithBinary(ctx, 1U, &dev, &v1_sz, ptrs, &bin_status, &err);
	check_cond("legacy_v1_and_overflow_binary_rejected", prog == NULL && err == CL_INVALID_BINARY && bin_status == CL_INVALID_BINARY);
	if (prog != NULL) {
		/* Releases the unexpectedly accepted legacy program without crashing the test driver. */
		(void)clReleaseProgram(prog);
	}
	free(v1_buf);

	/* Mutates a v2 binary's arg push_offset to 0xFFFFFFFC and verifies strict rejection. */
	if (bin_ver == 2U && bin_sz >= 32U + 168U) {
		corrupt = malloc(bin_sz);
		memcpy(corrupt, bin, bin_sz);
		args_off = get_le32(corrupt + 32U + 156U);
		if ((size_t)args_off + 160U <= bin_sz) {
			/* kind = OCL_ARG_VALUE (0), push_offset = 0xFFFFFFFC, size = 8. */
			put_le32(corrupt + args_off + 128U, (uint32_t)OCL_ARG_VALUE);
			put_le32(corrupt + args_off + 132U, 0xfffffffcU);
			put_le32(corrupt + args_off + 136U, 8U);
			ptrs[0] = corrupt;
			bin_status = 0;
			prog = clCreateProgramWithBinary(ctx, 1U, &dev, &bin_sz, ptrs, &bin_status, &err);
			check_cond("v2_overflow_arg_offset_rejected", prog == NULL && err == CL_INVALID_BINARY);
			if (prog != NULL)
				(void)clReleaseProgram(prog);
		}

		/* Mutates push_bytes past OCL_MAX_PUSH_BYTES. */
		memcpy(corrupt, bin, bin_sz);
		put_le32(corrupt + 32U + 132U, 2048U);
		ptrs[0] = corrupt;
		prog = clCreateProgramWithBinary(ctx, 1U, &dev, &bin_sz, ptrs, &bin_status, &err);
		check_cond("v2_oversized_push_bytes_rejected", prog == NULL && err == CL_INVALID_BINARY);
		if (prog != NULL)
			(void)clReleaseProgram(prog);

		/* Mutates total_bytes mismatch. */
		memcpy(corrupt, bin, bin_sz);
		put_le32(corrupt + 24U, (uint32_t)(bin_sz - 4U));
		ptrs[0] = corrupt;
		prog = clCreateProgramWithBinary(ctx, 1U, &dev, &bin_sz, ptrs, &bin_status, &err);
		check_cond("v2_truncated_length_rejected", prog == NULL && err == CL_INVALID_BINARY);
		if (prog != NULL)
			(void)clReleaseProgram(prog);

		free(corrupt);
	} else {
		check_cond("v2_overflow_arg_offset_rejected", 0);
	}

	free(bin);
}

/* Verifies events retain their command queue so releasing the queue first does not cause UAF. */
static void
test_event_retains_queue(
	cl_context ctx,
	cl_device_id dev,
	cl_program prog)
{
	cl_command_queue q;
	cl_command_queue q_from_ev;
	cl_kernel kern;
	cl_mem buf;
	cl_event ev;
	size_t gsize;
	size_t lsize;
	cl_int err;
	pid_t pid;
	int status;
	int child_ok;

	q = clCreateCommandQueueWithProperties(ctx, dev, NULL, &err);
	kern = clCreateKernel(prog, "k", &err);
	buf = clCreateBuffer(ctx, CL_MEM_READ_WRITE, 256U, NULL, &err);
	(void)clSetKernelArg(kern, 0U, sizeof(cl_mem), &buf);

	gsize = 64U;
	lsize = 64U;
	ev = NULL;
	err = clEnqueueNDRangeKernel(q, kern, 1U, NULL, &gsize, &lsize, 0U, NULL, &ev);
	(void)clFinish(q);
	(void)clReleaseCommandQueue(q);

	q_from_ev = NULL;
	err = clGetEventInfo(ev, CL_EVENT_COMMAND_QUEUE, sizeof(q_from_ev), &q_from_ev, NULL);

	/* Forks to touch q_from_ev through public API so an ASan UAF is caught cleanly as a failure. */
	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		cl_int r1;
		cl_int r2;

		if (err != CL_SUCCESS || q_from_ev == NULL)
			_exit(2);
		r1 = clRetainCommandQueue(q_from_ev);
		r2 = clReleaseCommandQueue(q_from_ev);
		if (r1 != CL_SUCCESS || r2 != CL_SUCCESS)
			_exit(3);
		_exit(0);
	}

	status = 0;
	child_ok = 0;
	if (pid > 0 && waitpid(pid, &status, 0) == pid) {
		if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
			child_ok = 1;
	}
	check_cond("event_retains_queue_no_uaf", child_ok);

	/* Also checks releasing a queue after an enqueue with no user event handle. */
	(void)clReleaseEvent(ev);
	q = clCreateCommandQueueWithProperties(ctx, dev, NULL, &err);
	err = clEnqueueNDRangeKernel(q, kern, 1U, NULL, &gsize, &lsize, 0U, NULL, NULL);
	(void)clFinish(q);
	(void)clReleaseCommandQueue(q);
	check_cond("queue_release_without_user_event_ok", err == CL_SUCCESS);

	(void)clReleaseMemObject(buf);
	(void)clReleaseKernel(kern);
}

/* Verifies clBuildProgram returns CL_INVALID_OPERATION while a kernel object is attached. */
static void
test_build_refused_with_live_kernel(
	cl_device_id dev,
	cl_program prog)
{
	cl_kernel kern;
	cl_int err;

	kern = clCreateKernel(prog, "k", &err);
	err = clBuildProgram(prog, 1U, &dev, NULL, NULL, NULL);
	check_cond("rebuild_while_kernel_alive_refused", err == CL_INVALID_OPERATION);

	(void)clReleaseKernel(kern);
	err = clBuildProgram(prog, 1U, &dev, NULL, NULL, NULL);
	check_cond("rebuild_after_kernel_released_ok", err == CL_SUCCESS);
}

/* Verifies 64-bit signed integer to float32 lowering produces exact results on negative inputs. */
static void
test_s64_to_f32_conversion(void)
{
	static const int64_t inputs[10] = {
		-1LL,
		-2LL,
		-5LL,
		-128LL,
		-129LL,
		-1000LL,
		(-9223372036854775807LL - 1LL),
		0LL,
		42LL,
		1000000LL
	};
	struct spv_buf spv;
	struct ocl_front_limits lim;
	struct ocl_front_kernel_info info;
	struct ocl_front_diagnostic diag;
	struct drv_gpu_shader_ir *ir;
	uint8_t push[OCL_MAX_PUSH_BYTES];
	uint32_t mem[EVAL_MEM_WORDS];
	uint32_t i;
	uint64_t uval;
	uint32_t out_bits;
	float got;
	float want;
	int mismatches;
	int rc;

	build_s64_to_f32_spv(&spv);
	lim.address_bits = 32U;
	lim.max_push_bytes = 1024U;
	ir = NULL;
	memset(&info, 0, sizeof(info));
	memset(&diag, 0, sizeof(diag));
	rc = ocl_front_lower(spv.words, spv.count, "conv", &lim, &ir, &info, &diag);
	check_cond("s64_to_f32_lower_ok", rc == 0 && ir != NULL);
	if (ir == NULL)
		return;

	memset(push, 0, sizeof(push));
	memset(mem, 0, sizeof(mem));
	put_le32(push + OCL_FRONT_PUSH_LOCAL_SIZE, 10U);
	put_le32(push + OCL_FRONT_PUSH_GLOBAL_SIZE, 10U);
	put_le32(push + OCL_FRONT_PUSH_NUM_GROUPS, 1U);
	put_le32(push + info.args[0].push_offset, 0x10000U);
	put_le32(push + info.args[1].push_offset, 0x10100U);

	/* Packs input int64 elements at 0x10000 and evaluates each invocation. */
	mismatches = 0;
	for (i = 0U; i < 10U; i++) {
		uval = (uint64_t)inputs[i];
		mem[i * 2U] = (uint32_t)(uval & 0xffffffffU);
		mem[i * 2U + 1U] = (uint32_t)(uval >> 32);
		rc = eval_scalar_ir(ir, push, info.push_bytes, 0U, i, mem, 0x10000U);
		if (rc != 0) {
			mismatches++;
			continue;
		}
		out_bits = mem[(0x100U / 4U) + i];
		memcpy(&got, &out_bits, sizeof(got));
		want = (float)inputs[i];
		if (got != want)
			mismatches++;
	}

	check_cond("s64_to_f32_all_values_exact", mismatches == 0);
	drv_gpu_shader_ir_free(ir);
}

/* Verifies X-axis work-group splitting preserves get_global_offset and advances get_group_id. */
static void
test_group_split_offsets(
	cl_context ctx,
	cl_device_id dev)
{
	struct spv_buf spv;
	struct ocl_front_limits lim;
	struct ocl_front_kernel_info info;
	struct ocl_front_diagnostic diag;
	struct drv_gpu_shader_ir *ir;
	cl_program prog;
	cl_kernel kern;
	cl_command_queue q;
	cl_mem buf;
	size_t goff;
	size_t gsize;
	size_t lsize;
	cl_int err;
	uint32_t mem[EVAL_MEM_WORDS];
	uint32_t chunk0_goff;
	uint32_t chunk1_goff;
	uint8_t eval_push[OCL_MAX_PUSH_BYTES];
	int rc;

	build_split_builtins_spv(&spv);
	prog = clCreateProgramWithIL(ctx, spv.words, spv.count * 4U, &err);
	err = clBuildProgram(prog, 1U, &dev, NULL, NULL, NULL);
	kern = clCreateKernel(prog, "ids", &err);
	buf = clCreateBuffer(ctx, CL_MEM_READ_WRITE, 256U, NULL, &err);
	q = clCreateCommandQueueWithProperties(ctx, dev, NULL, &err);
	(void)clSetKernelArg(kern, 0U, sizeof(cl_mem), &buf);

	/* Dispatches 320 groups (> 256) with global_offset=100 so chunk splitting activates. */
	g_dispatch_count = 0U;
	goff = 100U;
	gsize = 320U * 64U;
	lsize = 64U;
	err = clEnqueueNDRangeKernel(q, kern, 1U, &goff, &gsize, &lsize, 0U, NULL, NULL);
	(void)clFinish(q);

	check_cond("group_split_emitted_two_chunks", err == CL_SUCCESS && g_dispatch_count == 2U);
	if (g_dispatch_count == 2U) {
		chunk0_goff = get_le32(g_dispatches[0].push + OCL_FRONT_PUSH_GLOBAL_OFFSET);
		chunk1_goff = get_le32(g_dispatches[1].push + OCL_FRONT_PUSH_GLOBAL_OFFSET);
		check_cond("group_split_preserves_global_offset_push", chunk0_goff == 100U && chunk1_goff == 100U);

		/* Evaluates lowered IR using chunk 1's captured push block at wgx=0, lidx=5. */
		lim.address_bits = 32U;
		lim.max_push_bytes = 1024U;
		ir = NULL;
		memset(&info, 0, sizeof(info));
		memset(&diag, 0, sizeof(diag));
		rc = ocl_front_lower(spv.words, spv.count, "ids", &lim, &ir, &info, &diag);
		if (rc == 0 && ir != NULL) {
			memset(mem, 0, sizeof(mem));
			memcpy(eval_push, g_dispatches[1].push, g_dispatches[1].push_bytes);
			put_le32(eval_push + info.args[0].push_offset, 0x10000U);
			rc = eval_scalar_ir(ir, eval_push, g_dispatches[1].push_bytes, 0U, 5U, mem, 0x10000U);
			check_cond("group_split_chunk1_global_offset_exact", rc == 0 && mem[0] == 100U);
			check_cond("group_split_chunk1_group_id_exact", rc == 0 && mem[1] == 256U);
			check_cond("group_split_chunk1_global_id_exact", rc == 0 && mem[2] == (256U * 64U + 5U + 100U));
			drv_gpu_shader_ir_free(ir);
		} else {
			check_cond("group_split_chunk1_lower_ok", 0);
		}
	}

	(void)clReleaseCommandQueue(q);
	(void)clReleaseMemObject(buf);
	(void)clReleaseKernel(kern);
	(void)clReleaseProgram(prog);
}

/* Verifies OpenCL.std fma is rejected, mad is accepted, and float3 argument size is 16 bytes. */
static void
test_fma_mad_and_float3_arg(
	cl_context ctx,
	cl_device_id dev)
{
	struct spv_buf spv;
	struct ocl_front_limits lim;
	struct ocl_front_kernel_info info;
	struct ocl_front_diagnostic diag;
	struct drv_gpu_shader_ir *ir;
	cl_program prog;
	cl_kernel kern;
	cl_mem buf;
	float vec3[4];
	cl_int err;
	int rc;

	/* OpenCL.std fma (26) must be rejected until a single-rounding instruction exists. */
	build_float3_ext_spv(&spv, TEST_OCL_STD_FMA);
	lim.address_bits = 32U;
	lim.max_push_bytes = 1024U;
	ir = NULL;
	memset(&info, 0, sizeof(info));
	memset(&diag, 0, sizeof(diag));
	rc = ocl_front_lower(spv.words, spv.count, "mad3", &lim, &ir, &info, &diag);
	check_cond("opencl_std_fma_refused", rc == ENOTSUP && ir == NULL);
	if (ir != NULL)
		drv_gpu_shader_ir_free(ir);

	/* OpenCL.std mad (42) stays supported and float3 argument size must be 16 bytes. */
	build_float3_ext_spv(&spv, TEST_OCL_STD_MAD);
	ir = NULL;
	memset(&info, 0, sizeof(info));
	memset(&diag, 0, sizeof(diag));
	rc = ocl_front_lower(spv.words, spv.count, "mad3", &lim, &ir, &info, &diag);
	check_cond("opencl_std_mad_accepted", rc == 0 && ir != NULL);
	check_cond("float3_arg_size_is_16_bytes", rc == 0 && info.arg_count == 2U && info.args[0].size == 16U);
	if (ir != NULL)
		drv_gpu_shader_ir_free(ir);

	/* Verifies clSetKernelArg accepts 16 bytes (sizeof cl_float3) for a float3 parameter. */
	prog = clCreateProgramWithIL(ctx, spv.words, spv.count * 4U, &err);
	err = clBuildProgram(prog, 1U, &dev, NULL, NULL, NULL);
	kern = clCreateKernel(prog, "mad3", &err);
	buf = clCreateBuffer(ctx, CL_MEM_READ_WRITE, 64U, NULL, &err);
	vec3[0] = 1.0f;
	vec3[1] = 2.0f;
	vec3[2] = 3.0f;
	vec3[3] = 0.0f;
	err = clSetKernelArg(kern, 0U, sizeof(vec3), vec3);
	check_cond("clSetKernelArg_float3_16_bytes_ok", err == CL_SUCCESS);
	err = clSetKernelArg(kern, 1U, sizeof(cl_mem), &buf);
	check_cond("clSetKernelArg_float3_out_buf_ok", err == CL_SUCCESS);

	(void)clReleaseMemObject(buf);
	(void)clReleaseKernel(kern);
	(void)clReleaseProgram(prog);
}

/* Verifies buffer flag checks, enqueue overflow/zero-work/local-size, device-lost, sync, context props, and names. */
static void
test_recommended_fixes(
	cl_platform_id plat,
	cl_device_id dev,
	cl_context ctx,
	cl_program prog)
{
	cl_context_properties dup_props[5];
	cl_context_properties ok_props[3];
	cl_context_properties got_props[4];
	cl_context pctx;
	cl_context lctx;
	cl_command_queue q;
	cl_kernel kern;
	cl_mem mem_wo;
	cl_mem mem_ro;
	cl_mem mem_na;
	cl_mem mem_rw;
	cl_event ev;
	size_t prop_sz;
	size_t name_sz;
	size_t gsize_wrap[1];
	size_t goff_wrap[1];
	size_t gsize_zero[1];
	size_t gsize_256[1];
	char name_buf[128];
	uint32_t host_val[4];
	cl_int err;
	cl_int status;
	int saved_coherent;

	/* Buffer flag validation: unknown bits, exclusive host access, USE_HOST_PTR conflicts. */
	memset(host_val, 0, sizeof(host_val));
	check_cond("buffer_unknown_flag_rejected",
	    clCreateBuffer(ctx, (1ULL << 20), 64U, NULL, &err) == NULL && err == CL_INVALID_VALUE);
	check_cond("buffer_exclusive_host_flags_rejected",
	    clCreateBuffer(ctx, CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_WRITE_ONLY, 64U, NULL, &err) == NULL &&
	    err == CL_INVALID_VALUE);
	check_cond("buffer_use_and_copy_host_ptr_rejected",
	    clCreateBuffer(ctx, CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR, 16U, host_val, &err) == NULL &&
	    err == CL_INVALID_VALUE);

	q = clCreateCommandQueue(ctx, dev, 0ULL, &err);
	mem_wo = clCreateBuffer(ctx, CL_MEM_READ_WRITE | CL_MEM_HOST_WRITE_ONLY, 16U, NULL, &err);
	mem_ro = clCreateBuffer(ctx, CL_MEM_READ_WRITE | CL_MEM_HOST_READ_ONLY, 16U, NULL, &err);
	mem_na = clCreateBuffer(ctx, CL_MEM_READ_WRITE | CL_MEM_HOST_NO_ACCESS, 16U, NULL, &err);
	check_cond("read_on_host_write_only_refused",
	    clEnqueueReadBuffer(q, mem_wo, CL_TRUE, 0U, 16U, host_val, 0U, NULL, NULL) == CL_INVALID_OPERATION);
	check_cond("write_on_host_read_only_refused",
	    clEnqueueWriteBuffer(q, mem_ro, CL_TRUE, 0U, 16U, host_val, 0U, NULL, NULL) == CL_INVALID_OPERATION);
	check_cond("read_write_on_host_no_access_refused",
	    clEnqueueReadBuffer(q, mem_na, CL_TRUE, 0U, 16U, host_val, 0U, NULL, NULL) == CL_INVALID_OPERATION &&
	    clEnqueueWriteBuffer(q, mem_na, CL_TRUE, 0U, 16U, host_val, 0U, NULL, NULL) == CL_INVALID_OPERATION);
	(void)clReleaseMemObject(mem_wo);
	(void)clReleaseMemObject(mem_ro);
	(void)clReleaseMemObject(mem_na);

	/* Enqueue global offset 64-bit wrap rejection, zero global_work_size no-op, and >64 auto local size. */
	kern = clCreateKernel(prog, "k", &err);
	mem_rw = clCreateBuffer(ctx, CL_MEM_READ_WRITE, 64U, NULL, &err);
	(void)clSetKernelArg(kern, 0U, sizeof(cl_mem), &mem_rw);
	goff_wrap[0] = (size_t)UINT64_MAX;
	gsize_wrap[0] = 1U;
	check_cond("enqueue_global_offset_wrap_rejected",
	    clEnqueueNDRangeKernel(q, kern, 1U, goff_wrap, gsize_wrap, NULL, 0U, NULL, NULL) == CL_INVALID_GLOBAL_OFFSET);

	g_dispatch_count = 0U;
	gsize_zero[0] = 0U;
	ev = NULL;
	err = clEnqueueNDRangeKernel(q, kern, 1U, NULL, gsize_zero, NULL, 0U, NULL, &ev);
	if (err == CL_SUCCESS && ev != NULL)
		(void)clWaitForEvents(1U, &ev);
	status = -1;
	if (ev != NULL) {
		(void)clGetEventInfo(ev, CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(status), &status, NULL);
		(void)clReleaseEvent(ev);
	}
	check_cond("enqueue_zero_global_size_noop_ok",
	    err == CL_SUCCESS && status == CL_COMPLETE && g_dispatch_count == 0U);

	g_dispatch_count = 0U;
	gsize_256[0] = 256U;
	err = clEnqueueNDRangeKernel(q, kern, 1U, NULL, gsize_256, NULL, 0U, NULL, NULL);
	(void)clFinish(q);
	check_cond("enqueue_auto_local_size_exceeds_64",
	    err == CL_SUCCESS && g_dispatch_count == 1U && g_dispatches[0].local[0] == 256U);
	(void)clReleaseMemObject(mem_rw);
	(void)clReleaseKernel(kern);

	/* Non-coherent host memory triggers Vulkan flush on write and invalidate on read. */
	saved_coherent = dev->host_mem_coherent;
	dev->host_mem_coherent = 0;
	g_mock_flush_count = 0U;
	g_mock_invalidate_count = 0U;
	mem_rw = clCreateBuffer(ctx, CL_MEM_READ_WRITE | CL_MEM_COPY_HOST_PTR, 16U, host_val, &err);
	(void)clEnqueueWriteBuffer(q, mem_rw, CL_TRUE, 0U, 16U, host_val, 0U, NULL, NULL);
	(void)clEnqueueReadBuffer(q, mem_rw, CL_TRUE, 0U, 16U, host_val, 0U, NULL, NULL);
	check_cond("non_coherent_flush_and_invalidate_called",
	    mem_rw != NULL && g_mock_flush_count == 2U && g_mock_invalidate_count == 1U);
	(void)clReleaseMemObject(mem_rw);
	dev->host_mem_coherent = saved_coherent;
	(void)clReleaseCommandQueue(q);

	/* Context properties stored and returned; duplicate CL_CONTEXT_PLATFORM rejected. */
	dup_props[0] = (cl_context_properties)CL_CONTEXT_PLATFORM;
	dup_props[1] = (cl_context_properties)(uintptr_t)plat;
	dup_props[2] = (cl_context_properties)CL_CONTEXT_PLATFORM;
	dup_props[3] = (cl_context_properties)(uintptr_t)plat;
	dup_props[4] = 0;
	check_cond("context_duplicate_platform_rejected",
	    clCreateContext(dup_props, 1U, &dev, NULL, NULL, &err) == NULL && err == CL_INVALID_PROPERTY);

	ok_props[0] = (cl_context_properties)CL_CONTEXT_PLATFORM;
	ok_props[1] = (cl_context_properties)(uintptr_t)plat;
	ok_props[2] = 0;
	pctx = clCreateContext(ok_props, 1U, &dev, NULL, NULL, &err);
	prop_sz = 0U;
	memset(got_props, 0, sizeof(got_props));
	if (pctx != NULL) {
		(void)clGetContextInfo(pctx, CL_CONTEXT_PROPERTIES, sizeof(got_props), got_props, &prop_sz);
		(void)clReleaseContext(pctx);
	}
	check_cond("context_properties_roundtrip_ok",
	    pctx != NULL && prop_sz == sizeof(ok_props) &&
	    got_props[0] == ok_props[0] && got_props[1] == ok_props[1] && got_props[2] == 0);

	/* VK_ERROR_DEVICE_LOST during clCreateBuffer latches context lost and returns CL_OUT_OF_RESOURCES. */
	lctx = clCreateContext(NULL, 1U, &dev, NULL, NULL, &err);
	g_mock_fail_create_buf_lost = 1;
	mem_rw = clCreateBuffer(lctx, CL_MEM_READ_WRITE, 64U, NULL, &err);
	g_mock_fail_create_buf_lost = 0;
	check_cond("create_buffer_device_lost_marks_context",
	    mem_rw == NULL && err == CL_OUT_OF_RESOURCES && ocl_context_is_lost(lctx) != 0);
	(void)clReleaseContext(lctx);

	/* Dynamic CL_PROGRAM_KERNEL_NAMES query returns exact name. */
	name_sz = 0U;
	memset(name_buf, 0, sizeof(name_buf));
	err = clGetProgramInfo(prog, CL_PROGRAM_KERNEL_NAMES, sizeof(name_buf), name_buf, &name_sz);
	check_cond("program_kernel_names_exact",
	    err == CL_SUCCESS && name_sz == 2U && strcmp(name_buf, "k") == 0);
}

/* Runs every libOpenCL host test and reports summary counts. */
int
main(void)
{
	struct spv_buf spv;
	cl_platform_id plat;
	cl_device_id dev;
	cl_context ctx;
	cl_program prog;
	cl_uint count;
	cl_int err;

	/* Runs device enumeration failure check before initializing the singleton platform. */
	test_device_enum_failure_child();

	plat = NULL;
	dev = NULL;
	count = 0U;
	err = clGetPlatformIDs(1U, &plat, &count);
	if (err != CL_SUCCESS || count != 1U) {
		printf("FAIL clGetPlatformIDs\n");
		return 1;
	}
	err = clGetDeviceIDs(plat, CL_DEVICE_TYPE_GPU, 1U, &dev, &count);
	if (err != CL_SUCCESS || count != 1U) {
		printf("FAIL clGetDeviceIDs\n");
		return 1;
	}

	test_profile_queries(plat, dev);

	ctx = clCreateContext(NULL, 1U, &dev, NULL, NULL, &err);
	if (ctx == NULL || err != CL_SUCCESS) {
		printf("FAIL clCreateContext\n");
		return 1;
	}

	build_noop_spv(&spv);
	prog = clCreateProgramWithIL(ctx, spv.words, spv.count * 4U, &err);
	err = clBuildProgram(prog, 1U, &dev, NULL, NULL, NULL);
	if (prog == NULL || err != CL_SUCCESS) {
		printf("FAIL base program build\n");
		(void)clReleaseContext(ctx);
		return 1;
	}

	test_binary_validation_and_arg_overflow(ctx, dev, prog);
	test_event_retains_queue(ctx, dev, prog);
	test_build_refused_with_live_kernel(dev, prog);
	test_s64_to_f32_conversion();
	test_group_split_offsets(ctx, dev);
	test_fma_mad_and_float3_arg(ctx, dev);
	test_recommended_fixes(plat, dev, ctx, prog);

	(void)clReleaseProgram(prog);
	(void)clReleaseContext(ctx);

	printf("libopencl-host-test: %d passed, %d failed\n", g_checks - g_failures, g_failures);
	if (g_failures != 0)
		return 1;
	return 0;
}
