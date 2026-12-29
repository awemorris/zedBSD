/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL device enumeration and property queries.
 */

#include "ocl-internal.h"

#include <string.h>

CL_API_ENTRY cl_int CL_API_CALL
clGetDeviceIDs(
	cl_platform_id platform,
	cl_device_type device_type,
	cl_uint num_entries,
	cl_device_id *devices,
	cl_uint *num_devices)
{
	cl_platform_id plat;
	cl_device_type known_mask;
	cl_uint count;
	cl_uint index;

	plat = ocl_platform_get();
	if (platform != NULL && platform != plat)
		return CL_INVALID_PLATFORM;
	if ((devices == NULL && num_devices == NULL) ||
	    (devices != NULL && num_entries == 0U))
		return CL_INVALID_VALUE;

	known_mask = CL_DEVICE_TYPE_DEFAULT | CL_DEVICE_TYPE_CPU | CL_DEVICE_TYPE_GPU |
	    CL_DEVICE_TYPE_ACCELERATOR | CL_DEVICE_TYPE_CUSTOM;
	if (device_type != CL_DEVICE_TYPE_ALL &&
	    (device_type == 0ULL || (device_type & ~known_mask) != 0ULL))
		return CL_INVALID_DEVICE_TYPE;

	if ((device_type & (CL_DEVICE_TYPE_GPU | CL_DEVICE_TYPE_DEFAULT)) == 0ULL) {
		if (num_devices != NULL)
			*num_devices = 0U;
		return CL_DEVICE_NOT_FOUND;
	}

	if (plat->device_count == 0U) {
		if (num_devices != NULL)
			*num_devices = 0U;
		return CL_DEVICE_NOT_FOUND;
	}

	count = plat->device_count;
	if (num_devices != NULL)
		*num_devices = count;
	if (devices != NULL) {
		for (index = 0U; index < count && index < num_entries; index++)
			devices[index] = &plat->devices[index];
	}
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clGetDeviceInfo(
	cl_device_id device,
	cl_device_info param_name,
	size_t param_value_size,
	void *param_value,
	size_t *param_value_size_ret)
{
	cl_device_type dev_type;
	cl_uint u32;
	cl_ulong u64;
	cl_bool bval;
	size_t sz;
	size_t sizes[3];
	cl_device_local_mem_type lmem;
	cl_device_exec_capabilities exec_caps;
	cl_command_queue_properties qprops;
	cl_version ver;
	const char *str;

	if (device == NULL || device->magic != OCL_MAGIC_DEVICE)
		return CL_INVALID_DEVICE;

	switch (param_name) {
	case CL_DEVICE_TYPE:
		dev_type = CL_DEVICE_TYPE_GPU | CL_DEVICE_TYPE_DEFAULT;
		return ocl_copy_info(&dev_type, sizeof(dev_type), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_VENDOR_ID:
		u32 = device->vk_props.vendorID;
		return ocl_copy_info(&u32, sizeof(u32), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_MAX_COMPUTE_UNITS:
		u32 = 1U;
		return ocl_copy_info(&u32, sizeof(u32), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_MAX_WORK_ITEM_DIMENSIONS:
		u32 = 3U;
		return ocl_copy_info(&u32, sizeof(u32), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_MAX_WORK_GROUP_SIZE:
		sz = (size_t)device->native_props.max_local_invocations;
		return ocl_copy_info(&sz, sizeof(sz), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_MAX_WORK_ITEM_SIZES:
		sizes[0] = (size_t)device->native_props.max_local_size[0];
		sizes[1] = (size_t)device->native_props.max_local_size[1];
		sizes[2] = (size_t)device->native_props.max_local_size[2];
		return ocl_copy_info(sizes, sizeof(sizes), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_ADDRESS_BITS:
		u32 = device->native_props.address_bits;
		return ocl_copy_info(&u32, sizeof(u32), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_MAX_MEM_ALLOC_SIZE:
		u64 = device->global_mem_bytes / 2ULL;
		if (u64 < 64ULL * 1024ULL * 1024ULL)
			u64 = device->global_mem_bytes;
		return ocl_copy_info(&u64, sizeof(u64), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_GLOBAL_MEM_SIZE:
		u64 = device->global_mem_bytes;
		return ocl_copy_info(&u64, sizeof(u64), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_IMAGE_SUPPORT:
		bval = CL_FALSE;
		return ocl_copy_info(&bval, sizeof(bval), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_MAX_PARAMETER_SIZE:
		sz = (size_t)device->native_props.max_push_bytes;
		if (sz > OCL_FRONT_PUSH_ARGS_OFFSET)
			sz -= OCL_FRONT_PUSH_ARGS_OFFSET;
		return ocl_copy_info(&sz, sizeof(sz), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_MEM_BASE_ADDR_ALIGN:
		u32 = 2048U;
		return ocl_copy_info(&u32, sizeof(u32), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_LOCAL_MEM_TYPE:
		lmem = device->native_props.max_shared_bytes != 0U ? CL_LOCAL : CL_NONE;
		return ocl_copy_info(&lmem, sizeof(lmem), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_LOCAL_MEM_SIZE:
		u64 = (cl_ulong)device->native_props.max_shared_bytes;
		return ocl_copy_info(&u64, sizeof(u64), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_ENDIAN_LITTLE:
		bval = CL_TRUE;
		return ocl_copy_info(&bval, sizeof(bval), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_AVAILABLE:
		bval = CL_TRUE;
		return ocl_copy_info(&bval, sizeof(bval), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_COMPILER_AVAILABLE:
		bval = CL_FALSE;
		return ocl_copy_info(&bval, sizeof(bval), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_LINKER_AVAILABLE:
		bval = CL_FALSE;
		return ocl_copy_info(&bval, sizeof(bval), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_EXECUTION_CAPABILITIES:
		exec_caps = CL_EXEC_KERNEL;
		return ocl_copy_info(&exec_caps, sizeof(exec_caps), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_QUEUE_ON_HOST_PROPERTIES:
		qprops = CL_QUEUE_PROFILING_ENABLE;
		return ocl_copy_info(&qprops, sizeof(qprops), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_NAME:
		str = device->vk_props.deviceName[0] != '\0' ? device->vk_props.deviceName : "zedBSD GPU";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_VENDOR:
		str = "zedBSD";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_DRIVER_VERSION:
		str = "0.1";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_PROFILE:
		str = "FULL_PROFILE";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_VERSION:
		str = "OpenCL 3.0 zedBSD";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_OPENCL_C_VERSION:
		str = "OpenCL C 1.2 ";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_IL_VERSION:
		str = "SPIR-V_1.5";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_EXTENSIONS:
		str = "cl_khr_il_program";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_PLATFORM:
		return ocl_copy_info(&device->platform, sizeof(device->platform), param_value_size, param_value, param_value_size_ret);
	case CL_DEVICE_NUMERIC_VERSION:
		ver = CL_MAKE_VERSION(3U, 0U, 0U);
		return ocl_copy_info(&ver, sizeof(ver), param_value_size, param_value, param_value_size_ret);
	default:
		return CL_INVALID_VALUE;
	}
}
