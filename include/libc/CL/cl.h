/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL 3.0 core API declarations for zedBSD libOpenCL.
 *
 * Numeric constants and ABI signatures follow the Khronos OpenCL 3.0
 * specification; only the functions implemented by libOpenCL are declared.
 */

#ifndef CL_CL_H_
#define CL_CL_H_

#include <CL/cl_platform.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque OpenCL object handles. */
typedef struct _cl_platform_id		*cl_platform_id;
typedef struct _cl_device_id		*cl_device_id;
typedef struct _cl_context		*cl_context;
typedef struct _cl_command_queue	*cl_command_queue;
typedef struct _cl_mem			*cl_mem;
typedef struct _cl_program		*cl_program;
typedef struct _cl_kernel		*cl_kernel;
typedef struct _cl_event		*cl_event;

/* OpenCL scalar and bitfield typedefs. */
typedef cl_uint		cl_bool;
typedef cl_ulong	cl_bitfield;
typedef cl_ulong	cl_properties;
typedef cl_bitfield	cl_device_type;
typedef cl_uint		cl_platform_info;
typedef cl_uint		cl_device_info;
typedef cl_bitfield	cl_device_exec_capabilities;
typedef cl_uint		cl_device_local_mem_type;
typedef cl_bitfield	cl_command_queue_properties;
typedef intptr_t	cl_context_properties;
typedef cl_uint		cl_context_info;
typedef cl_properties	cl_queue_properties;
typedef cl_uint		cl_command_queue_info;
typedef cl_bitfield	cl_mem_flags;
typedef cl_uint		cl_program_info;
typedef cl_uint		cl_program_build_info;
typedef cl_uint		cl_program_binary_type;
typedef cl_int		cl_build_status;
typedef cl_uint		cl_kernel_info;
typedef cl_uint		cl_event_info;
typedef cl_uint		cl_command_type;
typedef cl_uint		cl_profiling_info;
typedef cl_uint		cl_version;

/* Packed numeric version encoding (OpenCL 3.0). */
#define CL_VERSION_MAJOR_BITS		10U
#define CL_VERSION_MINOR_BITS		10U
#define CL_VERSION_PATCH_BITS		12U
#define CL_MAKE_VERSION(major, minor, patch) \
	(((((cl_version)(major)) & 0x3ffU) << 22) | \
	 ((((cl_version)(minor)) & 0x3ffU) << 12) | \
	 (((cl_version)(patch)) & 0xfffU))

/* Error codes. */
#define CL_SUCCESS					0
#define CL_DEVICE_NOT_FOUND				(-1)
#define CL_DEVICE_NOT_AVAILABLE				(-2)
#define CL_COMPILER_NOT_AVAILABLE			(-3)
#define CL_MEM_OBJECT_ALLOCATION_FAILURE		(-4)
#define CL_OUT_OF_RESOURCES				(-5)
#define CL_OUT_OF_HOST_MEMORY				(-6)
#define CL_PROFILING_INFO_NOT_AVAILABLE			(-7)
#define CL_MEM_COPY_OVERLAP				(-8)
#define CL_BUILD_PROGRAM_FAILURE			(-11)
#define CL_EXEC_STATUS_ERROR_FOR_EVENTS_IN_WAIT_LIST	(-14)
#define CL_INVALID_VALUE				(-30)
#define CL_INVALID_DEVICE_TYPE				(-31)
#define CL_INVALID_PLATFORM				(-32)
#define CL_INVALID_DEVICE				(-33)
#define CL_INVALID_CONTEXT				(-34)
#define CL_INVALID_QUEUE_PROPERTIES			(-35)
#define CL_INVALID_COMMAND_QUEUE			(-36)
#define CL_INVALID_HOST_PTR				(-37)
#define CL_INVALID_MEM_OBJECT				(-38)
#define CL_INVALID_BINARY				(-42)
#define CL_INVALID_BUILD_OPTIONS			(-43)
#define CL_INVALID_PROGRAM				(-44)
#define CL_INVALID_PROGRAM_EXECUTABLE			(-45)
#define CL_INVALID_KERNEL_NAME				(-46)
#define CL_INVALID_KERNEL_DEFINITION			(-47)
#define CL_INVALID_KERNEL				(-48)
#define CL_INVALID_ARG_INDEX				(-49)
#define CL_INVALID_ARG_VALUE				(-50)
#define CL_INVALID_ARG_SIZE				(-51)
#define CL_INVALID_KERNEL_ARGS				(-52)
#define CL_INVALID_WORK_DIMENSION			(-53)
#define CL_INVALID_WORK_GROUP_SIZE			(-54)
#define CL_INVALID_WORK_ITEM_SIZE			(-55)
#define CL_INVALID_GLOBAL_OFFSET			(-56)
#define CL_INVALID_EVENT_WAIT_LIST			(-57)
#define CL_INVALID_EVENT				(-58)
#define CL_INVALID_OPERATION				(-59)
#define CL_INVALID_BUFFER_SIZE				(-61)
#define CL_INVALID_GLOBAL_WORK_SIZE			(-63)
#define CL_INVALID_PROPERTY				(-64)

/* Boolean values. */
#define CL_FALSE			0U
#define CL_TRUE				1U
#define CL_BLOCKING			CL_TRUE
#define CL_NON_BLOCKING			CL_FALSE

/* Platform queries. */
#define CL_PLATFORM_PROFILE		0x0900U
#define CL_PLATFORM_VERSION		0x0901U
#define CL_PLATFORM_NAME		0x0902U
#define CL_PLATFORM_VENDOR		0x0903U
#define CL_PLATFORM_EXTENSIONS		0x0904U
#define CL_PLATFORM_NUMERIC_VERSION	0x0906U

/* Device types. */
#define CL_DEVICE_TYPE_DEFAULT		(1ULL << 0)
#define CL_DEVICE_TYPE_CPU		(1ULL << 1)
#define CL_DEVICE_TYPE_GPU		(1ULL << 2)
#define CL_DEVICE_TYPE_ACCELERATOR	(1ULL << 3)
#define CL_DEVICE_TYPE_CUSTOM		(1ULL << 4)
#define CL_DEVICE_TYPE_ALL		0xFFFFFFFFULL

/* Device queries. */
#define CL_DEVICE_TYPE				0x1000U
#define CL_DEVICE_VENDOR_ID			0x1001U
#define CL_DEVICE_MAX_COMPUTE_UNITS		0x1002U
#define CL_DEVICE_MAX_WORK_ITEM_DIMENSIONS	0x1003U
#define CL_DEVICE_MAX_WORK_GROUP_SIZE		0x1004U
#define CL_DEVICE_MAX_WORK_ITEM_SIZES		0x1005U
#define CL_DEVICE_ADDRESS_BITS			0x100DU
#define CL_DEVICE_MAX_MEM_ALLOC_SIZE		0x1010U
#define CL_DEVICE_IMAGE_SUPPORT			0x1016U
#define CL_DEVICE_MAX_PARAMETER_SIZE		0x1017U
#define CL_DEVICE_MEM_BASE_ADDR_ALIGN		0x1019U
#define CL_DEVICE_GLOBAL_MEM_SIZE		0x101FU
#define CL_DEVICE_LOCAL_MEM_TYPE		0x1022U
#define CL_DEVICE_LOCAL_MEM_SIZE		0x1023U
#define CL_DEVICE_ENDIAN_LITTLE			0x1026U
#define CL_DEVICE_AVAILABLE			0x1027U
#define CL_DEVICE_COMPILER_AVAILABLE		0x1028U
#define CL_DEVICE_EXECUTION_CAPABILITIES	0x1029U
#define CL_DEVICE_QUEUE_PROPERTIES		0x102AU
#define CL_DEVICE_QUEUE_ON_HOST_PROPERTIES	0x102AU
#define CL_DEVICE_NAME				0x102BU
#define CL_DEVICE_VENDOR			0x102CU
#define CL_DRIVER_VERSION			0x102DU
#define CL_DEVICE_PROFILE			0x102EU
#define CL_DEVICE_VERSION			0x102FU
#define CL_DEVICE_EXTENSIONS			0x1030U
#define CL_DEVICE_PLATFORM			0x1031U
#define CL_DEVICE_OPENCL_C_VERSION		0x103DU
#define CL_DEVICE_LINKER_AVAILABLE		0x103EU
#define CL_DEVICE_IL_VERSION			0x105BU
#define CL_DEVICE_NUMERIC_VERSION		0x105EU

/* Local memory types. */
#define CL_NONE				0x0U
#define CL_LOCAL			0x1U
#define CL_GLOBAL			0x2U

/* Device execution capabilities. */
#define CL_EXEC_KERNEL			(1ULL << 0)

/* Context queries and properties. */
#define CL_CONTEXT_REFERENCE_COUNT	0x1080U
#define CL_CONTEXT_DEVICES		0x1081U
#define CL_CONTEXT_PROPERTIES		0x1082U
#define CL_CONTEXT_NUM_DEVICES		0x1083U
#define CL_CONTEXT_PLATFORM		0x1084U

/* Command queue properties and queries. */
#define CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE	(1ULL << 0)
#define CL_QUEUE_PROFILING_ENABLE		(1ULL << 1)
#define CL_QUEUE_CONTEXT			0x1090U
#define CL_QUEUE_DEVICE				0x1091U
#define CL_QUEUE_REFERENCE_COUNT		0x1092U
#define CL_QUEUE_PROPERTIES			0x1093U

/* Buffer creation flags. */
#define CL_MEM_READ_WRITE		(1ULL << 0)
#define CL_MEM_WRITE_ONLY		(1ULL << 1)
#define CL_MEM_READ_ONLY		(1ULL << 2)
#define CL_MEM_USE_HOST_PTR		(1ULL << 3)
#define CL_MEM_ALLOC_HOST_PTR		(1ULL << 4)
#define CL_MEM_COPY_HOST_PTR		(1ULL << 5)
#define CL_MEM_HOST_WRITE_ONLY		(1ULL << 7)
#define CL_MEM_HOST_READ_ONLY		(1ULL << 8)
#define CL_MEM_HOST_NO_ACCESS		(1ULL << 9)

/* Program queries and build status. */
#define CL_PROGRAM_REFERENCE_COUNT	0x1160U
#define CL_PROGRAM_CONTEXT		0x1161U
#define CL_PROGRAM_NUM_DEVICES		0x1162U
#define CL_PROGRAM_DEVICES		0x1163U
#define CL_PROGRAM_SOURCE		0x1164U
#define CL_PROGRAM_BINARY_SIZES		0x1165U
#define CL_PROGRAM_BINARIES		0x1166U
#define CL_PROGRAM_NUM_KERNELS		0x1167U
#define CL_PROGRAM_KERNEL_NAMES		0x1168U
#define CL_PROGRAM_IL			0x1169U

#define CL_PROGRAM_BUILD_STATUS		0x1181U
#define CL_PROGRAM_BUILD_OPTIONS	0x1182U
#define CL_PROGRAM_BUILD_LOG		0x1183U
#define CL_PROGRAM_BINARY_TYPE		0x1184U

#define CL_BUILD_SUCCESS		0
#define CL_BUILD_NONE			(-1)
#define CL_BUILD_ERROR			(-2)
#define CL_BUILD_IN_PROGRESS		(-3)

#define CL_PROGRAM_BINARY_TYPE_NONE		0x0U
#define CL_PROGRAM_BINARY_TYPE_EXECUTABLE	0x4U

/* Event queries, command types, execution status and profiling queries. */
#define CL_EVENT_COMMAND_QUEUE			0x11D0U
#define CL_EVENT_COMMAND_TYPE			0x11D1U
#define CL_EVENT_REFERENCE_COUNT		0x11D2U
#define CL_EVENT_COMMAND_EXECUTION_STATUS	0x11D3U
#define CL_EVENT_CONTEXT			0x11D4U

#define CL_COMMAND_NDRANGE_KERNEL	0x11F0U
#define CL_COMMAND_READ_BUFFER		0x11F3U
#define CL_COMMAND_WRITE_BUFFER		0x11F4U

#define CL_COMPLETE			0x0
#define CL_RUNNING			0x1
#define CL_SUBMITTED			0x2
#define CL_QUEUED			0x3

#define CL_PROFILING_COMMAND_QUEUED	0x1280U
#define CL_PROFILING_COMMAND_SUBMIT	0x1281U
#define CL_PROFILING_COMMAND_START	0x1282U
#define CL_PROFILING_COMMAND_END	0x1283U
#define CL_PROFILING_COMMAND_COMPLETE	0x1284U

/* Platform API. */
extern CL_API_ENTRY cl_int CL_API_CALL
clGetPlatformIDs(cl_uint num_entries, cl_platform_id *platforms, cl_uint *num_platforms);

extern CL_API_ENTRY cl_int CL_API_CALL
clGetPlatformInfo(cl_platform_id platform, cl_platform_info param_name, size_t param_value_size, void *param_value, size_t *param_value_size_ret);

/* Device API. */
extern CL_API_ENTRY cl_int CL_API_CALL
clGetDeviceIDs(cl_platform_id platform, cl_device_type device_type, cl_uint num_entries, cl_device_id *devices, cl_uint *num_devices);

extern CL_API_ENTRY cl_int CL_API_CALL
clGetDeviceInfo(cl_device_id device, cl_device_info param_name, size_t param_value_size, void *param_value, size_t *param_value_size_ret);

/* Context API. */
extern CL_API_ENTRY cl_context CL_API_CALL
clCreateContext(const cl_context_properties *properties, cl_uint num_devices, const cl_device_id *devices, void (CL_CALLBACK *pfn_notify)(const char *, const void *, size_t, void *), void *user_data, cl_int *errcode_ret);

extern CL_API_ENTRY cl_int CL_API_CALL
clGetContextInfo(cl_context context, cl_context_info param_name, size_t param_value_size, void *param_value, size_t *param_value_size_ret);

extern CL_API_ENTRY cl_int CL_API_CALL
clRetainContext(cl_context context);

extern CL_API_ENTRY cl_int CL_API_CALL
clReleaseContext(cl_context context);

/* Command Queue API. */
extern CL_API_ENTRY cl_command_queue CL_API_CALL
clCreateCommandQueueWithProperties(cl_context context, cl_device_id device, const cl_queue_properties *properties, cl_int *errcode_ret);

extern CL_API_ENTRY cl_command_queue CL_API_CALL
clCreateCommandQueue(cl_context context, cl_device_id device, cl_command_queue_properties properties, cl_int *errcode_ret);

extern CL_API_ENTRY cl_int CL_API_CALL
clRetainCommandQueue(cl_command_queue command_queue);

extern CL_API_ENTRY cl_int CL_API_CALL
clReleaseCommandQueue(cl_command_queue command_queue);

/* Memory Object API. */
extern CL_API_ENTRY cl_mem CL_API_CALL
clCreateBuffer(cl_context context, cl_mem_flags flags, size_t size, void *host_ptr, cl_int *errcode_ret);

extern CL_API_ENTRY cl_int CL_API_CALL
clRetainMemObject(cl_mem memobj);

extern CL_API_ENTRY cl_int CL_API_CALL
clReleaseMemObject(cl_mem memobj);

/* Program Object API. */
extern CL_API_ENTRY cl_program CL_API_CALL
clCreateProgramWithIL(cl_context context, const void *il, size_t length, cl_int *errcode_ret);

extern CL_API_ENTRY cl_program CL_API_CALL
clCreateProgramWithBinary(cl_context context, cl_uint num_devices, const cl_device_id *device_list, const size_t *lengths, const unsigned char **binaries, cl_int *binary_status, cl_int *errcode_ret);

extern CL_API_ENTRY cl_int CL_API_CALL
clBuildProgram(cl_program program, cl_uint num_devices, const cl_device_id *device_list, const char *options, void (CL_CALLBACK *pfn_notify)(cl_program, void *), void *user_data);

extern CL_API_ENTRY cl_int CL_API_CALL
clGetProgramInfo(cl_program program, cl_program_info param_name, size_t param_value_size, void *param_value, size_t *param_value_size_ret);

extern CL_API_ENTRY cl_int CL_API_CALL
clGetProgramBuildInfo(cl_program program, cl_device_id device, cl_program_build_info param_name, size_t param_value_size, void *param_value, size_t *param_value_size_ret);

extern CL_API_ENTRY cl_int CL_API_CALL
clRetainProgram(cl_program program);

extern CL_API_ENTRY cl_int CL_API_CALL
clReleaseProgram(cl_program program);

/* Kernel Object API. */
extern CL_API_ENTRY cl_kernel CL_API_CALL
clCreateKernel(cl_program program, const char *kernel_name, cl_int *errcode_ret);

extern CL_API_ENTRY cl_int CL_API_CALL
clSetKernelArg(cl_kernel kernel, cl_uint arg_index, size_t arg_size, const void *arg_value);

extern CL_API_ENTRY cl_int CL_API_CALL
clRetainKernel(cl_kernel kernel);

extern CL_API_ENTRY cl_int CL_API_CALL
clReleaseKernel(cl_kernel kernel);

/* Enqueue, Synchronization and Event API. */
extern CL_API_ENTRY cl_int CL_API_CALL
clEnqueueWriteBuffer(cl_command_queue command_queue, cl_mem buffer, cl_bool blocking_write, size_t offset, size_t size, const void *ptr, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event);

extern CL_API_ENTRY cl_int CL_API_CALL
clEnqueueReadBuffer(cl_command_queue command_queue, cl_mem buffer, cl_bool blocking_read, size_t offset, size_t size, void *ptr, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event);

extern CL_API_ENTRY cl_int CL_API_CALL
clEnqueueNDRangeKernel(cl_command_queue command_queue, cl_kernel kernel, cl_uint work_dim, const size_t *global_work_offset, const size_t *global_work_size, const size_t *local_work_size, cl_uint num_events_in_wait_list, const cl_event *event_wait_list, cl_event *event);

extern CL_API_ENTRY cl_int CL_API_CALL
clFlush(cl_command_queue command_queue);

extern CL_API_ENTRY cl_int CL_API_CALL
clFinish(cl_command_queue command_queue);

extern CL_API_ENTRY cl_int CL_API_CALL
clWaitForEvents(cl_uint num_events, const cl_event *event_list);

extern CL_API_ENTRY cl_int CL_API_CALL
clGetEventInfo(cl_event event, cl_event_info param_name, size_t param_value_size, void *param_value, size_t *param_value_size_ret);

extern CL_API_ENTRY cl_int CL_API_CALL
clGetEventProfilingInfo(cl_event event, cl_profiling_info param_name, size_t param_value_size, void *param_value, size_t *param_value_size_ret);

extern CL_API_ENTRY cl_int CL_API_CALL
clRetainEvent(cl_event event);

extern CL_API_ENTRY cl_int CL_API_CALL
clReleaseEvent(cl_event event);

#ifdef __cplusplus
}
#endif

#endif /* CL_CL_H_ */
