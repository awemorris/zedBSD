/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compute pipelines of a run: a WebGPU compute pipeline is a VkPipeline
 * over the layouts of its shape (run-sets.c), made from the SPIR-V the device
 * layer translated, whose entry point is "main".  The module is destroyed as
 * soon as the pipeline is made.
 */

#include "webgpu/run-internal.h"

#include "webgpu/pipeline.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* One compute pipeline of the GPU's, on the run's list while its object lives. */
struct webgpu_run_pipeline {
	struct webgpu_run_pipeline *next, *previous;
	struct webgpu_object *object;
	VkPipeline pipeline;
};

static int run_pipeline_create(struct webgpu_run *run, const struct webgpu_compute_pipeline *pipeline, VkPipeline *made);
static void run_pipeline_forget(struct webgpu_run *run, struct webgpu_run_pipeline *kept);

/*
 * Makes the VkPipeline of a compute pipeline and the layouts of its shape.
 * Returns 0, ENOMEM, ENOTSUP with *why, or EIO.
 */
int
webgpu_run_pipeline_make(
	struct webgpu_run *run,
	struct webgpu_compute_pipeline *pipeline,
	const char **why)
{
	struct webgpu_run_pipeline *kept;
	int error;

	/* A lost run makes nothing. */
	if (run->device == VK_NULL_HANDLE || run->lost)
		return EIO;

	/* The layouts its sets are bound with. */
	error = webgpu_run_form_native(run, pipeline->form, why);
	if (error != 0)
		return error;

	/* The record of the pipeline. */
	kept = calloc(1U, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	kept->object = &pipeline->object;

	/* The pipeline itself. */
	error = run_pipeline_create(run, pipeline, &kept->pipeline);
	if (error != 0) {
		*why = "the GPU cannot make the compute pipeline";
		free(kept);
		return error;
	}

	/* Puts it on the run's list and keeps it in the object. */
	kept->next = run->pipelines;
	if (run->pipelines != NULL)
		run->pipelines->previous = kept;
	run->pipelines = kept;
	pipeline->object.native = kept;

	/* Succeeded: the pipeline runs on the GPU. */
	return 0;
}

/* Frees the VkPipeline of a compute pipeline object, once the batches that use it are over. */
void
webgpu_run_pipeline_release(
	struct webgpu_run *run,
	struct webgpu_object *object)
{
	struct webgpu_run_pipeline *kept;

	/* One whose make failed, or released before, has nothing. */
	kept = object->native;
	if (kept == NULL)
		return;

	/* The GPU may still run it. */
	webgpu_run_retire(run, WEBGPU_RETIRED_PIPELINE, (uint64_t)kept->pipeline, NULL);
	run_pipeline_forget(run, kept);
}

/* The VkPipeline of a compute pipeline object made on the run. */
VkPipeline
webgpu_run_pipeline_of(
	const struct webgpu_object *object)
{
	const struct webgpu_run_pipeline *kept;

	kept = object->native;

	/* The pipeline a dispatch binds. */
	return kept->pipeline;
}

/* Destroys the pipelines whose objects were never released; nothing is in flight any more. */
void
webgpu_run_pipelines_close(
	struct webgpu_run *run)
{
	struct webgpu_run_pipeline *kept;

	/* Each in turn. */
	while (run->pipelines != NULL) {
		kept = run->pipelines;
		vkDestroyPipeline(run->device, kept->pipeline, NULL);
		run_pipeline_forget(run, kept);
	}
}

/* Makes a module of a pipeline's words and the pipeline of it. */
static int
run_pipeline_create(
	struct webgpu_run *run,
	const struct webgpu_compute_pipeline *pipeline,
	VkPipeline *made)
{
	VkShaderModuleCreateInfo module_create;
	VkComputePipelineCreateInfo create;
	VkShaderModule module;
	VkResult result;

	/* The module of the SPIR-V. */
	memset(&module_create, 0, sizeof(module_create));
	module_create.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	module_create.codeSize = pipeline->stage.emitted.count * sizeof(pipeline->stage.emitted.words[0]);
	module_create.pCode = pipeline->stage.emitted.words;
	result = vkCreateShaderModule(run->device, &module_create, NULL, &module);
	if (result != VK_SUCCESS)
		return webgpu_run_result(run, result);

	/* The pipeline, over the layouts of the shape. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	create.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	create.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	create.stage.module = module;
	create.stage.pName = "main";
	create.layout = webgpu_run_form_layout(pipeline->form);
	result = vkCreateComputePipelines(run->device, VK_NULL_HANDLE, 1U, &create, NULL, made);

	/* The pipeline keeps what it needs of the module. */
	vkDestroyShaderModule(run->device, module, NULL);
	if (result != VK_SUCCESS) {
		*made = VK_NULL_HANDLE;
		return webgpu_run_result(run, result);
	}

	/* Succeeded: the pipeline is made. */
	return 0;
}

/* Takes a pipeline off the run's list and frees its record. */
static void
run_pipeline_forget(
	struct webgpu_run *run,
	struct webgpu_run_pipeline *kept)
{
	/* Off the list. */
	if (kept->previous != NULL) {
		kept->previous->next = kept->next;
	} else {
		run->pipelines = kept->next;
	}
	if (kept->next != NULL)
		kept->next->previous = kept->previous;

	/* The object has nothing on the GPU any more. */
	kept->object->native = NULL;
	free(kept);
}
