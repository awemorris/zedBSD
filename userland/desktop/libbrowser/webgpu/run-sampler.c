/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The samplers of a run: a WebGPU sampler is a VkSampler.  A texture a shader
 * loads from without a sampler is bound with one of the run's own, since the
 * descriptors are combined image samplers; a load does not use it.
 */

#include "webgpu/run-internal.h"

#include "webgpu/sampler.h"

#include <errno.h>
#include <string.h>

/* The VkSamplerAddressMode of each GPUAddressMode; the table is constant. */
static const VkSamplerAddressMode run_addresses[] = {
	VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
	VK_SAMPLER_ADDRESS_MODE_REPEAT,
	VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
};

/* The VkCompareOp of each GPUCompareFunction, after the absent one; the table is constant. */
static const VkCompareOp run_compares[] = {
	VK_COMPARE_OP_NEVER,
	VK_COMPARE_OP_NEVER,
	VK_COMPARE_OP_LESS,
	VK_COMPARE_OP_EQUAL,
	VK_COMPARE_OP_LESS_OR_EQUAL,
	VK_COMPARE_OP_GREATER,
	VK_COMPARE_OP_NOT_EQUAL,
	VK_COMPARE_OP_GREATER_OR_EQUAL,
	VK_COMPARE_OP_ALWAYS
};

static void run_sampler_fill(const struct webgpu_run *run, const struct webgpu_sampler_values *values, VkSamplerCreateInfo *create);
static float run_lod(float lod);

/* Makes a sampler's VkSampler.  0, ENOMEM or EIO. */
int
webgpu_run_sampler_make(
	struct webgpu_run *run,
	struct webgpu_sampler *sampler,
	const char **why)
{
	VkSamplerCreateInfo create;
	VkSampler made;
	VkResult result;
	int error;

	/* A lost run makes nothing. */
	if (run->device == VK_NULL_HANDLE || run->lost)
		return EIO;

	/* The sampler of its values. */
	run_sampler_fill(run, &sampler->values, &create);
	result = vkCreateSampler(run->device, &create, NULL, &made);
	if (result != VK_SUCCESS) {
		*why = "the GPU cannot make the sampler";
		return webgpu_run_result(run, result);
	}

	/* The run keeps it with the object. */
	error = webgpu_run_handle_keep(run, &sampler->object, WEBGPU_RETIRED_SAMPLER, (uint64_t)made);
	if (error != 0) {
		vkDestroySampler(run->device, made, NULL);
		return error;
	}

	/* Succeeded: the sampler is the run's. */
	return 0;
}

/* The sampler of the textures used without one, made at its first use: 0, ENOMEM or EIO. */
int
webgpu_run_plain_sampler(
	struct webgpu_run *run,
	VkSampler *made)
{
	struct webgpu_sampler_values values;
	VkSamplerCreateInfo create;
	VkResult result;

	/* Made before. */
	*made = run->plain;
	if (run->plain != VK_NULL_HANDLE)
		return 0;

	/* Nearest and clamped, over every level. */
	memset(&values, 0, sizeof(values));
	values.lod_max_clamp = VK_LOD_CLAMP_NONE;
	values.max_anisotropy = 1U;
	run_sampler_fill(run, &values, &create);
	result = vkCreateSampler(run->device, &create, NULL, &run->plain);
	if (result != VK_SUCCESS) {
		run->plain = VK_NULL_HANDLE;
		return webgpu_run_result(run, result);
	}

	/* Succeeded: the run has it. */
	*made = run->plain;
	return 0;
}

/* The VkSampler a sampler's values ask for. */
static void
run_sampler_fill(
	const struct webgpu_run *run,
	const struct webgpu_sampler_values *values,
	VkSamplerCreateInfo *create)
{
	float anisotropy;

	memset(create, 0, sizeof(*create));
	create->sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	create->magFilter = VK_FILTER_NEAREST;
	create->minFilter = VK_FILTER_NEAREST;
	create->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	if (values->mag_filter == WEBGPU_FILTER_LINEAR)
		create->magFilter = VK_FILTER_LINEAR;
	if (values->min_filter == WEBGPU_FILTER_LINEAR)
		create->minFilter = VK_FILTER_LINEAR;
	if (values->mipmap_filter == WEBGPU_FILTER_LINEAR)
		create->mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	create->addressModeU = run_addresses[values->address_u];
	create->addressModeV = run_addresses[values->address_v];
	create->addressModeW = run_addresses[values->address_w];

	/* The levels of detail, finite. */
	create->minLod = run_lod(values->lod_min_clamp);
	create->maxLod = run_lod(values->lod_max_clamp);

	/* A comparison sampler. */
	if (values->compare != WEBGPU_COMPARE_NONE) {
		create->compareEnable = VK_TRUE;
		create->compareOp = run_compares[values->compare];
	}

	/* Anisotropy up to the GPU's, where it has it. */
	create->maxAnisotropy = 1.0f;
	if (values->max_anisotropy <= 1U || run->anisotropy == 0U)
		return;
	anisotropy = (float)values->max_anisotropy;
	if (anisotropy > run->limits.maxSamplerAnisotropy)
		anisotropy = run->limits.maxSamplerAnisotropy;
	create->anisotropyEnable = VK_TRUE;
	create->maxAnisotropy = anisotropy;
}

/* A level of detail within what Vulkan takes as no clamp. */
static float
run_lod(
	float lod)
{
	/* Anything above it, and a value that is no number, means no clamp. */
	if (!(lod <= VK_LOD_CLAMP_NONE))
		return VK_LOD_CLAMP_NONE;

	/* The page's own. */
	return lod;
}
