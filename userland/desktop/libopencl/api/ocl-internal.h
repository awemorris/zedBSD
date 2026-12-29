/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Internal runtime structures and helpers shared across libOpenCL API files.
 */

#ifndef LIBOPENCL_API_OCL_INTERNAL_H
#define LIBOPENCL_API_OCL_INTERNAL_H

#include <CL/cl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_zedbsd.h>

#include "../front/ocl-front.h"
#include "../native/ocl-native.h"

/* Object magic tags for handle validation. */
#define OCL_MAGIC_PLATFORM	0x4F43504CU
#define OCL_MAGIC_DEVICE	0x4F434456U
#define OCL_MAGIC_CONTEXT	0x4F434358U
#define OCL_MAGIC_QUEUE		0x4F435155U
#define OCL_MAGIC_MEM		0x4F434D4DU
#define OCL_MAGIC_PROGRAM	0x4F435052U
#define OCL_MAGIC_KERNEL	0x4F434B52U
#define OCL_MAGIC_EVENT		0x4F434556U

/* Maximum devices, kernels per program, and push buffer size. */
#define OCL_MAX_DEVICES		16U
#define OCL_MAX_KERNELS		64U
#define OCL_MAX_PUSH_BYTES	1024U
#define OCL_BUILD_LOG_MAX	4096U

/* Fixed-width little-endian binary cache container constants ("OCLB" v2). */
#define OCL_BIN_MAGIC		0x424C434FU
#define OCL_BIN_VERSION		2U
#define OCL_BIN_HEADER_BYTES	32U
#define OCL_BIN_KERNEL_BYTES	168U
#define OCL_BIN_ARG_BYTES	160U

/* Target chunk duration for adaptive NDRange splitting (8 ms). */
#define OCL_CHUNK_TARGET_NS	8000000ULL
#define OCL_CHUNK_GROW_NS	2000000ULL

/* One OpenCL device backed by a Vulkan physical device with VK_ZEDBSD_native_compute. */
struct _cl_device_id {
	uint32_t magic;
	cl_platform_id platform;
	VkPhysicalDevice phys;
	uint32_t compute_family;
	VkPhysicalDeviceProperties vk_props;
	VkPhysicalDeviceMemoryProperties mem_props;
	struct gpu_native_properties native_props;
	uint64_t global_mem_bytes;
	uint32_t host_mem_type;
	int host_mem_coherent;
};

/* Singleton OpenCL platform backed by one VkInstance. */
struct _cl_platform_id {
	uint32_t magic;
	VkInstance instance;
	PFN_vkGetPhysicalDeviceNativeComputePropertiesZEDBSD fn_get_native_props;
	uint32_t device_count;
	struct _cl_device_id devices[OCL_MAX_DEVICES];
};

/* OpenCL context wrapping one VkDevice and one compute VkQueue. */
struct _cl_context {
	uint32_t magic;
	uint32_t refcount;
	pthread_mutex_t lock;
	cl_device_id device;
	VkDevice vk_device;
	VkQueue vk_queue;
	PFN_vkCreateNativePipelineZEDBSD fn_create_pipeline;
	PFN_vkGetBufferNativeAddressZEDBSD fn_get_buffer_addr;
	PFN_vkCmdDispatchNativeZEDBSD fn_cmd_dispatch_native;
	cl_context_properties *properties;
	size_t properties_count;
	int lost;
};

/* OpenCL buffer backed by host-visible coherent VkBuffer + VkDeviceMemory. */
struct _cl_mem {
	uint32_t magic;
	uint32_t refcount;
	pthread_mutex_t lock;
	cl_context context;
	cl_mem_flags flags;
	size_t size;
	VkBuffer buffer;
	VkDeviceMemory memory;
	void *mapped;
	uint64_t gpu_addr;
};

/* One compiled kernel inside a program. */
struct ocl_program_kernel {
	struct ocl_front_kernel_info info;
	uint8_t *blob;
	size_t blob_bytes;
	VkPipeline pipeline;
};

/* OpenCL program holding SPIR-V IL and/or native binaries + VkPipelines. */
struct _cl_program {
	uint32_t magic;
	uint32_t refcount;
	pthread_mutex_t lock;
	cl_context context;
	uint32_t *il_words;
	size_t il_word_count;
	uint8_t *binary;
	size_t binary_bytes;
	cl_build_status build_status;
	char build_options[256];
	char build_log[OCL_BUILD_LOG_MAX];
	uint32_t attached_kernels;
	uint32_t kernel_count;
	struct ocl_program_kernel kernels[OCL_MAX_KERNELS];
};

/* OpenCL kernel with mutable argument values snapshotted at enqueue time. */
struct _cl_kernel {
	uint32_t magic;
	uint32_t refcount;
	pthread_mutex_t lock;
	cl_program program;
	uint32_t kernel_index;
	uint8_t push_args[OCL_MAX_PUSH_BYTES];
	uint8_t arg_set[OCL_FRONT_MAX_ARGS];
	uint32_t local_arg_bytes[OCL_FRONT_MAX_ARGS];
	cl_mem bound_mems[OCL_FRONT_MAX_ARGS];
};

/* OpenCL event carrying execution status and monotonic timestamps. */
struct _cl_event {
	uint32_t magic;
	uint32_t refcount;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	cl_context context;
	cl_command_queue queue;
	cl_command_type type;
	cl_int status;
	int profiling_enabled;
	uint64_t time_queued;
	uint64_t time_submit;
	uint64_t time_start;
	uint64_t time_end;
};

/* Queued command kinds executed by a command queue's worker thread. */
enum ocl_cmd_kind {
	OCL_CMD_WRITE_BUFFER = 1,
	OCL_CMD_READ_BUFFER = 2,
	OCL_CMD_NDRANGE = 3
};

/* One command queued onto a command queue. */
struct ocl_cmd {
	struct ocl_cmd *next;
	enum ocl_cmd_kind kind;
	cl_event event;
	uint32_t wait_count;
	cl_event *wait_events;

	/* Buffer transfer fields. */
	cl_mem mem;
	size_t offset;
	size_t size;
	void *host_ptr;

	/* NDRange fields (snapshotted at enqueue time). */
	cl_program program;
	cl_kernel kernel;
	VkPipeline pipeline;
	uint32_t local_size[3];
	uint32_t groups[3];
	uint64_t global_offset[3];
	uint64_t global_size[3];
	uint32_t shared_bytes;
	uint32_t push_bytes;
	uint8_t push_data[OCL_MAX_PUSH_BYTES];
	uint32_t bound_mem_count;
	cl_mem bound_mems[OCL_FRONT_MAX_ARGS];
};

/* OpenCL command queue with one dedicated worker thread. */
struct _cl_command_queue {
	uint32_t magic;
	uint32_t refcount;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	pthread_cond_t idle_cond;
	cl_context context;
	cl_device_id device;
	cl_command_queue_properties properties;
	VkCommandPool pool;
	VkCommandBuffer cmdbuf;
	VkFence fence;
	struct ocl_cmd *head;
	struct ocl_cmd *tail;
	int active;
	int shutdown;
	int self_destroy;
	pthread_t worker;
};

/* Shared internal helpers across API implementation files. */
cl_platform_id ocl_platform_get(void);
uint64_t ocl_now_ns(void);
cl_int ocl_copy_info(const void *src, size_t src_size, size_t param_value_size, void *param_value, size_t *param_value_size_ret);
int ocl_context_is_lost(cl_context context);
void ocl_context_mark_lost(cl_context context);

cl_event ocl_event_create(cl_context context, cl_command_queue queue, cl_command_type type);
void ocl_event_set_status(cl_event event, cl_int status);
cl_int ocl_event_wait_one(cl_event event);

cl_int ocl_queue_submit_cmd(cl_command_queue queue, struct ocl_cmd *cmd);
void ocl_cmd_free(struct ocl_cmd *cmd);
cl_int ocl_mem_sync_host(cl_context ctx, cl_mem mem, int is_flush);

#endif /* LIBOPENCL_API_OCL_INTERNAL_H */
