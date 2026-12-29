/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL platform discovery and query entry points backed by Vulkan devices
 * advertising VK_ZEDBSD_native_compute.
 */

#include "ocl-internal.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

static pthread_mutex_t g_platform_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_platform_inited = 0;
static struct _cl_platform_id g_platform;

static int ocl_device_has_native_ext(VkPhysicalDevice phys);
static uint32_t ocl_find_compute_family(VkPhysicalDevice phys);
static uint32_t ocl_find_host_mem_type(const VkPhysicalDeviceMemoryProperties *mem);
static uint64_t ocl_calc_global_mem(const VkPhysicalDeviceMemoryProperties *mem);

/* Returns monotonic wall-clock nanoseconds for event profiling and chunk timing. */
uint64_t
ocl_now_ns(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0ULL;
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Copies an info query payload following OpenCL size-return semantics. */
cl_int
ocl_copy_info(
	const void *src,
	size_t src_size,
	size_t param_value_size,
	void *param_value,
	size_t *param_value_size_ret)
{
	if (param_value_size_ret != NULL)
		*param_value_size_ret = src_size;
	if (param_value != NULL) {
		if (param_value_size < src_size)
			return CL_INVALID_VALUE;
		if (src_size != 0U)
			memcpy(param_value, src, src_size);
	}
	return CL_SUCCESS;
}

/* Checks whether a physical device advertises VK_ZEDBSD_native_compute. */
static int
ocl_device_has_native_ext(
	VkPhysicalDevice phys)
{
	uint32_t count;
	uint32_t index;
	VkExtensionProperties *exts;
	VkResult res;
	int found;

	count = 0U;
	res = vkEnumerateDeviceExtensionProperties(phys, NULL, &count, NULL);
	if (res != VK_SUCCESS || count == 0U)
		return 0;

	exts = calloc(count, sizeof(*exts));
	if (exts == NULL)
		return 0;

	res = vkEnumerateDeviceExtensionProperties(phys, NULL, &count, exts);
	found = 0;
	if (res == VK_SUCCESS || res == VK_INCOMPLETE) {
		for (index = 0U; index < count; index++) {
			if (strcmp(exts[index].extensionName, VK_ZEDBSD_NATIVE_COMPUTE_EXTENSION_NAME) == 0) {
				found = 1;
				break;
			}
		}
	}
	free(exts);
	return found;
}

/* Finds a queue family supporting VK_QUEUE_COMPUTE_BIT, or UINT32_MAX if none. */
static uint32_t
ocl_find_compute_family(
	VkPhysicalDevice phys)
{
	uint32_t count;
	uint32_t index;
	VkQueueFamilyProperties *props;
	uint32_t chosen;

	count = 0U;
	vkGetPhysicalDeviceQueueFamilyProperties(phys, &count, NULL);
	if (count == 0U)
		return UINT32_MAX;

	props = calloc(count, sizeof(*props));
	if (props == NULL)
		return UINT32_MAX;

	vkGetPhysicalDeviceQueueFamilyProperties(phys, &count, props);
	chosen = UINT32_MAX;
	for (index = 0U; index < count; index++) {
		if ((props[index].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0U) {
			chosen = index;
			break;
		}
	}
	free(props);
	return chosen;
}

/* Picks a host-visible, host-coherent memory type index, or UINT32_MAX. */
static uint32_t
ocl_find_host_mem_type(
	const VkPhysicalDeviceMemoryProperties *mem)
{
	uint32_t required;
	uint32_t index;

	required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	for (index = 0U; index < mem->memoryTypeCount; index++) {
		if ((mem->memoryTypes[index].propertyFlags & required) == required)
			return index;
	}
	for (index = 0U; index < mem->memoryTypeCount; index++) {
		if ((mem->memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0U)
			return index;
	}
	return UINT32_MAX;
}

/* Sums device-local (or total) Vulkan memory heap sizes as global memory size. */
static uint64_t
ocl_calc_global_mem(
	const VkPhysicalDeviceMemoryProperties *mem)
{
	uint64_t total;
	uint32_t index;

	total = 0ULL;
	for (index = 0U; index < mem->memoryHeapCount; index++) {
		if ((mem->memoryHeaps[index].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0U)
			total += (uint64_t)mem->memoryHeaps[index].size;
	}
	if (total == 0ULL) {
		for (index = 0U; index < mem->memoryHeapCount; index++)
			total += (uint64_t)mem->memoryHeaps[index].size;
	}
	if (total == 0ULL)
		total = 256ULL * 1024ULL * 1024ULL;
	return total;
}

/* Lazily initializes the singleton OpenCL platform and probes native-compute GPUs. */
cl_platform_id
ocl_platform_get(void)
{
	VkApplicationInfo app;
	VkInstanceCreateInfo ici;
	VkPhysicalDevice *phys_list;
	uint32_t phys_count;
	uint32_t index;
	VkResult res;

	pthread_mutex_lock(&g_platform_lock);
	if (g_platform_inited != 0) {
		pthread_mutex_unlock(&g_platform_lock);
		return &g_platform;
	}

	memset(&g_platform, 0, sizeof(g_platform));
	g_platform.magic = OCL_MAGIC_PLATFORM;

	memset(&app, 0, sizeof(app));
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.pApplicationName = "libOpenCL";
	app.applicationVersion = 1U;
	app.pEngineName = "zedBSD";
	app.engineVersion = 1U;
	app.apiVersion = VK_MAKE_API_VERSION(0, 1, 1, 0);

	memset(&ici, 0, sizeof(ici));
	ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	ici.pApplicationInfo = &app;

	res = vkCreateInstance(&ici, NULL, &g_platform.instance);
	if (res == VK_SUCCESS && g_platform.instance != VK_NULL_HANDLE) {
		g_platform.fn_get_native_props = (PFN_vkGetPhysicalDeviceNativeComputePropertiesZEDBSD)
		    vkGetInstanceProcAddr(g_platform.instance, "vkGetPhysicalDeviceNativeComputePropertiesZEDBSD");

		phys_count = 0U;
		if (g_platform.fn_get_native_props != NULL &&
		    vkEnumeratePhysicalDevices(g_platform.instance, &phys_count, NULL) == VK_SUCCESS &&
		    phys_count != 0U) {
			phys_list = calloc(phys_count, sizeof(*phys_list));
			if (phys_list != NULL) {
				res = vkEnumeratePhysicalDevices(g_platform.instance, &phys_count, phys_list);
				if ((res == VK_SUCCESS || res == VK_INCOMPLETE) && phys_count != 0U) {
					for (index = 0U; index < phys_count && g_platform.device_count < OCL_MAX_DEVICES; index++) {
						struct _cl_device_id *dev;
						VkPhysicalDeviceNativeComputePropertiesZEDBSD np;
						uint32_t family;
						uint32_t mem_type;

						if (phys_list[index] == VK_NULL_HANDLE)
							continue;
						if (!ocl_device_has_native_ext(phys_list[index]))
							continue;
						family = ocl_find_compute_family(phys_list[index]);
						if (family == UINT32_MAX)
							continue;

						memset(&np, 0, sizeof(np));
						np.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NATIVE_COMPUTE_PROPERTIES_ZEDBSD;
						if (g_platform.fn_get_native_props(phys_list[index], &np) != VK_SUCCESS)
							continue;
						if (np.properties.version != GPU_NATIVE_VERSION ||
						    np.properties.abi_version != 1U)
							continue;
						if (np.properties.isa_family != GPU_NATIVE_ISA_INTEL_EU &&
						    np.properties.isa_family != GPU_NATIVE_ISA_GSI1)
							continue;

						dev = &g_platform.devices[g_platform.device_count];
						memset(dev, 0, sizeof(*dev));
						dev->magic = OCL_MAGIC_DEVICE;
						dev->platform = &g_platform;
						dev->phys = phys_list[index];
						dev->compute_family = family;
						dev->native_props = np.properties;
						vkGetPhysicalDeviceProperties(phys_list[index], &dev->vk_props);
						vkGetPhysicalDeviceMemoryProperties(phys_list[index], &dev->mem_props);
						mem_type = ocl_find_host_mem_type(&dev->mem_props);
						if (mem_type == UINT32_MAX)
							continue;
						dev->host_mem_type = mem_type;
						dev->host_mem_coherent =
						    ((dev->mem_props.memoryTypes[mem_type].propertyFlags &
						      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0U) ? 1 : 0;
						dev->global_mem_bytes = ocl_calc_global_mem(&dev->mem_props);
						g_platform.device_count++;
					}
				}
				free(phys_list);
			}
		}
	}

	g_platform_inited = 1;
	pthread_mutex_unlock(&g_platform_lock);
	return &g_platform;
}

CL_API_ENTRY cl_int CL_API_CALL
clGetPlatformIDs(
	cl_uint num_entries,
	cl_platform_id *platforms,
	cl_uint *num_platforms)
{
	cl_platform_id plat;

	if ((platforms == NULL && num_platforms == NULL) ||
	    (platforms != NULL && num_entries == 0U))
		return CL_INVALID_VALUE;

	plat = ocl_platform_get();
	if (num_platforms != NULL)
		*num_platforms = 1U;
	if (platforms != NULL)
		platforms[0] = plat;
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clGetPlatformInfo(
	cl_platform_id platform,
	cl_platform_info param_name,
	size_t param_value_size,
	void *param_value,
	size_t *param_value_size_ret)
{
	cl_platform_id plat;
	cl_version numeric_ver;
	const char *str;

	plat = ocl_platform_get();
	if (platform != NULL && platform != plat)
		return CL_INVALID_PLATFORM;

	switch (param_name) {
	case CL_PLATFORM_PROFILE:
		str = "EMBEDDED_PROFILE";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_PLATFORM_VERSION:
		str = "OpenCL 3.0 zedBSD";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_PLATFORM_NAME:
		str = "zedBSD OpenCL";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_PLATFORM_VENDOR:
		str = "zedBSD";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_PLATFORM_EXTENSIONS:
		str = "cl_khr_il_program";
		return ocl_copy_info(str, strlen(str) + 1U, param_value_size, param_value, param_value_size_ret);
	case CL_PLATFORM_NUMERIC_VERSION:
		numeric_ver = CL_MAKE_VERSION(3U, 0U, 0U);
		return ocl_copy_info(&numeric_ver, sizeof(numeric_ver), param_value_size, param_value, param_value_size_ret);
	default:
		return CL_INVALID_VALUE;
	}
}
