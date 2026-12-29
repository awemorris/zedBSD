/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL kernel objects and argument binding into the native push block.
 */

#include "ocl-internal.h"

#include <stdlib.h>
#include <string.h>

CL_API_ENTRY cl_kernel CL_API_CALL
clCreateKernel(
	cl_program program,
	const char *kernel_name,
	cl_int *errcode_ret)
{
	cl_kernel kern;
	uint32_t index;
	uint32_t found;

	if (program == NULL || program->magic != OCL_MAGIC_PROGRAM) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_PROGRAM;
		return NULL;
	}
	if (kernel_name == NULL || kernel_name[0] == '\0') {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_VALUE;
		return NULL;
	}

	/* Allocates the kernel record before taking the program lock. */
	kern = calloc(1U, sizeof(*kern));
	if (kern == NULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_OUT_OF_HOST_MEMORY;
		return NULL;
	}

	/* Looks up the named kernel and attaches it atomically under program->lock. */
	pthread_mutex_lock(&program->lock);
	if (program->build_status != CL_BUILD_SUCCESS || program->kernel_count == 0U) {
		pthread_mutex_unlock(&program->lock);
		free(kern);
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_PROGRAM_EXECUTABLE;
		return NULL;
	}

	found = UINT32_MAX;
	for (index = 0U; index < program->kernel_count; index++) {
		if (strcmp(program->kernels[index].info.name, kernel_name) == 0) {
			found = index;
			break;
		}
	}
	if (found == UINT32_MAX) {
		pthread_mutex_unlock(&program->lock);
		free(kern);
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_KERNEL_NAME;
		return NULL;
	}

	program->attached_kernels++;
	program->refcount++;
	pthread_mutex_unlock(&program->lock);

	kern->magic = OCL_MAGIC_KERNEL;
	kern->refcount = 1U;
	kern->program = program;
	kern->kernel_index = found;
	pthread_mutex_init(&kern->lock, NULL);

	if (errcode_ret != NULL)
		*errcode_ret = CL_SUCCESS;
	return kern;
}

CL_API_ENTRY cl_int CL_API_CALL
clSetKernelArg(
	cl_kernel kernel,
	cl_uint arg_index,
	size_t arg_size,
	const void *arg_value)
{
	const struct ocl_front_kernel_info *info;
	const struct ocl_front_arg *arg;
	cl_mem mem;
	cl_mem old_mem;
	uint64_t addr64;
	uint32_t addr32;

	if (kernel == NULL || kernel->magic != OCL_MAGIC_KERNEL)
		return CL_INVALID_KERNEL;

	info = &kernel->program->kernels[kernel->kernel_index].info;
	if (arg_index >= info->arg_count)
		return CL_INVALID_ARG_INDEX;

	arg = &info->args[arg_index];
	old_mem = NULL;
	pthread_mutex_lock(&kernel->lock);

	if (arg->kind == OCL_ARG_GLOBAL_PTR) {
		if (arg_size != sizeof(cl_mem)) {
			pthread_mutex_unlock(&kernel->lock);
			return CL_INVALID_ARG_SIZE;
		}
		mem = NULL;
		if (arg_value != NULL)
			memcpy(&mem, arg_value, sizeof(mem));
		if (mem != NULL) {
			if (mem->magic != OCL_MAGIC_MEM || mem->context != kernel->program->context) {
				pthread_mutex_unlock(&kernel->lock);
				return CL_INVALID_MEM_OBJECT;
			}
			addr64 = mem->gpu_addr;
		} else {
			addr64 = 0ULL;
		}
		if (arg->push_offset > OCL_MAX_PUSH_BYTES ||
		    arg->size > OCL_MAX_PUSH_BYTES - arg->push_offset ||
		    arg->push_offset > info->push_bytes ||
		    arg->size > info->push_bytes - arg->push_offset) {
			pthread_mutex_unlock(&kernel->lock);
			return CL_INVALID_VALUE;
		}
		if (arg->size == 8U) {
			memcpy(kernel->push_args + arg->push_offset, &addr64, 8U);
		} else if (arg->size == 4U) {
			addr32 = (uint32_t)addr64;
			memcpy(kernel->push_args + arg->push_offset, &addr32, 4U);
		} else {
			pthread_mutex_unlock(&kernel->lock);
			return CL_INVALID_ARG_SIZE;
		}
		if (mem != NULL)
			(void)clRetainMemObject(mem);
		old_mem = kernel->bound_mems[arg_index];
		kernel->bound_mems[arg_index] = mem;
		kernel->arg_set[arg_index] = 1U;
	} else if (arg->kind == OCL_ARG_LOCAL_PTR) {
		if (arg_value != NULL) {
			pthread_mutex_unlock(&kernel->lock);
			return CL_INVALID_ARG_VALUE;
		}
		if (arg_size == 0U || arg_size > (size_t)UINT32_MAX) {
			pthread_mutex_unlock(&kernel->lock);
			return CL_INVALID_ARG_SIZE;
		}
		kernel->local_arg_bytes[arg_index] = (uint32_t)arg_size;
		kernel->arg_set[arg_index] = 1U;
	} else {
		if (arg_value == NULL) {
			pthread_mutex_unlock(&kernel->lock);
			return CL_INVALID_ARG_VALUE;
		}
		if (arg_size != (size_t)arg->size ||
		    arg->push_offset > OCL_MAX_PUSH_BYTES ||
		    arg->size > OCL_MAX_PUSH_BYTES - arg->push_offset ||
		    arg->push_offset > info->push_bytes ||
		    arg->size > info->push_bytes - arg->push_offset) {
			pthread_mutex_unlock(&kernel->lock);
			return CL_INVALID_ARG_SIZE;
		}
		memcpy(kernel->push_args + arg->push_offset, arg_value, arg_size);
		kernel->arg_set[arg_index] = 1U;
	}

	pthread_mutex_unlock(&kernel->lock);
	if (old_mem != NULL)
		(void)clReleaseMemObject(old_mem);
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clRetainKernel(
	cl_kernel kernel)
{
	if (kernel == NULL || kernel->magic != OCL_MAGIC_KERNEL)
		return CL_INVALID_KERNEL;

	pthread_mutex_lock(&kernel->lock);
	kernel->refcount++;
	pthread_mutex_unlock(&kernel->lock);
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clReleaseKernel(
	cl_kernel kernel)
{
	uint32_t remaining;
	cl_program prog;

	if (kernel == NULL || kernel->magic != OCL_MAGIC_KERNEL)
		return CL_INVALID_KERNEL;

	pthread_mutex_lock(&kernel->lock);
	if (kernel->refcount > 0U)
		kernel->refcount--;
	remaining = kernel->refcount;
	pthread_mutex_unlock(&kernel->lock);

	if (remaining == 0U) {
		uint32_t idx;

		prog = kernel->program;
		kernel->magic = 0U;
		for (idx = 0U; idx < OCL_FRONT_MAX_ARGS; idx++) {
			if (kernel->bound_mems[idx] != NULL)
				(void)clReleaseMemObject(kernel->bound_mems[idx]);
		}
		pthread_mutex_destroy(&kernel->lock);
		free(kernel);
		pthread_mutex_lock(&prog->lock);
		if (prog->attached_kernels > 0U)
			prog->attached_kernels--;
		pthread_mutex_unlock(&prog->lock);
		(void)clReleaseProgram(prog);
	}
	return CL_SUCCESS;
}
