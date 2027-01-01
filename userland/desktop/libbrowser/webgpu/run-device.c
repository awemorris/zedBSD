/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Vulkan instance and device of one WebGPU session: the GPU is chosen
 * (the one the pages' shared images are made on), its limits, features and
 * formats are judged against the two levels of WebGPU, and a device with one
 * queue is made with what that level uses.  VK_KHR_maintenance1 and 2 are
 * enabled by name when offered: the instance is of Vulkan 1.0, so their
 * functions are not taken as part of the core.
 */

#include "webgpu/run-internal.h"

#include "gpu/session.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most physical devices and queue families looked at. */
#define RUN_DEVICES	8U
#define RUN_FAMILIES	16U

/* The sample count of WebGPU's multisampling. */
#define RUN_SAMPLES	VK_SAMPLE_COUNT_4_BIT

/* The stride WebGPU's vertex attributes may reach, which also bounds their offsets. */
#define RUN_STRIDE	2048U

/* The maintenance extensions a run uses where the GPU has them, and their names. */
#define RUN_MAINTENANCE1	"VK_KHR_maintenance1"
#define RUN_MAINTENANCE2	"VK_KHR_maintenance2"
#define RUN_EXTENSIONS		(GPU_SHARE_EXTENSIONS + 2U)

/* A vendor's PCI identifier and the word WebGPU's adapter information gives. */
struct run_vendor {
	uint32_t identifier;
	const char *name;
};

/* A word of a driver's device name and the architecture it stands for. */
struct run_architecture {
	const char *word;
	const char *architecture;
};

/* The vendors a GPU may be of; the table is constant. */
static const struct run_vendor run_vendors[] = {
	{0x8086U, "intel"},
	{0x10deU, "nvidia"},
	{0x1002U, "amd"},
	{0x14e4U, "broadcom"},
	{0x13b5U, "arm"},
	{0x1010U, "img-tec"}
};

/* The architectures the device names of the drivers tell; the table is constant. */
static const struct run_architecture run_architectures[] = {
	{"(Gen9)", "gen-9"},
	{"(Gen11)", "gen-11"},
	{"Gen12", "gen-12"},
	{"Xe_LPG", "xe-lpg"},
	{"Xe2", "xe-2"},
	{"Turing", "turing"},
	{"RDNA1", "rdna-1"},
	{"V3D 4", "v3d-4"},
	{"V3D 7", "v3d-7"},
	{"BXE", "rogue"},
	{"Mali-G310", "valhall"}
};

static int run_instance(struct webgpu_run *run, int *shared);
static int run_physical(struct webgpu_run *run, const struct gpu_share *share, int shared);
static int run_is_share(struct webgpu_run *run, VkPhysicalDevice physical, const struct gpu_share *share);
static void run_facts(struct webgpu_run *run, struct webgpu_run_facts *facts);
static int run_device(struct webgpu_run *run, const VkPhysicalDeviceFeatures *features, int shared);
static int run_maintenance(struct webgpu_run *run, const char **extensions, uint32_t *named);
static void run_enable(const VkPhysicalDeviceFeatures *features, VkPhysicalDeviceFeatures *enabled);
static void run_names(struct webgpu_run *run);
static void run_reached(const struct webgpu_run_facts *facts, struct webgpu_limits *reached);
static int run_meets(const struct webgpu_limits *reached, int compatibility);
static int run_samples(const VkPhysicalDeviceLimits *limits);
static uint32_t run_least(uint32_t first, uint32_t second);

/*
 * Opens the Vulkan device of a run, on the GPU of options->share when there is
 * one.  run is zeroed; on a failure it is left closed.  ENOTSUP says that no
 * GPU serves (the page gets no adapter).
 */
int
webgpu_run_device_open(
	const struct webgpu_run_options *options,
	struct webgpu_run *run)
{
	struct webgpu_run_facts facts;
	struct webgpu_run_offer offer;
	int shared;
	int error;

	/* The instance, with the sharing extensions when the system offers them. */
	error = run_instance(run, &shared);
	if (error != 0)
		return error;

	/* The GPU. */
	error = run_physical(run, options->share, shared);
	if (error != 0) {
		webgpu_run_device_close(run);
		return error;
	}

	/* What it has and what WebGPU may offer of it. */
	run_facts(run, &facts);
	error = webgpu_run_judge(&facts, options->force, &offer);
	if (error != 0) {
		webgpu_run_device_close(run);
		return error;
	}

	/* The device and its queue. */
	error = run_device(run, &facts.features, shared);
	if (error != 0) {
		webgpu_run_device_close(run);
		return error;
	}

	/* What the adapter answers with. */
	run->features = offer.features;
	run->offered = offer.limits;
	run->compatibility = offer.compatibility;
	run_names(run);

	/* The batches are numbered from 1. */
	run->recording = 1U;

	/* The most memory the sessions may hold comes from the GPU's largest heap. */
	gpu_memory_limit(facts.heap);

	/* Succeeded: the device is ready. */
	return 0;
}

/*
 * Waits for the work sent, frees what the run made and its memory, and destroys
 * its device and instance; a zeroed or closed run does nothing.
 */
void
webgpu_run_device_close(
	struct webgpu_run *run)
{
	/* The batches and what they used, then the memory, before the device they belong to. */
	if (run->device != VK_NULL_HANDLE) {
		webgpu_run_submit_close(run);
		webgpu_run_pipelines_close(run);
		webgpu_run_targets_close(run);
		webgpu_run_sets_close(run);
		webgpu_run_textures_close(run);
		webgpu_memory_close(run);
		vkDestroyDevice(run->device, NULL);
		run->device = VK_NULL_HANDLE;
		run->queue = VK_NULL_HANDLE;
	}

	/* The instance. */
	if (run->instance != VK_NULL_HANDLE) {
		vkDestroyInstance(run->instance, NULL);
		run->instance = VK_NULL_HANDLE;
		run->physical = VK_NULL_HANDLE;
	}
}

/*
 * Judges a GPU: "core" when every limit, feature and format of it is there,
 * else "compatibility", else ENOTSUP.  With force a GPU below both is offered
 * too, with its own numbers in the limits it does not reach.
 */
int
webgpu_run_judge(
	const struct webgpu_run_facts *facts,
	int force,
	struct webgpu_run_offer *offer)
{
	const VkPhysicalDeviceFeatures *features;
	const struct webgpu_limit_info *info;
	struct webgpu_limits reached;
	struct webgpu_limits wanted;
	uint64_t have;
	uint64_t need;
	uint32_t index;
	int every_level;
	int core_features;
	int samples;
	int core;
	int compatibility;
	int meets;

	/* What the GPU gives for each limit. */
	memset(offer, 0, sizeof(*offer));
	run_reached(facts, &reached);
	features = &facts->features;

	/* What both levels need: block compression, every index of 32 bits and stores in fragment shaders. */
	every_level = 0;
	if (features->textureCompressionBC && features->fullDrawIndexUint32 && features->fragmentStoresAndAtomics)
		every_level = 1;
	samples = run_samples(&facts->limits);

	/* What a core device needs on top: cube arrays, blending per target, the clamp of depth bias and sample shading. */
	core_features = 0;
	if (features->imageCubeArray && features->independentBlend && features->depthBiasClamp && features->sampleRateShading)
		core_features = 1;

	/* "core": every one of its limits, features and formats. */
	core = 0;
	meets = run_meets(&reached, 0);
	if (meets && core_features && every_level && samples && (facts->lacking & WEBGPU_RUN_LACKS_CORE_FORMATS) == 0U)
		core = 1;

	/* "compatibility" when not: its limits, the features of both levels and its formats. */
	compatibility = 0;
	meets = run_meets(&reached, 1);
	if (!core && meets && every_level && samples && (facts->lacking & WEBGPU_RUN_LACKS_COMPAT_FORMATS) == 0U)
		compatibility = 1;

	/* Neither: no adapter, unless forced, and then as core where the features of a core device's kind are there. */
	if (!core && !compatibility) {
		if (!force)
			return ENOTSUP;
		if (!features->imageCubeArray || !features->independentBlend)
			compatibility = 1;
	}

	/* The level's defaults; a limit the GPU does not reach (only when forced) is the GPU's own number. */
	webgpu_limits_default(compatibility, &offer->limits);
	wanted = offer->limits;
	for (index = 0U; index < WEBGPU_LIMIT_COUNT; index++) {
		info = webgpu_limit_info(index);
		have = webgpu_limit_get(&reached, index);
		need = webgpu_limit_get(&wanted, index);
		if (info->alignment != 0 && have > need)
			webgpu_limit_set(&offer->limits, index, have);
		if (info->alignment == 0 && have < need)
			webgpu_limit_set(&offer->limits, index, have);
	}

	/* The features offered: the level's, and the optional ones the GPU gives. */
	offer->compatibility = compatibility;
	offer->features = facts->optional;
	if (!compatibility)
		offer->features |= WEBGPU_FEATURE_CORE;
	if (features->textureCompressionBC)
		offer->features |= WEBGPU_FEATURE_COMPRESSION_BC;

	/* Succeeded: the offer is filled. */
	return 0;
}

/*
 * The errno value of a Vulkan failure: ENOMEM for memory or a count the GPU
 * cannot pass, EIO for a lost device, else ENOTSUP.
 */
int
webgpu_run_error(
	VkResult result)
{
	/* Picks by the kind of the failure. */
	switch (result) {
	case VK_SUCCESS:
		return 0;
	case VK_ERROR_OUT_OF_HOST_MEMORY:
	case VK_ERROR_OUT_OF_DEVICE_MEMORY:
	case VK_ERROR_TOO_MANY_OBJECTS:
	case VK_ERROR_FRAGMENTED_POOL:
		return ENOMEM;
	case VK_ERROR_DEVICE_LOST:
		return EIO;
	default:
		break;
	}

	/* The GPU or its driver cannot do it. */
	return ENOTSUP;
}

/* Makes the run's Vulkan 1.0 instance; *shared says whether it has the sharing extensions. */
static int
run_instance(
	struct webgpu_run *run,
	int *shared)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo create;
	VkResult result;

	/* The application and the extensions sharing needs, when offered. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "browser webgpu";
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	create.pApplicationInfo = &application;
	*shared = gpu_share_instance_offered();
	if (*shared) {
		create.enabledExtensionCount = GPU_SHARE_INSTANCE_EXTENSIONS;
		create.ppEnabledExtensionNames = gpu_share_instance_extensions;
	}

	/* Makes the instance. */
	result = vkCreateInstance(&create, NULL, &run->instance);
	if (result != VK_SUCCESS) {
		run->instance = VK_NULL_HANDLE;
		return webgpu_run_error(result);
	}

	/* Succeeded: the instance. */
	return 0;
}

/* Chooses the GPU: the shared images' own, else the first that is not the CPU, else the first. */
static int
run_physical(
	struct webgpu_run *run,
	const struct gpu_share *share,
	int shared)
{
	VkPhysicalDevice devices[RUN_DEVICES];
	VkPhysicalDeviceProperties properties;
	uint32_t count;
	uint32_t index;
	VkResult result;
	int same;

	/* The GPUs of the instance (the first eight are enough). */
	count = RUN_DEVICES;
	result = vkEnumeratePhysicalDevices(run->instance, &count, devices);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return webgpu_run_error(result);
	if (count == 0U)
		return ENOTSUP;

	/* With shared images, the GPU they are made on; it takes the sharing extensions to tell. */
	if (share != NULL) {
		if (!shared)
			return ENOTSUP;
		for (index = 0U; index < count; index++) {
			same = run_is_share(run, devices[index], share);
			if (same) {
				run->physical = devices[index];
				return 0;
			}
		}

		return ENOTSUP;
	}

	/* Without them, the first GPU that is not the CPU itself. */
	run->physical = devices[0];
	for (index = 0U; index < count; index++) {
		vkGetPhysicalDeviceProperties(devices[index], &properties);
		if (properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) {
			run->physical = devices[index];
			break;
		}
	}

	/* Succeeded: a GPU is chosen. */
	return 0;
}

/* Tells whether a GPU is the one the shared images are made on. */
static int
run_is_share(
	struct webgpu_run *run,
	VkPhysicalDevice physical,
	const struct gpu_share *share)
{
	PFN_vkGetPhysicalDeviceProperties2KHR query;
	VkPhysicalDeviceProperties2 properties;
	VkPhysicalDeviceIDProperties identity;
	int same;

	/* The call of the extension that tells the device's UUIDs. */
	query = (PFN_vkGetPhysicalDeviceProperties2KHR)vkGetInstanceProcAddr(run->instance, "vkGetPhysicalDeviceProperties2KHR");
	if (query == NULL)
		return 0;

	/* The device's UUIDs, asked for with its properties. */
	memset(&identity, 0, sizeof(identity));
	identity.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
	memset(&properties, 0, sizeof(properties));
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &identity;
	query(physical, &properties);

	/* Compares the UUIDs with the maker's. */
	same = gpu_share_same_device(share, identity.deviceUUID, identity.driverUUID);

	/* The maker's answer. */
	return same;
}

/* Reads what decides the offer from the chosen GPU, keeping its limits, memory and formats in the run. */
static void
run_facts(
	struct webgpu_run *run,
	struct webgpu_run_facts *facts)
{
	VkPhysicalDeviceProperties properties;
	struct webgpu_run_formats formats;
	uint32_t index;

	/* The limits, the features and the memory. */
	memset(facts, 0, sizeof(*facts));
	vkGetPhysicalDeviceProperties(run->physical, &properties);
	facts->limits = properties.limits;
	run->limits = properties.limits;
	vkGetPhysicalDeviceFeatures(run->physical, &facts->features);
	vkGetPhysicalDeviceMemoryProperties(run->physical, &run->memory);

	/* The largest heap. */
	for (index = 0U; index < run->memory.memoryHeapCount; index++) {
		if (run->memory.memoryHeaps[index].size > facts->heap)
			facts->heap = run->memory.memoryHeaps[index].size;
	}

	/* The formats, chosen for the run. */
	webgpu_run_formats(run->physical, &formats);
	memcpy(run->formats, formats.chosen, sizeof(run->formats));
	facts->lacking = formats.lacking;
	facts->optional = formats.optional;
}

/* Makes the device with one queue of graphics and compute, and the features and extensions the run uses. */
static int
run_device(
	struct webgpu_run *run,
	const VkPhysicalDeviceFeatures *features,
	int shared)
{
	VkQueueFamilyProperties families[RUN_FAMILIES];
	VkPhysicalDeviceFeatures enabled;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo create;
	const char *extensions[RUN_EXTENSIONS];
	VkQueueFlags wanted;
	uint32_t count;
	uint32_t index;
	uint32_t named;
	float priority;
	int usable;
	int error;
	VkResult result;

	/* The first queue family that draws and computes. */
	count = RUN_FAMILIES;
	vkGetPhysicalDeviceQueueFamilyProperties(run->physical, &count, families);
	wanted = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
	for (index = 0U; index < count; index++) {
		if ((families[index].queueFlags & wanted) == wanted)
			break;
	}

	/* A GPU without such a queue cannot serve. */
	if (index >= count)
		return ENOTSUP;
	run->family = index;

	/* One queue of it. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = run->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;

	/* The features, and the import of shared images when this GPU can. */
	run_enable(features, &enabled);
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	create.queueCreateInfoCount = 1U;
	create.pQueueCreateInfos = &queue;
	create.pEnabledFeatures = &enabled;
	named = 0U;
	usable = 0;
	if (shared)
		usable = gpu_share_usable(run->instance, run->physical);
	if (usable) {
		for (named = 0U; named < GPU_SHARE_EXTENSIONS; named++)
			extensions[named] = gpu_share_extensions[named];
	}
	error = run_maintenance(run, extensions, &named);
	if (error != 0)
		return error;
	create.enabledExtensionCount = named;
	create.ppEnabledExtensionNames = extensions;

	/* Makes the device and takes its queue. */
	result = vkCreateDevice(run->physical, &create, NULL, &run->device);
	if (result != VK_SUCCESS) {
		run->device = VK_NULL_HANDLE;
		return webgpu_run_error(result);
	}
	vkGetDeviceQueue(run->device, run->family, 0U, &run->queue);
	run->extended_formats = (uint8_t)enabled.shaderStorageImageExtendedFormats;
	run->anisotropy = (uint8_t)enabled.samplerAnisotropy;

	/* Succeeded: the device. */
	return 0;
}

/* Adds the names of the maintenance extensions the GPU has, and remembers which: 0 or ENOMEM. */
static int
run_maintenance(
	struct webgpu_run *run,
	const char **extensions,
	uint32_t *named)
{
	VkExtensionProperties *offered;
	uint32_t count;
	uint32_t index;
	VkResult result;
	int differs;

	/* What the GPU offers; a GPU that will not tell has neither. */
	count = 0U;
	result = vkEnumerateDeviceExtensionProperties(run->physical, NULL, &count, NULL);
	if (result != VK_SUCCESS || count == 0U)
		return 0;
	offered = calloc(count, sizeof(*offered));
	if (offered == NULL)
		return ENOMEM;
	result = vkEnumerateDeviceExtensionProperties(run->physical, NULL, &count, offered);
	if (result != VK_SUCCESS)
		count = 0U;

	/* Each one the run uses. */
	for (index = 0U; index < count; index++) {
		differs = strcmp(offered[index].extensionName, RUN_MAINTENANCE1);
		if (differs == 0) {
			run->sliced_views = 1U;
			extensions[*named] = RUN_MAINTENANCE1;
			(*named)++;
		}
		differs = strcmp(offered[index].extensionName, RUN_MAINTENANCE2);
		if (differs == 0) {
			run->narrow_views = 1U;
			extensions[*named] = RUN_MAINTENANCE2;
			(*named)++;
		}
	}
	free(offered);

	/* Succeeded: the names are listed. */
	return 0;
}

/* The features the device is made with: each of those WebGPU uses, where the GPU has it. */
static void
run_enable(
	const VkPhysicalDeviceFeatures *features,
	VkPhysicalDeviceFeatures *enabled)
{
	/* Nothing is enabled that is not named below. */
	memset(enabled, 0, sizeof(*enabled));

	/* Reads and writes past a binding stay within it. */
	enabled->robustBufferAccess = features->robustBufferAccess;

	/* What the views, the pipelines and the shaders of WebGPU use. */
	enabled->imageCubeArray = features->imageCubeArray;
	enabled->shaderStorageImageExtendedFormats = features->shaderStorageImageExtendedFormats;
	enabled->independentBlend = features->independentBlend;
	enabled->fullDrawIndexUint32 = features->fullDrawIndexUint32;
	enabled->depthClamp = features->depthClamp;
	enabled->depthBiasClamp = features->depthBiasClamp;
	enabled->fragmentStoresAndAtomics = features->fragmentStoresAndAtomics;
	enabled->textureCompressionBC = features->textureCompressionBC;
	enabled->samplerAnisotropy = features->samplerAnisotropy;
	enabled->sampleRateShading = features->sampleRateShading;
	enabled->occlusionQueryPrecise = features->occlusionQueryPrecise;
}

/* Names the GPU's vendor and architecture as the adapter information gives them; unknown ones stay "". */
static void
run_names(
	struct webgpu_run *run)
{
	VkPhysicalDeviceProperties properties;
	const char *found;
	size_t index;

	/* The identifier and the name of the chosen GPU. */
	vkGetPhysicalDeviceProperties(run->physical, &properties);
	run->vendor[0] = '\0';
	run->architecture[0] = '\0';

	/* The vendor by its identifier. */
	for (index = 0U; index < sizeof(run_vendors) / sizeof(run_vendors[0]); index++) {
		if (run_vendors[index].identifier == properties.vendorID)
			(void)snprintf(run->vendor, sizeof(run->vendor), "%s", run_vendors[index].name);
	}

	/* The architecture by a word of the name. */
	for (index = 0U; index < sizeof(run_architectures) / sizeof(run_architectures[0]); index++) {
		found = strstr(properties.deviceName, run_architectures[index].word);
		if (found != NULL) {
			(void)snprintf(run->architecture, sizeof(run->architecture), "%s", run_architectures[index].architecture);
			break;
		}
	}
}

/*
 * What a GPU gives for each limit of WebGPU.  A limit Vulkan has nothing to
 * compare with takes the default, which counts as reached.
 */
static void
run_reached(
	const struct webgpu_run_facts *facts,
	struct webgpu_limits *reached)
{
	const VkPhysicalDeviceLimits *limits;
	uint32_t largest;
	uint32_t sampled;
	uint32_t interstage;
	uint32_t stride;

	/* Starts with the defaults of a core device for what has no Vulkan limit. */
	limits = &facts->limits;
	webgpu_limits_default(0, reached);

	/* Textures: a 2D one is also drawn into and seen as a cube. */
	reached->max_texture_dimension_1d = limits->maxImageDimension1D;
	largest = run_least(limits->maxImageDimension2D, limits->maxImageDimensionCube);
	largest = run_least(largest, limits->maxFramebufferWidth);
	largest = run_least(largest, limits->maxFramebufferHeight);
	largest = run_least(largest, limits->maxViewportDimensions[0]);
	reached->max_texture_dimension_2d = run_least(largest, limits->maxViewportDimensions[1]);
	reached->max_texture_dimension_3d = limits->maxImageDimension3D;
	reached->max_texture_array_layers = limits->maxImageArrayLayers;

	/* Binding: a texture and its sampler are bound together, so both counts bound both. */
	reached->max_bind_groups = limits->maxBoundDescriptorSets;
	reached->max_immediate_size = limits->maxPushConstantsSize;
	reached->max_dynamic_uniform_buffers_per_pipeline_layout = limits->maxDescriptorSetUniformBuffersDynamic;
	reached->max_dynamic_storage_buffers_per_pipeline_layout = limits->maxDescriptorSetStorageBuffersDynamic;
	sampled = run_least(limits->maxPerStageDescriptorSamplers, limits->maxPerStageDescriptorSampledImages);
	reached->max_sampled_textures_per_shader_stage = sampled;
	reached->max_samplers_per_shader_stage = sampled;
	reached->max_storage_buffers_per_shader_stage = limits->maxPerStageDescriptorStorageBuffers;
	reached->max_storage_buffers_in_vertex_stage = limits->maxPerStageDescriptorStorageBuffers;
	reached->max_storage_buffers_in_fragment_stage = limits->maxPerStageDescriptorStorageBuffers;
	reached->max_storage_textures_per_shader_stage = limits->maxPerStageDescriptorStorageImages;
	reached->max_storage_textures_in_vertex_stage = limits->maxPerStageDescriptorStorageImages;
	reached->max_storage_textures_in_fragment_stage = limits->maxPerStageDescriptorStorageImages;
	reached->max_uniform_buffers_per_shader_stage = limits->maxPerStageDescriptorUniformBuffers;
	reached->max_uniform_buffer_binding_size = limits->maxUniformBufferRange;
	reached->max_storage_buffer_binding_size = limits->maxStorageBufferRange;
	reached->min_uniform_buffer_offset_alignment = (uint32_t)limits->minUniformBufferOffsetAlignment;
	reached->min_storage_buffer_offset_alignment = (uint32_t)limits->minStorageBufferOffsetAlignment;
	reached->max_buffer_size = facts->heap;

	/* Vertices: an attribute's offset may reach the last byte of the stride. */
	reached->max_vertex_buffers = limits->maxVertexInputBindings;
	reached->max_vertex_attributes = limits->maxVertexInputAttributes;
	stride = limits->maxVertexInputBindingStride;
	if (limits->maxVertexInputAttributeOffset < RUN_STRIDE - 1U)
		stride = run_least(stride, limits->maxVertexInputAttributeOffset + 1U);
	reached->max_vertex_buffer_array_stride = stride;

	/* Between stages a location holds four components, and the position takes one of the locations. */
	interstage = run_least(limits->maxVertexOutputComponents, limits->maxFragmentInputComponents) / 4U;
	if (interstage > 0U)
		interstage--;
	reached->max_inter_stage_shader_variables = interstage;

	/* Targets. */
	reached->max_color_attachments = run_least(limits->maxColorAttachments, limits->maxFragmentOutputAttachments);

	/* Compute. */
	reached->max_compute_workgroup_storage_size = limits->maxComputeSharedMemorySize;
	reached->max_compute_invocations_per_workgroup = limits->maxComputeWorkGroupInvocations;
	reached->max_compute_workgroup_size_x = limits->maxComputeWorkGroupSize[0];
	reached->max_compute_workgroup_size_y = limits->maxComputeWorkGroupSize[1];
	reached->max_compute_workgroup_size_z = limits->maxComputeWorkGroupSize[2];
	largest = run_least(limits->maxComputeWorkGroupCount[0], limits->maxComputeWorkGroupCount[1]);
	reached->max_compute_workgroups_per_dimension = run_least(largest, limits->maxComputeWorkGroupCount[2]);
}

/* Tells whether every limit reaches the defaults of a level. */
static int
run_meets(
	const struct webgpu_limits *reached,
	int compatibility)
{
	const struct webgpu_limit_info *info;
	struct webgpu_limits wanted;
	uint64_t have;
	uint64_t need;
	uint32_t index;

	/* Each limit against the level's default: an alignment may not be larger, a maximum not smaller. */
	webgpu_limits_default(compatibility, &wanted);
	for (index = 0U; index < WEBGPU_LIMIT_COUNT; index++) {
		info = webgpu_limit_info(index);
		have = webgpu_limit_get(reached, index);
		need = webgpu_limit_get(&wanted, index);
		if (info->alignment != 0 && have > need)
			return 0;
		if (info->alignment == 0 && have < need)
			return 0;
	}

	/* Succeeded: all reached. */
	return 1;
}

/* Tells whether the GPU draws into and samples multisampled color, depth and stencil with four samples. */
static int
run_samples(
	const VkPhysicalDeviceLimits *limits)
{
	/* Attachments. */
	if ((limits->framebufferColorSampleCounts & RUN_SAMPLES) == 0U)
		return 0;
	if ((limits->framebufferDepthSampleCounts & RUN_SAMPLES) == 0U)
		return 0;
	if ((limits->framebufferStencilSampleCounts & RUN_SAMPLES) == 0U)
		return 0;

	/* Sampled images. */
	if ((limits->sampledImageColorSampleCounts & RUN_SAMPLES) == 0U)
		return 0;
	if ((limits->sampledImageDepthSampleCounts & RUN_SAMPLES) == 0U)
		return 0;
	if ((limits->sampledImageStencilSampleCounts & RUN_SAMPLES) == 0U)
		return 0;

	/* Succeeded: four samples everywhere. */
	return 1;
}

/* The smaller of two counts. */
static uint32_t
run_least(
	uint32_t first,
	uint32_t second)
{
	/* The first when it is not larger. */
	if (first <= second)
		return first;

	/* Else the second. */
	return second;
}
