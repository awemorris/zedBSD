/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Actual client selected-state framing is decoded independently into finite self-owned temporary graphics fields. */
#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

#include "drivers/gpu/videocore/vk/vulkan-pipeline-record.h"

static int structure_header(struct i915_wire_reader *reader, VkStructureType expected);
static int structure_flags(struct i915_wire_reader *reader, VkStructureType expected, uint32_t allowed, uint32_t *flags);
static int shader_stages(struct i915_wire_reader *reader, struct bcm2711_vulkan_pipeline_record *record);
static int vertex_state(struct i915_wire_reader *reader, struct bcm2711_vulkan_pipeline_record *record);
static int assembly_viewport(struct i915_wire_reader *reader, struct bcm2711_vulkan_pipeline_record *record);
static int raster_samples(struct i915_wire_reader *reader, struct bcm2711_vulkan_pipeline_record *record);
static int colour_blend(struct i915_wire_reader *reader, struct bcm2711_vulkan_pipeline_record *record);
static int colour_dynamic(struct i915_wire_reader *reader, struct bcm2711_vulkan_pipeline_record *record);
static int depth_stencil(struct i915_wire_reader *reader, struct bcm2711_vulkan_pipeline_record *record);
static void stencil_face(struct i915_wire_reader *reader, VkStencilOpState *face);

/*
 * Decodes one complete admitted graphics creation record without allocating arrays or retaining pointers into the stream.
 */
int
bcm2711_vulkan_pipeline_decode(
	struct i915_wire_reader *reader,
	struct bcm2711_vulkan_pipeline_record *record)
{
	int error;

	/* The selected client record begins with an ordinary chainless zero-flag graphics header. */
	kern_memset(record, 0, sizeof(*record));
	error = structure_header(reader, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
	if (error != 0)
		return error;
	record->info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	error = shader_stages(reader, record);
	if (error != 0)
		return error;
	error = vertex_state(reader, record);
	if (error != 0)
		return error;
	error = assembly_viewport(reader, record);
	if (error != 0)
		return error;
	error = raster_samples(reader, record);
	if (error != 0)
		return error;
	error = colour_dynamic(reader, record);
	if (error != 0)
		return error;

	/* Exact same-open typed identities are resolved by the builder only after the whole batch/output tail is consumed. */
	record->info.layout = (VkPipelineLayout)(uintptr_t)drv_i915_wire_read_u64(reader);
	record->info.renderPass = (VkRenderPass)(uintptr_t)drv_i915_wire_read_u64(reader);
	record->info.subpass = drv_i915_wire_read_u32(reader);
	record->info.basePipelineHandle = (VkPipeline)(uintptr_t)drv_i915_wire_read_u64(reader);
	record->info.basePipelineIndex = (int32_t)drv_i915_wire_read_u32(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: every nested field belongs to this finite temporary record rather than a command arena or client address. */
	return 0;
}

/*
 * Decodes one complete compute creation record: its one stage with the
 * "main" entry and no specialization, the layout and the base pipeline.
 */
int
bcm2711_vulkan_pipeline_decode_compute(
	struct i915_wire_reader *reader,
	struct bcm2711_vulkan_pipeline_compute_record *record)
{
	VkPipelineShaderStageCreateInfo *stage;
	uint64_t bytes;
	uint64_t present;
	uint32_t flags;
	int error;
	int name;

	/*
	 * The record and its stage begin with ordinary chainless headers; the
	 * record may be for vkCmdDispatchBase, the stage has no flag.
	 */
	kern_memset(record, 0, sizeof(*record));
	error = structure_flags(reader, VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, VK_PIPELINE_CREATE_DISPATCH_BASE_BIT, &flags);
	if (error != 0)
		return error;
	record->info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	record->info.flags = flags;
	error = structure_header(reader, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
	if (error != 0)
		return error;

	/* The stage, its module and the five bytes of "main" with its terminator. */
	stage = &record->info.stage;
	stage->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stage->stage = drv_i915_wire_read_u32(reader);
	stage->module = (VkShaderModule)(uintptr_t)drv_i915_wire_read_u64(reader);
	bytes = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || bytes != 5)
		return ENOTSUP;
	i915_vkc_read_bytes(reader, record->entry, 5);
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;
	if (present != 0)
		return ENOTSUP;
	name = kern_memcmp(record->entry, "main", 5);
	if (name != 0)
		return ENOTSUP;
	stage->pName = record->entry;

	/* The layout's identity, resolved by the builder, and the base pipeline, which must be absent. */
	record->info.layout = (VkPipelineLayout)(uintptr_t)drv_i915_wire_read_u64(reader);
	record->info.basePipelineHandle = (VkPipeline)(uintptr_t)drv_i915_wire_read_u64(reader);
	record->info.basePipelineIndex = (int32_t)drv_i915_wire_read_u32(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: the record holds the client's description without a pointer into the stream. */
	return 0;
}

/* Reads exact standard structure identity, absent chain and zero flags without skipping unsupported extension meaning. */
static int
structure_header(
	struct i915_wire_reader *reader,
	VkStructureType expected)
{
	uint32_t flags;
	int error;

	/* No flag is admitted. */
	error = structure_flags(reader, expected, 0, &flags);
	return error;
}

/* Reads a structure's header like structure_header(), admitting the flags of allowed, which flags receives. */
static int
structure_flags(
	struct i915_wire_reader *reader,
	VkStructureType expected,
	uint32_t allowed,
	uint32_t *flags)
{
	uint32_t structure;
	uint64_t chain;

	/* Every admitted nested state uses the client's standard fixed-width header, with no advertised extension chain. */
	structure = drv_i915_wire_read_u32(reader);
	chain = drv_i915_wire_read_u64(reader);
	*flags = drv_i915_wire_read_u32(reader);
	if (reader->error != 0)
		return EINVAL;
	if (structure != (uint32_t)expected ||
	    chain != 0 ||
	    (*flags & ~allowed) != 0)
		return ENOTSUP;

	/* Succeeded: the expected ordinary structure body follows. */
	return 0;
}

/* Copies exact vertex/fragment stage identities and the only supported main string before native module/interface compilation. */
static int
shader_stages(
	struct i915_wire_reader *reader,
	struct bcm2711_vulkan_pipeline_record *record)
{
	VkPipelineShaderStageCreateInfo *stage;
	uint64_t array;
	uint64_t bytes;
	uint64_t present;
	uint32_t count;
	uint32_t index;
	int error;
	int name;

	/* Count-selected stages are exactly the two roles supported by native graphics lowering. */
	count = drv_i915_wire_read_u32(reader);
	array = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 ||
	    count != 2 ||
	    array != count)
		return ENOTSUP;
	record->info.stageCount = count;
	record->info.pStages = record->stages;
	for (index = 0; index < count; index++) {
		error = structure_header(reader, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
		if (error != 0)
			return error;
		stage = &record->stages[index];
		stage->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stage->stage = drv_i915_wire_read_u32(reader);
		stage->module = (VkShaderModule)(uintptr_t)drv_i915_wire_read_u64(reader);
		bytes = drv_i915_wire_read_u64(reader);
		if (reader->error != 0 || bytes != 5)
			return ENOTSUP;
		i915_vkc_read_bytes(reader, record->entries[index], 5);
		present = drv_i915_wire_read_u64(reader);
		if (reader->error != 0)
			return EINVAL;
		if (present != 0)
			return ENOTSUP;
		name = kern_memcmp(record->entries[index], "main", 5);
		if (name != 0)
			return ENOTSUP;
		stage->pName = record->entries[index];
	}

	/* Succeeded: stages and names remain available through complete batch validation without a new heap owner. */
	return 0;
}

/* Decodes exact finite binding and attribute arrays into native record-owned fetch declarations. */
static int
vertex_state(
	struct i915_wire_reader *reader,
	struct bcm2711_vulkan_pipeline_record *record)
{
	VkVertexInputBindingDescription *binding;
	VkVertexInputAttributeDescription *attribute;
	uint64_t present;
	uint64_t array;
	uint32_t count;
	uint32_t index;
	int error;

	/* Vertex input is a mandatory selected state for the admitted non-discarding triangle pipeline. */
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || present != 1)
		return EINVAL;
	error = structure_header(reader, VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
	if (error != 0)
		return error;
	record->input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	record->info.pVertexInputState = &record->input;
	count = drv_i915_wire_read_u32(reader);
	array = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 ||
	    count > BCM2711_VULKAN_VERTEX_BINDINGS ||
	    array != count)
		return ENOTSUP;
	record->input.vertexBindingDescriptionCount = count;
	if (count != 0)
		record->input.pVertexBindingDescriptions = record->bindings;
	for (index = 0; index < count; index++) {
		binding = &record->bindings[index];
		binding->binding = drv_i915_wire_read_u32(reader);
		binding->stride = drv_i915_wire_read_u32(reader);
		binding->inputRate = drv_i915_wire_read_u32(reader);
	}

	/* Attributes have an independent exact declared count; a larger encoded array cannot hide ignored declarations. */
	count = drv_i915_wire_read_u32(reader);
	array = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 ||
	    count > BCM2711_VULKAN_VERTEX_ATTRIBUTES ||
	    array != count)
		return ENOTSUP;
	record->input.vertexAttributeDescriptionCount = count;
	if (count != 0)
		record->input.pVertexAttributeDescriptions = record->attributes;
	for (index = 0; index < count; index++) {
		attribute = &record->attributes[index];
		attribute->location = drv_i915_wire_read_u32(reader);
		attribute->binding = drv_i915_wire_read_u32(reader);
		attribute->format = drv_i915_wire_read_u32(reader);
		attribute->offset = drv_i915_wire_read_u32(reader);
	}

	/* Complete count-selected arrays must fit before later state records may begin. */
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: exact vertex declarations have no borrowed wire or arena storage. */
	return 0;
}

/* Decodes mandatory triangle assembly and a single dynamically supplied viewport/scissor pair. */
static int
assembly_viewport(
	struct i915_wire_reader *reader,
	struct bcm2711_vulkan_pipeline_record *record)
{
	uint64_t present;
	uint64_t array;
	int error;

	/* Input assembly carries the actual primitive topology and restart choice before any optional tessellation record. */
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || present != 1)
		return EINVAL;
	error = structure_header(reader, VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
	if (error != 0)
		return error;
	record->assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	record->assembly.topology = drv_i915_wire_read_u32(reader);
	record->assembly.primitiveRestartEnable = drv_i915_wire_read_u32(reader);
	record->info.pInputAssemblyState = &record->assembly;
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || present != 0)
		return ENOTSUP;

	/*
	 * The actual client omits dynamically selected static arrays while
	 * preserving their declared one-element counts.  A pipeline whose
	 * rasterizer discards every primitive sends no viewport state, which
	 * the state check requires of a discarding pipeline alone.
	 */
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || present > 1)
		return EINVAL;
	if (present == 0)
		return 0;
	error = structure_header(reader, VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
	if (error != 0)
		return error;
	record->viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	record->viewport.viewportCount = drv_i915_wire_read_u32(reader);
	array = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 ||
	    record->viewport.viewportCount != 1 ||
	    array > 1)
		return ENOTSUP;

	/* A static viewport: its six IEEE words, the x, y, width, height and depth range. */
	if (array == 1) {
		i915_vkc_read_float(reader, &record->viewports[0].x);
		i915_vkc_read_float(reader, &record->viewports[0].y);
		i915_vkc_read_float(reader, &record->viewports[0].width);
		i915_vkc_read_float(reader, &record->viewports[0].height);
		i915_vkc_read_float(reader, &record->viewports[0].minDepth);
		i915_vkc_read_float(reader, &record->viewports[0].maxDepth);
		record->viewport.pViewports = record->viewports;
	}
	record->viewport.scissorCount = drv_i915_wire_read_u32(reader);
	array = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 ||
	    record->viewport.scissorCount != 1 ||
	    array > 1)
		return ENOTSUP;

	/* A static scissor: its signed offset and its extent. */
	if (array == 1) {
		record->scissors[0].offset.x = (int32_t)drv_i915_wire_read_u32(reader);
		record->scissors[0].offset.y = (int32_t)drv_i915_wire_read_u32(reader);
		record->scissors[0].extent.width = drv_i915_wire_read_u32(reader);
		record->scissors[0].extent.height = drv_i915_wire_read_u32(reader);
		record->viewport.pScissors = record->scissors;
	}
	if (reader->error != 0)
		return EINVAL;
	record->info.pViewportState = &record->viewport;

	/* Succeeded: a static viewport and scissor are copied, dynamic ones are left to the draws. */
	return 0;
}

/* Decodes exact fixed raster, single-sample and depth/stencil state. */
static int
raster_samples(
	struct i915_wire_reader *reader,
	struct bcm2711_vulkan_pipeline_record *record)
{
	uint64_t present;
	uint64_t array;
	int error;

	/* Every meaningful fixed raster field has an explicit fixed-width scalar or raw IEEE float representation. */
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || present != 1)
		return EINVAL;
	error = structure_header(reader, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
	if (error != 0)
		return error;
	record->raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	record->raster.depthClampEnable = drv_i915_wire_read_u32(reader);
	record->raster.rasterizerDiscardEnable = drv_i915_wire_read_u32(reader);
	record->raster.polygonMode = drv_i915_wire_read_u32(reader);
	record->raster.cullMode = drv_i915_wire_read_u32(reader);
	record->raster.frontFace = drv_i915_wire_read_u32(reader);
	record->raster.depthBiasEnable = drv_i915_wire_read_u32(reader);
	i915_vkc_read_float(reader, &record->raster.depthBiasConstantFactor);
	i915_vkc_read_float(reader, &record->raster.depthBiasClamp);
	i915_vkc_read_float(reader, &record->raster.depthBiasSlopeFactor);
	i915_vkc_read_float(reader, &record->raster.lineWidth);
	record->info.pRasterizationState = &record->raster;

	/* Native single-sample state admits an absent mask or exactly one full-width mask word; a discarding pipeline sends none. */
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || present > 1)
		return EINVAL;
	if (present == 0) {
		error = depth_stencil(reader, record);
		if (error != 0)
			return error;
		return 0;
	}
	error = structure_header(reader, VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
	if (error != 0)
		return error;
	record->samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	record->samples.rasterizationSamples = drv_i915_wire_read_u32(reader);
	record->samples.sampleShadingEnable = drv_i915_wire_read_u32(reader);
	i915_vkc_read_float(reader, &record->samples.minSampleShading);
	array = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || array > 1)
		return ENOTSUP;
	if (array != 0) {
		record->mask = drv_i915_wire_read_u32(reader);
		record->samples.pSampleMask = &record->mask;
	}

	/* Optional per-sample alpha effects remain explicit native validation inputs. */
	record->samples.alphaToCoverageEnable = drv_i915_wire_read_u32(reader);
	record->samples.alphaToOneEnable = drv_i915_wire_read_u32(reader);
	record->info.pMultisampleState = &record->samples;

	/* The depth/stencil state follows for a subpass with a depth/stencil attachment (ws141-p017). */
	error = depth_stencil(reader, record);
	if (error != 0)
		return error;

	/* Succeeded: raster and sample semantics are entirely represented in finite temporary storage. */
	return 0;
}

/* Decodes the colour blend state's attachments and its constants, after its presence. */
static int
colour_blend(
	struct i915_wire_reader *reader,
	struct bcm2711_vulkan_pipeline_record *record)
{
	VkPipelineColorBlendAttachmentState *attachment;
	uint64_t array;
	uint32_t index;
	int error;

	/* The header, the logic operation and each attachment's equation (up to the subpass's colour slots). */
	error = structure_header(reader, VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
	if (error != 0)
		return error;
	record->blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	record->blend.logicOpEnable = drv_i915_wire_read_u32(reader);
	record->blend.logicOp = drv_i915_wire_read_u32(reader);
	record->blend.attachmentCount = drv_i915_wire_read_u32(reader);
	array = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 ||
	    record->blend.attachmentCount > BCM2711_VULKAN_PASS_COLOURS ||
	    array != record->blend.attachmentCount)
		return ENOTSUP;
	for (index = 0; index < record->blend.attachmentCount; index++) {
		attachment = &record->colours[index];
		attachment->blendEnable = drv_i915_wire_read_u32(reader);
		attachment->srcColorBlendFactor = drv_i915_wire_read_u32(reader);
		attachment->dstColorBlendFactor = drv_i915_wire_read_u32(reader);
		attachment->colorBlendOp = drv_i915_wire_read_u32(reader);
		attachment->srcAlphaBlendFactor = drv_i915_wire_read_u32(reader);
		attachment->dstAlphaBlendFactor = drv_i915_wire_read_u32(reader);
		attachment->alphaBlendOp = drv_i915_wire_read_u32(reader);
		attachment->colorWriteMask = drv_i915_wire_read_u32(reader);
	}
	record->blend.pAttachments = record->colours;
	array = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || array != 4)
		return EINVAL;
	for (index = 0; index < 4; index++)
		i915_vkc_read_float(reader, &record->blend.blendConstants[index]);
	record->info.pColorBlendState = &record->blend;

	/* Succeeded: the blend state is in the record. */
	return 0;
}

/* Decodes one exact colour blend attachment and the pipeline's dynamic-state declaration. */
static int
colour_dynamic(
	struct i915_wire_reader *reader,
	struct bcm2711_vulkan_pipeline_record *record)
{
	uint64_t present;
	uint64_t array;
	uint32_t index;
	int error;

	/* The colour attachments select full replacement or a supported blend equation at native compilation; a discarding pipeline sends none. */
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || present > 1)
		return EINVAL;
	if (present == 1) {
		error = colour_blend(reader, record);
		if (error != 0)
			return error;
	}

	/*
	 * The dynamic state array names at most each core state once; the
	 * native builder checks which states they are and refuses duplicates.
	 * A pipeline of static state alone sends none.
	 */
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || present > 1)
		return EINVAL;
	if (present == 0)
		return 0;
	error = structure_header(reader, VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
	if (error != 0)
		return error;
	record->dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	record->dynamic.dynamicStateCount = drv_i915_wire_read_u32(reader);
	array = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 ||
	    record->dynamic.dynamicStateCount > BCM2711_VULKAN_DYNAMIC_STATES ||
	    array != record->dynamic.dynamicStateCount)
		return ENOTSUP;
	for (index = 0; index < record->dynamic.dynamicStateCount; index++)
		record->commands[index] = drv_i915_wire_read_u32(reader);
	record->dynamic.pDynamicStates = record->commands;
	record->info.pDynamicState = &record->dynamic;
	if (reader->error != 0)
		return EINVAL;

	/* Succeeded: selected graphics state is self-contained and ready for exact same-device/native compiler validation. */
	return 0;
}

/* Decodes the optional depth/stencil state into the record, leaving its pointer null when the client sent none. */
static int
depth_stencil(
	struct i915_wire_reader *reader,
	struct bcm2711_vulkan_pipeline_record *record)
{
	uint64_t present;
	int error;

	/* A subpass without a depth/stencil attachment, or a pipeline that gave none, sends an absent record. */
	present = drv_i915_wire_read_u64(reader);
	if (reader->error != 0 || present > 1)
		return EINVAL;
	if (present == 0)
		return 0;

	/* The chainless zero-flag header, then the depth test's fields. */
	error = structure_header(reader, VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
	if (error != 0)
		return error;
	record->depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	record->depth.depthTestEnable = drv_i915_wire_read_u32(reader);
	record->depth.depthWriteEnable = drv_i915_wire_read_u32(reader);
	record->depth.depthCompareOp = drv_i915_wire_read_u32(reader);
	record->depth.depthBoundsTestEnable = drv_i915_wire_read_u32(reader);

	/* The stencil test and its two faces, then the depth bounds as raw IEEE words. */
	record->depth.stencilTestEnable = drv_i915_wire_read_u32(reader);
	stencil_face(reader, &record->depth.front);
	stencil_face(reader, &record->depth.back);
	i915_vkc_read_float(reader, &record->depth.minDepthBounds);
	i915_vkc_read_float(reader, &record->depth.maxDepthBounds);
	if (reader->error != 0)
		return EINVAL;
	record->info.pDepthStencilState = &record->depth;

	/* Succeeded: the state belongs to the record, checked by the native builder. */
	return 0;
}

/* Reads one stencil face's seven words in their wire order. */
static void
stencil_face(
	struct i915_wire_reader *reader,
	VkStencilOpState *face)
{
	/* The operations, the compare function, the masks and the reference. */
	face->failOp = drv_i915_wire_read_u32(reader);
	face->passOp = drv_i915_wire_read_u32(reader);
	face->depthFailOp = drv_i915_wire_read_u32(reader);
	face->compareOp = drv_i915_wire_read_u32(reader);
	face->compareMask = drv_i915_wire_read_u32(reader);
	face->writeMask = drv_i915_wire_read_u32(reader);
	face->reference = drv_i915_wire_read_u32(reader);

	/* Succeeded: a short stream is reported by the reader's error. */
	return;
}
