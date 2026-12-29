/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL vector scale-add test (clvadd): computes c[i] = a[i] * s + b[i]
 * on 1,048,576 float elements (or argv[1] elements) using precompiled
 * SPIR-V IL (Physical64 or Physical32 chosen from CL_DEVICE_ADDRESS_BITS)
 * and verifies every output element against the CPU reference.
 */

#include <CL/opencl.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLVADD_DEFAULT_N	1048576U
#define CLVADD_LOCAL_SIZE	64U

/* Precompiled SPIR-V IL (Physical64): vadd(a, b, c, s, n). */
static const uint32_t vadd64n_spv[] = {
	0x07230203U, 0x00010000U, 0x0006000eU, 0x0000002aU, 0x00000000U, 0x00020011U, 0x00000004U, 0x00020011U,
	0x00000005U, 0x00020011U, 0x00000006U, 0x00020011U, 0x0000000bU, 0x0005000bU, 0x00000001U, 0x6e65704fU,
	0x732e4c43U, 0x00006474U, 0x0003000eU, 0x00000002U, 0x00000002U, 0x0006000fU, 0x00000006U, 0x00000022U,
	0x64646176U, 0x00000000U, 0x00000005U, 0x00030003U, 0x00000003U, 0x000493e0U, 0x000b0005U, 0x00000005U,
	0x70735f5fU, 0x5f767269U, 0x6c697542U, 0x476e4974U, 0x61626f6cU, 0x766e496cU, 0x7461636fU, 0x496e6f69U,
	0x00000064U, 0x00040005U, 0x0000000bU, 0x64646176U, 0x00000000U, 0x000d0047U, 0x00000005U, 0x00000029U,
	0x70735f5fU, 0x5f767269U, 0x6c697542U, 0x476e4974U, 0x61626f6cU, 0x766e496cU, 0x7461636fU, 0x496e6f69U,
	0x00000064U, 0x00000001U, 0x00030047U, 0x00000005U, 0x00000016U, 0x00040047U, 0x00000005U, 0x0000000bU,
	0x0000001cU, 0x00060047U, 0x0000000bU, 0x00000029U, 0x64646176U, 0x00000000U, 0x00000000U, 0x00040047U,
	0x0000000cU, 0x00000026U, 0x00000005U, 0x00040047U, 0x0000000cU, 0x00000026U, 0x00000006U, 0x00040047U,
	0x0000000cU, 0x0000002cU, 0x00000004U, 0x00040047U, 0x0000000dU, 0x00000026U, 0x00000005U, 0x00040047U,
	0x0000000dU, 0x00000026U, 0x00000006U, 0x00040047U, 0x0000000dU, 0x0000002cU, 0x00000004U, 0x00040047U,
	0x0000000eU, 0x00000026U, 0x00000005U, 0x00040047U, 0x0000000eU, 0x0000002cU, 0x00000004U, 0x00040047U,
	0x00000023U, 0x00000026U, 0x00000005U, 0x00040047U, 0x00000023U, 0x00000026U, 0x00000006U, 0x00040047U,
	0x00000023U, 0x0000002cU, 0x00000004U, 0x00040047U, 0x00000024U, 0x00000026U, 0x00000005U, 0x00040047U,
	0x00000024U, 0x00000026U, 0x00000006U, 0x00040047U, 0x00000024U, 0x0000002cU, 0x00000004U, 0x00040047U,
	0x00000025U, 0x00000026U, 0x00000005U, 0x00040047U, 0x00000025U, 0x0000002cU, 0x00000004U, 0x00040015U,
	0x00000002U, 0x00000040U, 0x00000000U, 0x00040015U, 0x00000009U, 0x00000020U, 0x00000000U, 0x0005002bU,
	0x00000002U, 0x00000016U, 0x00000000U, 0x00000000U, 0x00040017U, 0x00000003U, 0x00000002U, 0x00000003U,
	0x00040020U, 0x00000004U, 0x00000001U, 0x00000003U, 0x00020013U, 0x00000006U, 0x00030016U, 0x00000007U,
	0x00000020U, 0x00040020U, 0x00000008U, 0x00000005U, 0x00000007U, 0x00080021U, 0x0000000aU, 0x00000006U,
	0x00000008U, 0x00000008U, 0x00000008U, 0x00000007U, 0x00000009U, 0x00020014U, 0x00000017U, 0x0004003bU,
	0x00000004U, 0x00000005U, 0x00000001U, 0x00030029U, 0x00000017U, 0x00000018U, 0x00050036U, 0x00000006U,
	0x0000000bU, 0x00000000U, 0x0000000aU, 0x00030037U, 0x00000008U, 0x0000000cU, 0x00030037U, 0x00000008U,
	0x0000000dU, 0x00030037U, 0x00000008U, 0x0000000eU, 0x00030037U, 0x00000007U, 0x0000000fU, 0x00030037U,
	0x00000009U, 0x00000010U, 0x000200f8U, 0x00000011U, 0x0006003dU, 0x00000003U, 0x00000014U, 0x00000005U,
	0x00000002U, 0x00000020U, 0x00050051U, 0x00000002U, 0x00000015U, 0x00000014U, 0x00000000U, 0x000600a9U,
	0x00000002U, 0x00000019U, 0x00000018U, 0x00000015U, 0x00000016U, 0x00040071U, 0x00000002U, 0x0000001aU,
	0x00000010U, 0x000500b0U, 0x00000017U, 0x0000001bU, 0x00000019U, 0x0000001aU, 0x000400faU, 0x0000001bU,
	0x00000012U, 0x00000013U, 0x000200f8U, 0x00000012U, 0x00050046U, 0x00000008U, 0x0000001cU, 0x0000000cU,
	0x00000019U, 0x0006003dU, 0x00000007U, 0x0000001dU, 0x0000001cU, 0x00000002U, 0x00000004U, 0x00050046U,
	0x00000008U, 0x0000001eU, 0x0000000dU, 0x00000019U, 0x0006003dU, 0x00000007U, 0x0000001fU, 0x0000001eU,
	0x00000002U, 0x00000004U, 0x0008000cU, 0x00000007U, 0x00000020U, 0x00000001U, 0x0000002aU, 0x0000001dU,
	0x0000000fU, 0x0000001fU, 0x00050046U, 0x00000008U, 0x00000021U, 0x0000000eU, 0x00000019U, 0x0005003eU,
	0x00000021U, 0x00000020U, 0x00000002U, 0x00000004U, 0x000200f9U, 0x00000013U, 0x000200f8U, 0x00000013U,
	0x000100fdU, 0x00010038U, 0x00050036U, 0x00000006U, 0x00000022U, 0x00000000U, 0x0000000aU, 0x00030037U,
	0x00000008U, 0x00000023U, 0x00030037U, 0x00000008U, 0x00000024U, 0x00030037U, 0x00000008U, 0x00000025U,
	0x00030037U, 0x00000007U, 0x00000026U, 0x00030037U, 0x00000009U, 0x00000027U, 0x000200f8U, 0x00000028U,
	0x00090039U, 0x00000006U, 0x00000029U, 0x0000000bU, 0x00000023U, 0x00000024U, 0x00000025U, 0x00000026U,
	0x00000027U, 0x000100fdU, 0x00010038U,
};

/* Precompiled SPIR-V IL (Physical32): vadd(a, b, c, s, n). */
static const uint32_t vadd32n_spv[] = {
	0x07230203U, 0x00010000U, 0x0006000eU, 0x00000028U, 0x00000000U, 0x00020011U, 0x00000004U, 0x00020011U,
	0x00000005U, 0x00020011U, 0x00000006U, 0x0005000bU, 0x00000001U, 0x6e65704fU, 0x732e4c43U, 0x00006474U,
	0x0003000eU, 0x00000001U, 0x00000002U, 0x0006000fU, 0x00000006U, 0x00000020U, 0x64646176U, 0x00000000U,
	0x00000005U, 0x00030003U, 0x00000003U, 0x000493e0U, 0x000b0005U, 0x00000005U, 0x70735f5fU, 0x5f767269U,
	0x6c697542U, 0x476e4974U, 0x61626f6cU, 0x766e496cU, 0x7461636fU, 0x496e6f69U, 0x00000064U, 0x00040005U,
	0x0000000aU, 0x64646176U, 0x00000000U, 0x00030005U, 0x0000000bU, 0x00000061U, 0x00030005U, 0x0000000cU,
	0x00000062U, 0x00030005U, 0x0000000dU, 0x00000063U, 0x00030005U, 0x0000000eU, 0x00000073U, 0x00030005U,
	0x0000000fU, 0x0000006eU, 0x00040005U, 0x00000010U, 0x72746e65U, 0x00000079U, 0x00040005U, 0x00000011U,
	0x742e6669U, 0x006e6568U, 0x00040005U, 0x00000012U, 0x652e6669U, 0x0000646eU, 0x00040005U, 0x00000018U,
	0x6c6c6163U, 0x00000000U, 0x00030005U, 0x00000019U, 0x00706d63U, 0x00050005U, 0x0000001aU, 0x61727261U,
	0x78646979U, 0x00000000U, 0x00050005U, 0x0000001cU, 0x61727261U, 0x78646979U, 0x00000031U, 0x00050005U,
	0x0000001fU, 0x61727261U, 0x78646979U, 0x00000032U, 0x00030005U, 0x00000021U, 0x00000061U, 0x00030005U,
	0x00000022U, 0x00000062U, 0x00030005U, 0x00000023U, 0x00000063U, 0x00030005U, 0x00000024U, 0x00000073U,
	0x00030005U, 0x00000025U, 0x0000006eU, 0x000d0047U, 0x00000005U, 0x00000029U, 0x70735f5fU, 0x5f767269U,
	0x6c697542U, 0x476e4974U, 0x61626f6cU, 0x766e496cU, 0x7461636fU, 0x496e6f69U, 0x00000064U, 0x00000001U,
	0x00030047U, 0x00000005U, 0x00000016U, 0x00040047U, 0x00000005U, 0x0000000bU, 0x0000001cU, 0x00060047U,
	0x0000000aU, 0x00000029U, 0x64646176U, 0x00000000U, 0x00000000U, 0x00040047U, 0x0000000bU, 0x00000026U,
	0x00000005U, 0x00040047U, 0x0000000bU, 0x00000026U, 0x00000006U, 0x00040047U, 0x0000000bU, 0x0000002cU,
	0x00000004U, 0x00040047U, 0x0000000cU, 0x00000026U, 0x00000005U, 0x00040047U, 0x0000000cU, 0x00000026U,
	0x00000006U, 0x00040047U, 0x0000000cU, 0x0000002cU, 0x00000004U, 0x00040047U, 0x0000000dU, 0x00000026U,
	0x00000005U, 0x00040047U, 0x0000000dU, 0x0000002cU, 0x00000004U, 0x00040047U, 0x00000021U, 0x00000026U,
	0x00000005U, 0x00040047U, 0x00000021U, 0x00000026U, 0x00000006U, 0x00040047U, 0x00000021U, 0x0000002cU,
	0x00000004U, 0x00040047U, 0x00000022U, 0x00000026U, 0x00000005U, 0x00040047U, 0x00000022U, 0x00000026U,
	0x00000006U, 0x00040047U, 0x00000022U, 0x0000002cU, 0x00000004U, 0x00040047U, 0x00000023U, 0x00000026U,
	0x00000005U, 0x00040047U, 0x00000023U, 0x0000002cU, 0x00000004U, 0x00040015U, 0x00000002U, 0x00000020U,
	0x00000000U, 0x0004002bU, 0x00000002U, 0x00000015U, 0x00000000U, 0x00040017U, 0x00000003U, 0x00000002U,
	0x00000003U, 0x00040020U, 0x00000004U, 0x00000001U, 0x00000003U, 0x00020013U, 0x00000006U, 0x00030016U,
	0x00000007U, 0x00000020U, 0x00040020U, 0x00000008U, 0x00000005U, 0x00000007U, 0x00080021U, 0x00000009U,
	0x00000006U, 0x00000008U, 0x00000008U, 0x00000008U, 0x00000007U, 0x00000002U, 0x00020014U, 0x00000016U,
	0x0004003bU, 0x00000004U, 0x00000005U, 0x00000001U, 0x00030029U, 0x00000016U, 0x00000017U, 0x00050036U,
	0x00000006U, 0x0000000aU, 0x00000000U, 0x00000009U, 0x00030037U, 0x00000008U, 0x0000000bU, 0x00030037U,
	0x00000008U, 0x0000000cU, 0x00030037U, 0x00000008U, 0x0000000dU, 0x00030037U, 0x00000007U, 0x0000000eU,
	0x00030037U, 0x00000002U, 0x0000000fU, 0x000200f8U, 0x00000010U, 0x0006003dU, 0x00000003U, 0x00000013U,
	0x00000005U, 0x00000002U, 0x00000010U, 0x00050051U, 0x00000002U, 0x00000014U, 0x00000013U, 0x00000000U,
	0x000600a9U, 0x00000002U, 0x00000018U, 0x00000017U, 0x00000014U, 0x00000015U, 0x000500b0U, 0x00000016U,
	0x00000019U, 0x00000018U, 0x0000000fU, 0x000400faU, 0x00000019U, 0x00000011U, 0x00000012U, 0x000200f8U,
	0x00000011U, 0x00050046U, 0x00000008U, 0x0000001aU, 0x0000000bU, 0x00000018U, 0x0006003dU, 0x00000007U,
	0x0000001bU, 0x0000001aU, 0x00000002U, 0x00000004U, 0x00050046U, 0x00000008U, 0x0000001cU, 0x0000000cU,
	0x00000018U, 0x0006003dU, 0x00000007U, 0x0000001dU, 0x0000001cU, 0x00000002U, 0x00000004U, 0x0008000cU,
	0x00000007U, 0x0000001eU, 0x00000001U, 0x0000002aU, 0x0000001bU, 0x0000000eU, 0x0000001dU, 0x00050046U,
	0x00000008U, 0x0000001fU, 0x0000000dU, 0x00000018U, 0x0005003eU, 0x0000001fU, 0x0000001eU, 0x00000002U,
	0x00000004U, 0x000200f9U, 0x00000012U, 0x000200f8U, 0x00000012U, 0x000100fdU, 0x00010038U, 0x00050036U,
	0x00000006U, 0x00000020U, 0x00000000U, 0x00000009U, 0x00030037U, 0x00000008U, 0x00000021U, 0x00030037U,
	0x00000008U, 0x00000022U, 0x00030037U, 0x00000008U, 0x00000023U, 0x00030037U, 0x00000007U, 0x00000024U,
	0x00030037U, 0x00000002U, 0x00000025U, 0x000200f8U, 0x00000026U, 0x00090039U, 0x00000006U, 0x00000027U,
	0x0000000aU, 0x00000021U, 0x00000022U, 0x00000023U, 0x00000024U, 0x00000025U, 0x000100fdU, 0x00010038U,
};

int
main(
	int argc,
	char **argv)
{
	cl_platform_id platform;
	cl_device_id device;
	cl_context context;
	cl_command_queue queue;
	cl_program program;
	cl_kernel kernel;
	cl_mem buf_a;
	cl_mem buf_b;
	cl_mem buf_c;
	cl_event ev;
	cl_uint num_platforms;
	cl_uint num_devices;
	cl_uint addr_bits;
	cl_int err;
	char dev_name[128];
	char build_log[1024];
	const void *il;
	size_t il_len;
	size_t n;
	size_t bytes;
	size_t global_sz;
	size_t local_sz;
	float *a;
	float *b;
	float *c;
	float scale;
	cl_uint n_u32;
	size_t i;
	size_t mismatches;
	cl_ulong t_start;
	cl_ulong t_end;

	n = CLVADD_DEFAULT_N;
	if (argc > 1) {
		unsigned long parsed;

		parsed = strtoul(argv[1], NULL, 10);
		if (parsed > 0UL && parsed <= 16777216UL)
			n = (size_t)parsed;
	}

	err = clGetPlatformIDs(1U, &platform, &num_platforms);
	if (err != CL_SUCCESS || num_platforms == 0U) {
		fprintf(stderr, "clvadd: clGetPlatformIDs failed (%d)\n", (int)err);
		return 1;
	}

	err = clGetDeviceIDs(platform, CL_DEVICE_TYPE_GPU, 1U, &device, &num_devices);
	if (err != CL_SUCCESS || num_devices == 0U) {
		fprintf(stderr, "clvadd: no OpenCL GPU device found (%d)\n", (int)err);
		return 1;
	}

	dev_name[0] = '\0';
	addr_bits = 64U;
	(void)clGetDeviceInfo(device, CL_DEVICE_NAME, sizeof(dev_name), dev_name, NULL);
	(void)clGetDeviceInfo(device, CL_DEVICE_ADDRESS_BITS, sizeof(addr_bits), &addr_bits, NULL);

	context = clCreateContext(NULL, 1U, &device, NULL, NULL, &err);
	if (context == NULL || err != CL_SUCCESS) {
		fprintf(stderr, "clvadd: clCreateContext failed (%d)\n", (int)err);
		return 1;
	}

	queue = clCreateCommandQueue(context, device, CL_QUEUE_PROFILING_ENABLE, &err);
	if (queue == NULL || err != CL_SUCCESS) {
		fprintf(stderr, "clvadd: clCreateCommandQueue failed (%d)\n", (int)err);
		(void)clReleaseContext(context);
		return 1;
	}

	if (addr_bits == 32U) {
		il = vadd32n_spv;
		il_len = sizeof(vadd32n_spv);
	} else {
		il = vadd64n_spv;
		il_len = sizeof(vadd64n_spv);
	}

	program = clCreateProgramWithIL(context, il, il_len, &err);
	if (program == NULL || err != CL_SUCCESS) {
		fprintf(stderr, "clvadd: clCreateProgramWithIL failed (%d)\n", (int)err);
		(void)clReleaseCommandQueue(queue);
		(void)clReleaseContext(context);
		return 1;
	}

	err = clBuildProgram(program, 1U, &device, NULL, NULL, NULL);
	if (err != CL_SUCCESS) {
		build_log[0] = '\0';
		(void)clGetProgramBuildInfo(program, device, CL_PROGRAM_BUILD_LOG, sizeof(build_log), build_log, NULL);
		fprintf(stderr, "clvadd: clBuildProgram failed (%d): %s\n", (int)err, build_log);
		(void)clReleaseProgram(program);
		(void)clReleaseCommandQueue(queue);
		(void)clReleaseContext(context);
		return 1;
	}

	kernel = clCreateKernel(program, "vadd", &err);
	if (kernel == NULL || err != CL_SUCCESS) {
		fprintf(stderr, "clvadd: clCreateKernel failed (%d)\n", (int)err);
		(void)clReleaseProgram(program);
		(void)clReleaseCommandQueue(queue);
		(void)clReleaseContext(context);
		return 1;
	}

	bytes = n * sizeof(float);
	a = malloc(bytes);
	b = malloc(bytes);
	c = malloc(bytes);
	if (a == NULL || b == NULL || c == NULL) {
		fprintf(stderr, "clvadd: out of host memory\n");
		free(a);
		free(b);
		free(c);
		(void)clReleaseKernel(kernel);
		(void)clReleaseProgram(program);
		(void)clReleaseCommandQueue(queue);
		(void)clReleaseContext(context);
		return 1;
	}

	for (i = 0U; i < n; i++) {
		a[i] = (float)(i & 1023U) * 0.25f - 10.0f;
		b[i] = (float)((i * 7U) & 511U) * 0.125f + 1.5f;
		c[i] = 0.0f;
	}
	scale = 2.5f;
	n_u32 = (cl_uint)n;

	buf_a = clCreateBuffer(context, CL_MEM_READ_ONLY, bytes, NULL, &err);
	buf_b = clCreateBuffer(context, CL_MEM_READ_ONLY, bytes, NULL, &err);
	buf_c = clCreateBuffer(context, CL_MEM_WRITE_ONLY, bytes, NULL, &err);
	if (buf_a == NULL || buf_b == NULL || buf_c == NULL) {
		fprintf(stderr, "clvadd: clCreateBuffer failed (%d)\n", (int)err);
		return 1;
	}

	err = clEnqueueWriteBuffer(queue, buf_a, CL_FALSE, 0U, bytes, a, 0U, NULL, NULL);
	err |= clEnqueueWriteBuffer(queue, buf_b, CL_FALSE, 0U, bytes, b, 0U, NULL, NULL);
	err |= clSetKernelArg(kernel, 0U, sizeof(cl_mem), &buf_a);
	err |= clSetKernelArg(kernel, 1U, sizeof(cl_mem), &buf_b);
	err |= clSetKernelArg(kernel, 2U, sizeof(cl_mem), &buf_c);
	err |= clSetKernelArg(kernel, 3U, sizeof(float), &scale);
	err |= clSetKernelArg(kernel, 4U, sizeof(cl_uint), &n_u32);
	if (err != CL_SUCCESS) {
		fprintf(stderr, "clvadd: setup failed (%d)\n", (int)err);
		return 1;
	}

	local_sz = CLVADD_LOCAL_SIZE;
	global_sz = ((n + local_sz - 1U) / local_sz) * local_sz;
	ev = NULL;
	err = clEnqueueNDRangeKernel(queue, kernel, 1U, NULL, &global_sz, &local_sz, 0U, NULL, &ev);
	if (err != CL_SUCCESS) {
		fprintf(stderr, "clvadd: clEnqueueNDRangeKernel failed (%d)\n", (int)err);
		return 1;
	}

	err = clEnqueueReadBuffer(queue, buf_c, CL_TRUE, 0U, bytes, c, 0U, NULL, NULL);
	if (err != CL_SUCCESS) {
		fprintf(stderr, "clvadd: clEnqueueReadBuffer failed (%d)\n", (int)err);
		return 1;
	}

	t_start = 0ULL;
	t_end = 0ULL;
	if (ev != NULL) {
		(void)clGetEventProfilingInfo(ev, CL_PROFILING_COMMAND_START, sizeof(t_start), &t_start, NULL);
		(void)clGetEventProfilingInfo(ev, CL_PROFILING_COMMAND_END, sizeof(t_end), &t_end, NULL);
		(void)clReleaseEvent(ev);
	}

	mismatches = 0U;
	for (i = 0U; i < n; i++) {
		float ref;
		float diff;

		ref = a[i] * scale + b[i];
		diff = fabsf(c[i] - ref);
		if (diff > 1e-4f) {
			if (mismatches < 5U)
				fprintf(stderr, "clvadd: mismatch at %lu: got %.6f, expected %.6f\n",
				    (unsigned long)i, (double)c[i], (double)ref);
			mismatches++;
		}
	}

	(void)clReleaseMemObject(buf_c);
	(void)clReleaseMemObject(buf_b);
	(void)clReleaseMemObject(buf_a);
	(void)clReleaseKernel(kernel);
	(void)clReleaseProgram(program);
	(void)clReleaseCommandQueue(queue);
	(void)clReleaseContext(context);
	free(c);
	free(b);
	free(a);

	if (mismatches != 0U) {
		fprintf(stderr, "clvadd: FAIL (%lu mismatches out of %lu)\n",
		    (unsigned long)mismatches, (unsigned long)n);
		return 1;
	}

	printf("clvadd: PASS (device=%s, %u-bit, n=%lu, time=%.3f ms)\n",
	    dev_name,
	    (unsigned)addr_bits,
	    (unsigned long)n,
	    (double)(t_end - t_start) / 1000000.0);
	return 0;
}
