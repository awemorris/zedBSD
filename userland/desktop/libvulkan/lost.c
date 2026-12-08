/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The public commands whose specification does not list
 * VK_ERROR_DEVICE_LOST (written by tools/maintain-lost.py from the Khronos
 * registry, vk.xml's errorcodes): each calls the library's definition and,
 * when that reports a lost device, returns a result the command lists
 * instead (Vulkan specification, "Lost Device": a command that does not
 * list VK_ERROR_DEVICE_LOST keeps to the results it lists).  The library
 * keeps the loss itself, which the commands that list it report.
 */

#define VULKAN_LOST_EXPORTS 1

#include "internal.h"

VkResult vulkan_lost_impl_vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo* pAllocateInfo, VkCommandBuffer* pCommandBuffers);
VkResult vulkan_lost_impl_vkAllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo* pAllocateInfo, VkDescriptorSet* pDescriptorSets);
VkResult vulkan_lost_impl_vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo* pAllocateInfo, const VkAllocationCallbacks* pAllocator, VkDeviceMemory* pMemory);
VkResult vulkan_lost_impl_vkBeginCommandBuffer(VkCommandBuffer commandBuffer, const VkCommandBufferBeginInfo* pBeginInfo);
VkResult vulkan_lost_impl_vkBindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize memoryOffset);
VkResult vulkan_lost_impl_vkBindBufferMemory2(VkDevice                                    device, uint32_t                                    bindInfoCount, const VkBindBufferMemoryInfo*               pBindInfos);
VkResult vulkan_lost_impl_vkBindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize memoryOffset);
VkResult vulkan_lost_impl_vkBindImageMemory2(VkDevice                                    device, uint32_t                                    bindInfoCount, const VkBindImageMemoryInfo*                pBindInfos);
VkResult vulkan_lost_impl_vkBindVideoSessionMemoryKHR(VkDevice                                    device, VkVideoSessionKHR                           videoSession, uint32_t                                    bindSessionMemoryInfoCount, const VkBindVideoSessionMemoryInfoKHR*      pBindSessionMemoryInfos);
VkResult vulkan_lost_impl_vkCreateBuffer(VkDevice device, const VkBufferCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkBuffer* pBuffer);
VkResult vulkan_lost_impl_vkCreateBufferView(VkDevice device, const VkBufferViewCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkBufferView* pView);
VkResult vulkan_lost_impl_vkCreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkCommandPool* pCommandPool);
VkResult vulkan_lost_impl_vkCreateComputePipelines(VkDevice device, VkPipelineCache pipelineCache, uint32_t createInfoCount, const VkComputePipelineCreateInfo* pCreateInfos, const VkAllocationCallbacks* pAllocator, VkPipeline* pPipelines);
VkResult vulkan_lost_impl_vkCreateDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkDescriptorPool* pDescriptorPool);
VkResult vulkan_lost_impl_vkCreateDescriptorSetLayout(VkDevice device, const VkDescriptorSetLayoutCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkDescriptorSetLayout* pSetLayout);
VkResult vulkan_lost_impl_vkCreateDescriptorUpdateTemplate(VkDevice                                    device, const VkDescriptorUpdateTemplateCreateInfo* pCreateInfo, const VkAllocationCallbacks*                pAllocator, VkDescriptorUpdateTemplate*                 pDescriptorUpdateTemplate);
VkResult vulkan_lost_impl_vkCreateDisplayModeKHR(VkPhysicalDevice physicalDevice, VkDisplayKHR display, const VkDisplayModeCreateInfoKHR* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkDisplayModeKHR* pMode);
VkResult vulkan_lost_impl_vkCreateDisplayPlaneSurfaceKHR(VkInstance instance, const VkDisplaySurfaceCreateInfoKHR* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkSurfaceKHR* pSurface);
VkResult vulkan_lost_impl_vkCreateEvent(VkDevice device, const VkEventCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkEvent* pEvent);
VkResult vulkan_lost_impl_vkCreateFence(VkDevice device, const VkFenceCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkFence* pFence);
VkResult vulkan_lost_impl_vkCreateFramebuffer(VkDevice device, const VkFramebufferCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkFramebuffer* pFramebuffer);
VkResult vulkan_lost_impl_vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache pipelineCache, uint32_t createInfoCount, const VkGraphicsPipelineCreateInfo* pCreateInfos, const VkAllocationCallbacks* pAllocator, VkPipeline* pPipelines);
VkResult vulkan_lost_impl_vkCreateImage(VkDevice device, const VkImageCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkImage* pImage);
VkResult vulkan_lost_impl_vkCreateImageView(VkDevice device, const VkImageViewCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkImageView* pView);
VkResult vulkan_lost_impl_vkCreateInstance(const VkInstanceCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkInstance* pInstance);
VkResult vulkan_lost_impl_vkCreatePipelineCache(VkDevice device, const VkPipelineCacheCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkPipelineCache* pPipelineCache);
VkResult vulkan_lost_impl_vkCreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkPipelineLayout* pPipelineLayout);
VkResult vulkan_lost_impl_vkCreateQueryPool(VkDevice device, const VkQueryPoolCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkQueryPool* pQueryPool);
VkResult vulkan_lost_impl_vkCreateRenderPass(VkDevice device, const VkRenderPassCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkRenderPass* pRenderPass);
VkResult vulkan_lost_impl_vkCreateRenderPass2(VkDevice                                    device, const VkRenderPassCreateInfo2*              pCreateInfo, const VkAllocationCallbacks*                pAllocator, VkRenderPass*                               pRenderPass);
VkResult vulkan_lost_impl_vkCreateSampler(VkDevice device, const VkSamplerCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkSampler* pSampler);
VkResult vulkan_lost_impl_vkCreateSamplerYcbcrConversion(VkDevice                                    device, const VkSamplerYcbcrConversionCreateInfo*   pCreateInfo, const VkAllocationCallbacks*                pAllocator, VkSamplerYcbcrConversion*                   pYcbcrConversion);
VkResult vulkan_lost_impl_vkCreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkSemaphore* pSemaphore);
VkResult vulkan_lost_impl_vkCreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkShaderModule* pShaderModule);
VkResult vulkan_lost_impl_vkCreateVideoSessionKHR(VkDevice                                    device, const VkVideoSessionCreateInfoKHR*          pCreateInfo, const VkAllocationCallbacks*                pAllocator, VkVideoSessionKHR*                          pVideoSession);
VkResult vulkan_lost_impl_vkCreateVideoSessionParametersKHR(VkDevice                                    device, const VkVideoSessionParametersCreateInfoKHR* pCreateInfo, const VkAllocationCallbacks*                pAllocator, VkVideoSessionParametersKHR*                pVideoSessionParameters);
VkResult vulkan_lost_impl_vkCreateWaylandSurfaceKHR(VkInstance instance, const VkWaylandSurfaceCreateInfoKHR *pCreateInfo, const VkAllocationCallbacks *pAllocator, VkSurfaceKHR *pSurface);
VkResult vulkan_lost_impl_vkDisplayPowerControlEXT(VkDevice                                    device, VkDisplayKHR                                display, const VkDisplayPowerInfoEXT*                pDisplayPowerInfo);
VkResult vulkan_lost_impl_vkEndCommandBuffer(VkCommandBuffer commandBuffer);
VkResult vulkan_lost_impl_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice physicalDevice, const char* pLayerName, uint32_t* pPropertyCount, VkExtensionProperties* pProperties);
VkResult vulkan_lost_impl_vkEnumerateDeviceLayerProperties(VkPhysicalDevice physicalDevice, uint32_t* pPropertyCount, VkLayerProperties* pProperties);
VkResult vulkan_lost_impl_vkEnumerateInstanceExtensionProperties(const char* pLayerName, uint32_t* pPropertyCount, VkExtensionProperties* pProperties);
VkResult vulkan_lost_impl_vkEnumerateInstanceLayerProperties(uint32_t* pPropertyCount, VkLayerProperties* pProperties);
VkResult vulkan_lost_impl_vkEnumerateInstanceVersion(uint32_t*                                   pApiVersion);
VkResult vulkan_lost_impl_vkEnumeratePhysicalDeviceGroups(VkInstance                                  instance, uint32_t*                                   pPhysicalDeviceGroupCount, VkPhysicalDeviceGroupProperties*            pPhysicalDeviceGroupProperties);
VkResult vulkan_lost_impl_vkEnumeratePhysicalDevices(VkInstance instance, uint32_t* pPhysicalDeviceCount, VkPhysicalDevice* pPhysicalDevices);
VkResult vulkan_lost_impl_vkFlushMappedMemoryRanges(VkDevice device, uint32_t memoryRangeCount, const VkMappedMemoryRange* pMemoryRanges);
VkResult vulkan_lost_impl_vkFreeDescriptorSets(VkDevice device, VkDescriptorPool descriptorPool, uint32_t descriptorSetCount, const VkDescriptorSet* pDescriptorSets);
VkResult vulkan_lost_impl_vkGetDisplayModeProperties2KHR(VkPhysicalDevice                            physicalDevice, VkDisplayKHR                                display, uint32_t*                                   pPropertyCount, VkDisplayModeProperties2KHR*                pProperties);
VkResult vulkan_lost_impl_vkGetDisplayModePropertiesKHR(VkPhysicalDevice physicalDevice, VkDisplayKHR display, uint32_t* pPropertyCount, VkDisplayModePropertiesKHR* pProperties);
VkResult vulkan_lost_impl_vkGetDisplayPlaneCapabilities2KHR(VkPhysicalDevice                            physicalDevice, const VkDisplayPlaneInfo2KHR*               pDisplayPlaneInfo, VkDisplayPlaneCapabilities2KHR*             pCapabilities);
VkResult vulkan_lost_impl_vkGetDisplayPlaneCapabilitiesKHR(VkPhysicalDevice physicalDevice, VkDisplayModeKHR mode, uint32_t planeIndex, VkDisplayPlaneCapabilitiesKHR* pCapabilities);
VkResult vulkan_lost_impl_vkGetDisplayPlaneSupportedDisplaysKHR(VkPhysicalDevice physicalDevice, uint32_t planeIndex, uint32_t* pDisplayCount, VkDisplayKHR* pDisplays);
VkResult vulkan_lost_impl_vkGetEncodedVideoSessionParametersKHR(VkDevice                                    device, const VkVideoEncodeSessionParametersGetInfoKHR* pVideoSessionParametersInfo, VkVideoEncodeSessionParametersFeedbackInfoKHR* pFeedbackInfo, size_t*                                     pDataSize, void*                                       pData);
VkResult vulkan_lost_impl_vkGetFenceFdKHR(VkDevice                                    device, const VkFenceGetFdInfoKHR*                  pGetFdInfo, int*                                        pFd);
VkResult vulkan_lost_impl_vkGetMemoryFdKHR(VkDevice                                    device, const VkMemoryGetFdInfoKHR*                 pGetFdInfo, int*                                        pFd);
VkResult vulkan_lost_impl_vkGetMemoryFdPropertiesKHR(VkDevice                                    device, VkExternalMemoryHandleTypeFlagBits          handleType, int                                         fd, VkMemoryFdPropertiesKHR*                    pMemoryFdProperties);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceDisplayPlaneProperties2KHR(VkPhysicalDevice                            physicalDevice, uint32_t*                                   pPropertyCount, VkDisplayPlaneProperties2KHR*               pProperties);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceDisplayPlanePropertiesKHR(VkPhysicalDevice physicalDevice, uint32_t* pPropertyCount, VkDisplayPlanePropertiesKHR* pProperties);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceDisplayProperties2KHR(VkPhysicalDevice                            physicalDevice, uint32_t*                                   pPropertyCount, VkDisplayProperties2KHR*                    pProperties);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceDisplayPropertiesKHR(VkPhysicalDevice physicalDevice, uint32_t* pPropertyCount, VkDisplayPropertiesKHR* pProperties);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceImageFormatProperties(VkPhysicalDevice physicalDevice, VkFormat format, VkImageType type, VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties* pImageFormatProperties);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice                            physicalDevice, const VkPhysicalDeviceImageFormatInfo2*     pImageFormatInfo, VkImageFormatProperties2*                   pImageFormatProperties);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceImageFormatProperties2KHR(VkPhysicalDevice                            physicalDevice, const VkPhysicalDeviceImageFormatInfo2*     pImageFormatInfo, VkImageFormatProperties2*                   pImageFormatProperties);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceSurfaceCapabilities2EXT(VkPhysicalDevice                            physicalDevice, VkSurfaceKHR                                surface, VkSurfaceCapabilities2EXT*                  pSurfaceCapabilities);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice                            physicalDevice, const VkPhysicalDeviceSurfaceInfo2KHR*      pSurfaceInfo, VkSurfaceCapabilities2KHR*                  pSurfaceCapabilities);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice physicalDevice, VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR* pSurfaceCapabilities);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceSurfaceFormats2KHR(VkPhysicalDevice                            physicalDevice, const VkPhysicalDeviceSurfaceInfo2KHR*      pSurfaceInfo, uint32_t*                                   pSurfaceFormatCount, VkSurfaceFormat2KHR*                        pSurfaceFormats);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice physicalDevice, VkSurfaceKHR surface, uint32_t* pSurfaceFormatCount, VkSurfaceFormatKHR* pSurfaceFormats);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice physicalDevice, VkSurfaceKHR surface, uint32_t* pPresentModeCount, VkPresentModeKHR* pPresentModes);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice physicalDevice, uint32_t queueFamilyIndex, VkSurfaceKHR surface, VkBool32* pSupported);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceVideoCapabilitiesKHR(VkPhysicalDevice                            physicalDevice, const VkVideoProfileInfoKHR*                pVideoProfile, VkVideoCapabilitiesKHR*                     pCapabilities);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(VkPhysicalDevice                            physicalDevice, const VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR* pQualityLevelInfo, VkVideoEncodeQualityLevelPropertiesKHR*     pQualityLevelProperties);
VkResult vulkan_lost_impl_vkGetPhysicalDeviceVideoFormatPropertiesKHR(VkPhysicalDevice                            physicalDevice, const VkPhysicalDeviceVideoFormatInfoKHR*   pVideoFormatInfo, uint32_t*                                   pVideoFormatPropertyCount, VkVideoFormatPropertiesKHR*                 pVideoFormatProperties);
VkResult vulkan_lost_impl_vkGetPipelineCacheData(VkDevice device, VkPipelineCache pipelineCache, size_t* pDataSize, void* pData);
VkResult vulkan_lost_impl_vkGetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t* pSwapchainImageCount, VkImage* pSwapchainImages);
VkResult vulkan_lost_impl_vkGetVideoSessionMemoryRequirementsKHR(VkDevice                                    device, VkVideoSessionKHR                           videoSession, uint32_t*                                   pMemoryRequirementsCount, VkVideoSessionMemoryRequirementsKHR*        pMemoryRequirements);
VkResult vulkan_lost_impl_vkImportFenceFdKHR(VkDevice                                    device, const VkImportFenceFdInfoKHR*               pImportFenceFdInfo);
VkResult vulkan_lost_impl_vkInvalidateMappedMemoryRanges(VkDevice device, uint32_t memoryRangeCount, const VkMappedMemoryRange* pMemoryRanges);
VkResult vulkan_lost_impl_vkMapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags flags, void** ppData);
VkResult vulkan_lost_impl_vkMergePipelineCaches(VkDevice device, VkPipelineCache dstCache, uint32_t srcCacheCount, const VkPipelineCache* pSrcCaches);
VkResult vulkan_lost_impl_vkRegisterDeviceEventEXT(VkDevice                                    device, const VkDeviceEventInfoEXT*                 pDeviceEventInfo, const VkAllocationCallbacks*                pAllocator, VkFence*                                    pFence);
VkResult vulkan_lost_impl_vkRegisterDisplayEventEXT(VkDevice                                    device, VkDisplayKHR                                display, const VkDisplayEventInfoEXT*                pDisplayEventInfo, const VkAllocationCallbacks*                pAllocator, VkFence*                                    pFence);
VkResult vulkan_lost_impl_vkReleaseSwapchainImagesEXT(VkDevice                                    device, const VkReleaseSwapchainImagesInfoEXT*      pReleaseInfo);
VkResult vulkan_lost_impl_vkResetCommandBuffer(VkCommandBuffer commandBuffer, VkCommandBufferResetFlags flags);
VkResult vulkan_lost_impl_vkResetCommandPool(VkDevice device, VkCommandPool commandPool, VkCommandPoolResetFlags flags);
VkResult vulkan_lost_impl_vkResetDescriptorPool(VkDevice device, VkDescriptorPool descriptorPool, VkDescriptorPoolResetFlags flags);
VkResult vulkan_lost_impl_vkResetEvent(VkDevice device, VkEvent event);
VkResult vulkan_lost_impl_vkResetFences(VkDevice device, uint32_t fenceCount, const VkFence* pFences);
VkResult vulkan_lost_impl_vkSetEvent(VkDevice device, VkEvent event);
VkResult vulkan_lost_impl_vkSignalSemaphore(VkDevice                                    device, const VkSemaphoreSignalInfo*                pSignalInfo);
VkResult vulkan_lost_impl_vkUpdateVideoSessionParametersKHR(VkDevice                                    device, VkVideoSessionParametersKHR                 videoSessionParameters, const VkVideoSessionParametersUpdateInfoKHR* pUpdateInfo);

/*
 * vkAllocateCommandBuffers, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkAllocateCommandBuffers(
	VkDevice device,
	const VkCommandBufferAllocateInfo* pAllocateInfo,
	VkCommandBuffer* pCommandBuffers)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkAllocateCommandBuffers(device, pAllocateInfo, pCommandBuffers);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkAllocateDescriptorSets, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_FRAGMENTED_POOL, VK_ERROR_OUT_OF_POOL_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkAllocateDescriptorSets(
	VkDevice device,
	const VkDescriptorSetAllocateInfo* pAllocateInfo,
	VkDescriptorSet* pDescriptorSets)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkAllocateDescriptorSets(device, pAllocateInfo, pDescriptorSets);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkAllocateMemory, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_EXTERNAL_HANDLE, VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkAllocateMemory(
	VkDevice device,
	const VkMemoryAllocateInfo* pAllocateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkDeviceMemory* pMemory)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkAllocateMemory(device, pAllocateInfo, pAllocator, pMemory);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkBeginCommandBuffer, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkBeginCommandBuffer(
	VkCommandBuffer commandBuffer,
	const VkCommandBufferBeginInfo* pBeginInfo)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkBeginCommandBuffer(commandBuffer, pBeginInfo);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkBindBufferMemory, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkBindBufferMemory(
	VkDevice device,
	VkBuffer buffer,
	VkDeviceMemory memory,
	VkDeviceSize memoryOffset)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkBindBufferMemory(device, buffer, memory, memoryOffset);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkBindBufferMemory2, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkBindBufferMemory2(
	VkDevice                                    device,
	uint32_t                                    bindInfoCount,
	const VkBindBufferMemoryInfo*               pBindInfos)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkBindBufferMemory2(device, bindInfoCount, pBindInfos);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkBindImageMemory, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkBindImageMemory(
	VkDevice device,
	VkImage image,
	VkDeviceMemory memory,
	VkDeviceSize memoryOffset)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkBindImageMemory(device, image, memory, memoryOffset);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkBindImageMemory2, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkBindImageMemory2(
	VkDevice                                    device,
	uint32_t                                    bindInfoCount,
	const VkBindImageMemoryInfo*                pBindInfos)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkBindImageMemory2(device, bindInfoCount, pBindInfos);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkBindVideoSessionMemoryKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkBindVideoSessionMemoryKHR(
	VkDevice                                    device,
	VkVideoSessionKHR                           videoSession,
	uint32_t                                    bindSessionMemoryInfoCount,
	const VkBindVideoSessionMemoryInfoKHR*      pBindSessionMemoryInfos)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkBindVideoSessionMemoryKHR(device, videoSession, bindSessionMemoryInfoCount, pBindSessionMemoryInfos);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateBuffer, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateBuffer(
	VkDevice device,
	const VkBufferCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkBuffer* pBuffer)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateBuffer(device, pCreateInfo, pAllocator, pBuffer);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateBufferView, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateBufferView(
	VkDevice device,
	const VkBufferViewCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkBufferView* pView)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateBufferView(device, pCreateInfo, pAllocator, pView);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateCommandPool, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateCommandPool(
	VkDevice device,
	const VkCommandPoolCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkCommandPool* pCommandPool)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateCommandPool(device, pCreateInfo, pAllocator, pCommandPool);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateComputePipelines, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_NO_PIPELINE_MATCH, VK_ERROR_OUT_OF_POOL_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateComputePipelines(
	VkDevice device,
	VkPipelineCache pipelineCache,
	uint32_t createInfoCount,
	const VkComputePipelineCreateInfo* pCreateInfos,
	const VkAllocationCallbacks* pAllocator,
	VkPipeline* pPipelines)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateComputePipelines(device, pipelineCache, createInfoCount, pCreateInfos, pAllocator, pPipelines);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateDescriptorPool, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_FRAGMENTATION_EXT: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateDescriptorPool(
	VkDevice device,
	const VkDescriptorPoolCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkDescriptorPool* pDescriptorPool)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateDescriptorPool(device, pCreateInfo, pAllocator, pDescriptorPool);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateDescriptorSetLayout, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateDescriptorSetLayout(
	VkDevice device,
	const VkDescriptorSetLayoutCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkDescriptorSetLayout* pSetLayout)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateDescriptorSetLayout(device, pCreateInfo, pAllocator, pSetLayout);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateDescriptorUpdateTemplate, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateDescriptorUpdateTemplate(
	VkDevice                                    device,
	const VkDescriptorUpdateTemplateCreateInfo* pCreateInfo,
	const VkAllocationCallbacks*                pAllocator,
	VkDescriptorUpdateTemplate*                 pDescriptorUpdateTemplate)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateDescriptorUpdateTemplate(device, pCreateInfo, pAllocator, pDescriptorUpdateTemplate);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateDisplayModeKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INITIALIZATION_FAILED: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateDisplayModeKHR(
	VkPhysicalDevice physicalDevice,
	VkDisplayKHR display,
	const VkDisplayModeCreateInfoKHR* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkDisplayModeKHR* pMode)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateDisplayModeKHR(physicalDevice, display, pCreateInfo, pAllocator, pMode);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateDisplayPlaneSurfaceKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateDisplayPlaneSurfaceKHR(
	VkInstance instance,
	const VkDisplaySurfaceCreateInfoKHR* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkSurfaceKHR* pSurface)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateDisplayPlaneSurfaceKHR(instance, pCreateInfo, pAllocator, pSurface);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateEvent, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateEvent(
	VkDevice device,
	const VkEventCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkEvent* pEvent)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateEvent(device, pCreateInfo, pAllocator, pEvent);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateFence, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateFence(
	VkDevice device,
	const VkFenceCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkFence* pFence)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateFence(device, pCreateInfo, pAllocator, pFence);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateFramebuffer, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateFramebuffer(
	VkDevice device,
	const VkFramebufferCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkFramebuffer* pFramebuffer)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateFramebuffer(device, pCreateInfo, pAllocator, pFramebuffer);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateGraphicsPipelines, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_NO_PIPELINE_MATCH, VK_ERROR_OUT_OF_POOL_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateGraphicsPipelines(
	VkDevice device,
	VkPipelineCache pipelineCache,
	uint32_t createInfoCount,
	const VkGraphicsPipelineCreateInfo* pCreateInfos,
	const VkAllocationCallbacks* pAllocator,
	VkPipeline* pPipelines)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateGraphicsPipelines(device, pipelineCache, createInfoCount, pCreateInfos, pAllocator, pPipelines);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateImage, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_COMPRESSION_EXHAUSTED_EXT, VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateImage(
	VkDevice device,
	const VkImageCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkImage* pImage)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateImage(device, pCreateInfo, pAllocator, pImage);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateImageView, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateImageView(
	VkDevice device,
	const VkImageViewCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkImageView* pView)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateImageView(device, pCreateInfo, pAllocator, pView);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateInstance, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INITIALIZATION_FAILED, VK_ERROR_LAYER_NOT_PRESENT, VK_ERROR_EXTENSION_NOT_PRESENT, VK_ERROR_INCOMPATIBLE_DRIVER: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateInstance(
	const VkInstanceCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkInstance* pInstance)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateInstance(pCreateInfo, pAllocator, pInstance);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreatePipelineCache, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_PIPELINE_CACHE_DATA: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreatePipelineCache(
	VkDevice device,
	const VkPipelineCacheCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkPipelineCache* pPipelineCache)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreatePipelineCache(device, pCreateInfo, pAllocator, pPipelineCache);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreatePipelineLayout, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreatePipelineLayout(
	VkDevice device,
	const VkPipelineLayoutCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkPipelineLayout* pPipelineLayout)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreatePipelineLayout(device, pCreateInfo, pAllocator, pPipelineLayout);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateQueryPool, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateQueryPool(
	VkDevice device,
	const VkQueryPoolCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkQueryPool* pQueryPool)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateQueryPool(device, pCreateInfo, pAllocator, pQueryPool);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateRenderPass, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateRenderPass(
	VkDevice device,
	const VkRenderPassCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkRenderPass* pRenderPass)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateRenderPass(device, pCreateInfo, pAllocator, pRenderPass);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateRenderPass2, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateRenderPass2(
	VkDevice                                    device,
	const VkRenderPassCreateInfo2*              pCreateInfo,
	const VkAllocationCallbacks*                pAllocator,
	VkRenderPass*                               pRenderPass)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateRenderPass2(device, pCreateInfo, pAllocator, pRenderPass);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateSampler, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateSampler(
	VkDevice device,
	const VkSamplerCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkSampler* pSampler)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateSampler(device, pCreateInfo, pAllocator, pSampler);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateSamplerYcbcrConversion, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateSamplerYcbcrConversion(
	VkDevice                                    device,
	const VkSamplerYcbcrConversionCreateInfo*   pCreateInfo,
	const VkAllocationCallbacks*                pAllocator,
	VkSamplerYcbcrConversion*                   pYcbcrConversion)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateSamplerYcbcrConversion(device, pCreateInfo, pAllocator, pYcbcrConversion);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateSemaphore, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateSemaphore(
	VkDevice device,
	const VkSemaphoreCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkSemaphore* pSemaphore)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateSemaphore(device, pCreateInfo, pAllocator, pSemaphore);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateShaderModule, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_SHADER_NV: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateShaderModule(
	VkDevice device,
	const VkShaderModuleCreateInfo* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkShaderModule* pShaderModule)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateShaderModule(device, pCreateInfo, pAllocator, pShaderModule);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateVideoSessionKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INITIALIZATION_FAILED, VK_ERROR_VIDEO_STD_VERSION_NOT_SUPPORTED_KHR, VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateVideoSessionKHR(
	VkDevice                                    device,
	const VkVideoSessionCreateInfoKHR*          pCreateInfo,
	const VkAllocationCallbacks*                pAllocator,
	VkVideoSessionKHR*                          pVideoSession)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateVideoSessionKHR(device, pCreateInfo, pAllocator, pVideoSession);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateVideoSessionParametersKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INITIALIZATION_FAILED, VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateVideoSessionParametersKHR(
	VkDevice                                    device,
	const VkVideoSessionParametersCreateInfoKHR* pCreateInfo,
	const VkAllocationCallbacks*                pAllocator,
	VkVideoSessionParametersKHR*                pVideoSessionParameters)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateVideoSessionParametersKHR(device, pCreateInfo, pAllocator, pVideoSessionParameters);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkCreateWaylandSurfaceKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateWaylandSurfaceKHR(
	VkInstance instance,
	const VkWaylandSurfaceCreateInfoKHR *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkSurfaceKHR *pSurface)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkCreateWaylandSurfaceKHR(instance, pCreateInfo, pAllocator, pSurface);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkDisplayPowerControlEXT, which lists VK_ERROR_OUT_OF_HOST_MEMORY: a lost device reports VK_ERROR_OUT_OF_HOST_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkDisplayPowerControlEXT(
	VkDevice                                    device,
	VkDisplayKHR                                display,
	const VkDisplayPowerInfoEXT*                pDisplayPowerInfo)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkDisplayPowerControlEXT(device, display, pDisplayPowerInfo);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkEndCommandBuffer, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkEndCommandBuffer(
	VkCommandBuffer commandBuffer)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkEndCommandBuffer(commandBuffer);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkEnumerateDeviceExtensionProperties, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_LAYER_NOT_PRESENT: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateDeviceExtensionProperties(
	VkPhysicalDevice physicalDevice,
	const char* pLayerName,
	uint32_t* pPropertyCount,
	VkExtensionProperties* pProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkEnumerateDeviceExtensionProperties(physicalDevice, pLayerName, pPropertyCount, pProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkEnumerateDeviceLayerProperties, which lists no error: a lost device reports VK_SUCCESS.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateDeviceLayerProperties(
	VkPhysicalDevice physicalDevice,
	uint32_t* pPropertyCount,
	VkLayerProperties* pProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkEnumerateDeviceLayerProperties(physicalDevice, pPropertyCount, pProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_SUCCESS;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkEnumerateInstanceExtensionProperties, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_LAYER_NOT_PRESENT: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceExtensionProperties(
	const char* pLayerName,
	uint32_t* pPropertyCount,
	VkExtensionProperties* pProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkEnumerateInstanceExtensionProperties(pLayerName, pPropertyCount, pProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkEnumerateInstanceLayerProperties, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceLayerProperties(
	uint32_t* pPropertyCount,
	VkLayerProperties* pProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkEnumerateInstanceLayerProperties(pPropertyCount, pProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkEnumerateInstanceVersion, which lists VK_ERROR_OUT_OF_HOST_MEMORY: a lost device reports VK_ERROR_OUT_OF_HOST_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceVersion(
	uint32_t*                                   pApiVersion)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkEnumerateInstanceVersion(pApiVersion);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkEnumeratePhysicalDeviceGroups, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INITIALIZATION_FAILED: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkEnumeratePhysicalDeviceGroups(
	VkInstance                                  instance,
	uint32_t*                                   pPhysicalDeviceGroupCount,
	VkPhysicalDeviceGroupProperties*            pPhysicalDeviceGroupProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkEnumeratePhysicalDeviceGroups(instance, pPhysicalDeviceGroupCount, pPhysicalDeviceGroupProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkEnumeratePhysicalDevices, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INITIALIZATION_FAILED: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkEnumeratePhysicalDevices(
	VkInstance instance,
	uint32_t* pPhysicalDeviceCount,
	VkPhysicalDevice* pPhysicalDevices)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkEnumeratePhysicalDevices(instance, pPhysicalDeviceCount, pPhysicalDevices);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkFlushMappedMemoryRanges, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkFlushMappedMemoryRanges(
	VkDevice device,
	uint32_t memoryRangeCount,
	const VkMappedMemoryRange* pMemoryRanges)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkFlushMappedMemoryRanges(device, memoryRangeCount, pMemoryRanges);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkFreeDescriptorSets, which lists no error: a lost device reports VK_SUCCESS.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkFreeDescriptorSets(
	VkDevice device,
	VkDescriptorPool descriptorPool,
	uint32_t descriptorSetCount,
	const VkDescriptorSet* pDescriptorSets)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkFreeDescriptorSets(device, descriptorPool, descriptorSetCount, pDescriptorSets);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_SUCCESS;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetDisplayModeProperties2KHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetDisplayModeProperties2KHR(
	VkPhysicalDevice                            physicalDevice,
	VkDisplayKHR                                display,
	uint32_t*                                   pPropertyCount,
	VkDisplayModeProperties2KHR*                pProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetDisplayModeProperties2KHR(physicalDevice, display, pPropertyCount, pProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetDisplayModePropertiesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetDisplayModePropertiesKHR(
	VkPhysicalDevice physicalDevice,
	VkDisplayKHR display,
	uint32_t* pPropertyCount,
	VkDisplayModePropertiesKHR* pProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetDisplayModePropertiesKHR(physicalDevice, display, pPropertyCount, pProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetDisplayPlaneCapabilities2KHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetDisplayPlaneCapabilities2KHR(
	VkPhysicalDevice                            physicalDevice,
	const VkDisplayPlaneInfo2KHR*               pDisplayPlaneInfo,
	VkDisplayPlaneCapabilities2KHR*             pCapabilities)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetDisplayPlaneCapabilities2KHR(physicalDevice, pDisplayPlaneInfo, pCapabilities);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetDisplayPlaneCapabilitiesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetDisplayPlaneCapabilitiesKHR(
	VkPhysicalDevice physicalDevice,
	VkDisplayModeKHR mode,
	uint32_t planeIndex,
	VkDisplayPlaneCapabilitiesKHR* pCapabilities)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetDisplayPlaneCapabilitiesKHR(physicalDevice, mode, planeIndex, pCapabilities);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetDisplayPlaneSupportedDisplaysKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetDisplayPlaneSupportedDisplaysKHR(
	VkPhysicalDevice physicalDevice,
	uint32_t planeIndex,
	uint32_t* pDisplayCount,
	VkDisplayKHR* pDisplays)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetDisplayPlaneSupportedDisplaysKHR(physicalDevice, planeIndex, pDisplayCount, pDisplays);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetEncodedVideoSessionParametersKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetEncodedVideoSessionParametersKHR(
	VkDevice                                    device,
	const VkVideoEncodeSessionParametersGetInfoKHR* pVideoSessionParametersInfo,
	VkVideoEncodeSessionParametersFeedbackInfoKHR* pFeedbackInfo,
	size_t*                                     pDataSize,
	void*                                       pData)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetEncodedVideoSessionParametersKHR(device, pVideoSessionParametersInfo, pFeedbackInfo, pDataSize, pData);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetFenceFdKHR, which lists VK_ERROR_TOO_MANY_OBJECTS, VK_ERROR_OUT_OF_HOST_MEMORY: a lost device reports VK_ERROR_OUT_OF_HOST_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetFenceFdKHR(
	VkDevice                                    device,
	const VkFenceGetFdInfoKHR*                  pGetFdInfo,
	int*                                        pFd)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetFenceFdKHR(device, pGetFdInfo, pFd);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetMemoryFdKHR, which lists VK_ERROR_TOO_MANY_OBJECTS, VK_ERROR_OUT_OF_HOST_MEMORY: a lost device reports VK_ERROR_OUT_OF_HOST_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetMemoryFdKHR(
	VkDevice                                    device,
	const VkMemoryGetFdInfoKHR*                 pGetFdInfo,
	int*                                        pFd)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetMemoryFdKHR(device, pGetFdInfo, pFd);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetMemoryFdPropertiesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_INVALID_EXTERNAL_HANDLE: a lost device reports VK_ERROR_OUT_OF_HOST_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetMemoryFdPropertiesKHR(
	VkDevice                                    device,
	VkExternalMemoryHandleTypeFlagBits          handleType,
	int                                         fd,
	VkMemoryFdPropertiesKHR*                    pMemoryFdProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetMemoryFdPropertiesKHR(device, handleType, fd, pMemoryFdProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceDisplayPlaneProperties2KHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceDisplayPlaneProperties2KHR(
	VkPhysicalDevice                            physicalDevice,
	uint32_t*                                   pPropertyCount,
	VkDisplayPlaneProperties2KHR*               pProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceDisplayPlaneProperties2KHR(physicalDevice, pPropertyCount, pProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceDisplayPlanePropertiesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceDisplayPlanePropertiesKHR(
	VkPhysicalDevice physicalDevice,
	uint32_t* pPropertyCount,
	VkDisplayPlanePropertiesKHR* pProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceDisplayPlanePropertiesKHR(physicalDevice, pPropertyCount, pProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceDisplayProperties2KHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceDisplayProperties2KHR(
	VkPhysicalDevice                            physicalDevice,
	uint32_t*                                   pPropertyCount,
	VkDisplayProperties2KHR*                    pProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceDisplayProperties2KHR(physicalDevice, pPropertyCount, pProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceDisplayPropertiesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceDisplayPropertiesKHR(
	VkPhysicalDevice physicalDevice,
	uint32_t* pPropertyCount,
	VkDisplayPropertiesKHR* pProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceDisplayPropertiesKHR(physicalDevice, pPropertyCount, pProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceImageFormatProperties, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_FORMAT_NOT_SUPPORTED: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceImageFormatProperties(
	VkPhysicalDevice physicalDevice,
	VkFormat format,
	VkImageType type,
	VkImageTiling tiling,
	VkImageUsageFlags usage,
	VkImageCreateFlags flags,
	VkImageFormatProperties* pImageFormatProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceImageFormatProperties(physicalDevice, format, type, tiling, usage, flags, pImageFormatProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceImageFormatProperties2, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_FORMAT_NOT_SUPPORTED, VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceImageFormatProperties2(
	VkPhysicalDevice                            physicalDevice,
	const VkPhysicalDeviceImageFormatInfo2*     pImageFormatInfo,
	VkImageFormatProperties2*                   pImageFormatProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceImageFormatProperties2(physicalDevice, pImageFormatInfo, pImageFormatProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceImageFormatProperties2KHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_FORMAT_NOT_SUPPORTED, VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceImageFormatProperties2KHR(
	VkPhysicalDevice                            physicalDevice,
	const VkPhysicalDeviceImageFormatInfo2*     pImageFormatInfo,
	VkImageFormatProperties2*                   pImageFormatProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceImageFormatProperties2KHR(physicalDevice, pImageFormatInfo, pImageFormatProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceSurfaceCapabilities2EXT, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_SURFACE_LOST_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceCapabilities2EXT(
	VkPhysicalDevice                            physicalDevice,
	VkSurfaceKHR                                surface,
	VkSurfaceCapabilities2EXT*                  pSurfaceCapabilities)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceSurfaceCapabilities2EXT(physicalDevice, surface, pSurfaceCapabilities);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceSurfaceCapabilities2KHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_SURFACE_LOST_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceCapabilities2KHR(
	VkPhysicalDevice                            physicalDevice,
	const VkPhysicalDeviceSurfaceInfo2KHR*      pSurfaceInfo,
	VkSurfaceCapabilities2KHR*                  pSurfaceCapabilities)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceSurfaceCapabilities2KHR(physicalDevice, pSurfaceInfo, pSurfaceCapabilities);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceSurfaceCapabilitiesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_SURFACE_LOST_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
	VkPhysicalDevice physicalDevice,
	VkSurfaceKHR surface,
	VkSurfaceCapabilitiesKHR* pSurfaceCapabilities)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, pSurfaceCapabilities);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceSurfaceFormats2KHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_SURFACE_LOST_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceFormats2KHR(
	VkPhysicalDevice                            physicalDevice,
	const VkPhysicalDeviceSurfaceInfo2KHR*      pSurfaceInfo,
	uint32_t*                                   pSurfaceFormatCount,
	VkSurfaceFormat2KHR*                        pSurfaceFormats)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceSurfaceFormats2KHR(physicalDevice, pSurfaceInfo, pSurfaceFormatCount, pSurfaceFormats);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceSurfaceFormatsKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_SURFACE_LOST_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceFormatsKHR(
	VkPhysicalDevice physicalDevice,
	VkSurfaceKHR surface,
	uint32_t* pSurfaceFormatCount,
	VkSurfaceFormatKHR* pSurfaceFormats)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, pSurfaceFormatCount, pSurfaceFormats);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceSurfacePresentModesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_SURFACE_LOST_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfacePresentModesKHR(
	VkPhysicalDevice physicalDevice,
	VkSurfaceKHR surface,
	uint32_t* pPresentModeCount,
	VkPresentModeKHR* pPresentModes)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice, surface, pPresentModeCount, pPresentModes);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceSurfaceSupportKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_SURFACE_LOST_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceSupportKHR(
	VkPhysicalDevice physicalDevice,
	uint32_t queueFamilyIndex,
	VkSurfaceKHR surface,
	VkBool32* pSupported)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice, queueFamilyIndex, surface, pSupported);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceVideoCapabilitiesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceVideoCapabilitiesKHR(
	VkPhysicalDevice                            physicalDevice,
	const VkVideoProfileInfoKHR*                pVideoProfile,
	VkVideoCapabilitiesKHR*                     pCapabilities)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceVideoCapabilitiesKHR(physicalDevice, pVideoProfile, pCapabilities);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
	VkPhysicalDevice                            physicalDevice,
	const VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR* pQualityLevelInfo,
	VkVideoEncodeQualityLevelPropertiesKHR*     pQualityLevelProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(physicalDevice, pQualityLevelInfo, pQualityLevelProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPhysicalDeviceVideoFormatPropertiesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR, VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceVideoFormatPropertiesKHR(
	VkPhysicalDevice                            physicalDevice,
	const VkPhysicalDeviceVideoFormatInfoKHR*   pVideoFormatInfo,
	uint32_t*                                   pVideoFormatPropertyCount,
	VkVideoFormatPropertiesKHR*                 pVideoFormatProperties)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPhysicalDeviceVideoFormatPropertiesKHR(physicalDevice, pVideoFormatInfo, pVideoFormatPropertyCount, pVideoFormatProperties);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetPipelineCacheData, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPipelineCacheData(
	VkDevice device,
	VkPipelineCache pipelineCache,
	size_t* pDataSize,
	void* pData)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetPipelineCacheData(device, pipelineCache, pDataSize, pData);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetSwapchainImagesKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetSwapchainImagesKHR(
	VkDevice device,
	VkSwapchainKHR swapchain,
	uint32_t* pSwapchainImageCount,
	VkImage* pSwapchainImages)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetSwapchainImagesKHR(device, swapchain, pSwapchainImageCount, pSwapchainImages);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkGetVideoSessionMemoryRequirementsKHR, which lists no error: a lost device reports VK_SUCCESS.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetVideoSessionMemoryRequirementsKHR(
	VkDevice                                    device,
	VkVideoSessionKHR                           videoSession,
	uint32_t*                                   pMemoryRequirementsCount,
	VkVideoSessionMemoryRequirementsKHR*        pMemoryRequirements)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkGetVideoSessionMemoryRequirementsKHR(device, videoSession, pMemoryRequirementsCount, pMemoryRequirements);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_SUCCESS;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkImportFenceFdKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_INVALID_EXTERNAL_HANDLE: a lost device reports VK_ERROR_OUT_OF_HOST_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkImportFenceFdKHR(
	VkDevice                                    device,
	const VkImportFenceFdInfoKHR*               pImportFenceFdInfo)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkImportFenceFdKHR(device, pImportFenceFdInfo);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkInvalidateMappedMemoryRanges, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkInvalidateMappedMemoryRanges(
	VkDevice device,
	uint32_t memoryRangeCount,
	const VkMappedMemoryRange* pMemoryRanges)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkInvalidateMappedMemoryRanges(device, memoryRangeCount, pMemoryRanges);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkMapMemory, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_MEMORY_MAP_FAILED: a lost device reports VK_ERROR_MEMORY_MAP_FAILED.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkMapMemory(
	VkDevice device,
	VkDeviceMemory memory,
	VkDeviceSize offset,
	VkDeviceSize size,
	VkMemoryMapFlags flags,
	void** ppData)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkMapMemory(device, memory, offset, size, flags, ppData);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_MEMORY_MAP_FAILED;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkMergePipelineCaches, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkMergePipelineCaches(
	VkDevice device,
	VkPipelineCache dstCache,
	uint32_t srcCacheCount,
	const VkPipelineCache* pSrcCaches)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkMergePipelineCaches(device, dstCache, srcCacheCount, pSrcCaches);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkRegisterDeviceEventEXT, which lists VK_ERROR_OUT_OF_HOST_MEMORY: a lost device reports VK_ERROR_OUT_OF_HOST_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkRegisterDeviceEventEXT(
	VkDevice                                    device,
	const VkDeviceEventInfoEXT*                 pDeviceEventInfo,
	const VkAllocationCallbacks*                pAllocator,
	VkFence*                                    pFence)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkRegisterDeviceEventEXT(device, pDeviceEventInfo, pAllocator, pFence);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkRegisterDisplayEventEXT, which lists VK_ERROR_OUT_OF_HOST_MEMORY: a lost device reports VK_ERROR_OUT_OF_HOST_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkRegisterDisplayEventEXT(
	VkDevice                                    device,
	VkDisplayKHR                                display,
	const VkDisplayEventInfoEXT*                pDisplayEventInfo,
	const VkAllocationCallbacks*                pAllocator,
	VkFence*                                    pFence)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkRegisterDisplayEventEXT(device, display, pDisplayEventInfo, pAllocator, pFence);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkReleaseSwapchainImagesEXT, which lists VK_ERROR_SURFACE_LOST_KHR: a lost device reports VK_ERROR_SURFACE_LOST_KHR.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkReleaseSwapchainImagesEXT(
	VkDevice                                    device,
	const VkReleaseSwapchainImagesInfoEXT*      pReleaseInfo)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkReleaseSwapchainImagesEXT(device, pReleaseInfo);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_SURFACE_LOST_KHR;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkResetCommandBuffer, which lists VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkResetCommandBuffer(
	VkCommandBuffer commandBuffer,
	VkCommandBufferResetFlags flags)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkResetCommandBuffer(commandBuffer, flags);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkResetCommandPool, which lists VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkResetCommandPool(
	VkDevice device,
	VkCommandPool commandPool,
	VkCommandPoolResetFlags flags)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkResetCommandPool(device, commandPool, flags);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkResetDescriptorPool, which lists no error: a lost device reports VK_SUCCESS.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkResetDescriptorPool(
	VkDevice device,
	VkDescriptorPool descriptorPool,
	VkDescriptorPoolResetFlags flags)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkResetDescriptorPool(device, descriptorPool, flags);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_SUCCESS;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkResetEvent, which lists VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkResetEvent(
	VkDevice device,
	VkEvent event)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkResetEvent(device, event);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkResetFences, which lists VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkResetFences(
	VkDevice device,
	uint32_t fenceCount,
	const VkFence* pFences)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkResetFences(device, fenceCount, pFences);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkSetEvent, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkSetEvent(
	VkDevice device,
	VkEvent event)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkSetEvent(device, event);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkSignalSemaphore, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkSignalSemaphore(
	VkDevice                                    device,
	const VkSemaphoreSignalInfo*                pSignalInfo)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkSignalSemaphore(device, pSignalInfo);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

/*
 * vkUpdateVideoSessionParametersKHR, which lists VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR: a lost device reports VK_ERROR_OUT_OF_DEVICE_MEMORY.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkUpdateVideoSessionParametersKHR(
	VkDevice                                    device,
	VkVideoSessionParametersKHR                 videoSessionParameters,
	const VkVideoSessionParametersUpdateInfoKHR* pUpdateInfo)
{
	VkResult status;

	/* The library's command. */
	status = vulkan_lost_impl_vkUpdateVideoSessionParametersKHR(device, videoSessionParameters, pUpdateInfo);

	/* A lost device reports a result the command lists. */
	if (status == VK_ERROR_DEVICE_LOST)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* Any other result, as the library reported it. */
	return status;
}

