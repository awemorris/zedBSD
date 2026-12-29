/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Native compute program blob builder for libOpenCL.
 *
 * Lowers a validated scalar compute IR (or an OpenCL Kernel SPIR-V module)
 * through the target GPU backend selected by struct gpu_native_properties
 * and packs the resulting machine code into a struct gpu_native_program blob
 * ready for vkCreateNativePipelineZEDBSD().
 */

#ifndef LIBOPENCL_NATIVE_OCL_NATIVE_H
#define LIBOPENCL_NATIVE_OCL_NATIVE_H

#include "front/ocl-front.h"

#include <uapi/gpu-native.h>

#include <stddef.h>
#include <stdint.h>

int ocl_native_build_blob(const struct drv_gpu_shader_ir *ir, const struct ocl_front_kernel_info *info, const struct gpu_native_properties *props, uint8_t **out_blob, size_t *out_bytes, char *errbuf, size_t errbuf_size);
int ocl_native_compile_spirv(const uint32_t *words, size_t word_count, const char *kernel_name, const struct gpu_native_properties *props, struct ocl_front_kernel_info *out_info, uint8_t **out_blob, size_t *out_bytes, char *errbuf, size_t errbuf_size);

#endif /* LIBOPENCL_NATIVE_OCL_NATIVE_H */
