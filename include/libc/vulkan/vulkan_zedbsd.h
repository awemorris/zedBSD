/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * zedBSD's own additions to the Vulkan API of its libvulkan, outside the
 * Khronos declarations.
 *
 * VkImageLayoutZEDBSD names the layout an image shared with another
 * process is placed in: the kernel's tiling of the image (GPU_IMAGE_* of
 * <uapi/gpu.h>) and its parameter, as the image's kernel description
 * gives them.  It is chained after VkExternalMemoryImageCreateInfo in a
 * VkImageCreateInfo of VK_IMAGE_TILING_OPTIMAL, so that an image imported
 * from such a description reads its memory the way the exporter placed it.
 * Only a device that names its own layouts takes it (vkCreateImage refuses
 * it elsewhere with VK_ERROR_FORMAT_NOT_SUPPORTED).
 *
 * VK_ZEDBSD_display_edid (an instance extension that requires
 * VK_KHR_get_display_properties2) gives a display's EDID as its sink sent
 * it: VkDisplayEdidPropertiesZEDBSD chained to a VkDisplayProperties2KHR
 * of vkGetPhysicalDeviceDisplayProperties2KHR receives up to 512 bytes
 * (whole blocks of 128; edidSize 0 when the display has none or its
 * driver keeps none).  The bytes are the sink's: the caller checks them.
 * It is how the desktop tells one monitor from another.
 *
 * VK_ZEDBSD_native_compute (a device extension) runs a compute kernel that
 * is already the machine code of the device, as an OpenCL runtime compiles
 * it, without a SPIR-V translation in the driver.  A device names it only
 * when its driver takes native kernels.  The four commands:
 *
 *  - vkGetPhysicalDeviceNativeComputePropertiesZEDBSD: the instruction set
 *    and limits a program blob is made for (struct gpu_native_properties of
 *    <uapi/gpu-native.h>).
 *  - vkCreateNativePipelineZEDBSD: a compute VkPipeline of one program blob
 *    (struct gpu_native_program and its sections).  It is bound with
 *    vkCmdBindPipeline and destroyed with vkDestroyPipeline.  While it is
 *    bound, vkCmdDispatch, vkCmdDispatchBase and vkCmdDispatchIndirect are
 *    refused, and an ordinary pipeline takes no native dispatch.
 *  - vkGetBufferNativeAddressZEDBSD: the address the kernel's code uses for
 *    the first byte of a buffer bound to memory; it stays until the memory is
 *    freed.
 *  - vkCmdDispatchNativeZEDBSD: groupCount work-groups of localSize, with
 *    sharedBytes of local memory per group (0 for a program without local
 *    memory; else at least 1 and its fixed part) and exactly the program's
 *    push_bytes of arguments at pPush (a multiple of 4).  After
 *    vkCmdExecuteCommands no native pipeline is known to be bound: bind it
 *    again before the next native dispatch.
 *
 * Failures appear as follows:
 *
 *  - A dispatch that breaks a rule (no native pipeline bound, the limits, the
 *    size of the argument block, the local memory or the workgroup the
 *    program requires), and vkCmdDispatch, vkCmdDispatchBase or
 *    vkCmdDispatchIndirect with a native pipeline bound, records nothing,
 *    and vkEndCommandBuffer returns VK_ERROR_INITIALIZATION_FAILED
 *    (VK_ERROR_FEATURE_NOT_PRESENT for a native dispatch on a device that
 *    did not enable the extension).
 *  - vkCreateNativePipelineZEDBSD answers VK_ERROR_INITIALIZATION_FAILED for
 *    a malformed blob, VK_ERROR_FEATURE_NOT_PRESENT for one of another
 *    instruction set, argument layout or width or beyond the device's limits,
 *    and VK_ERROR_OUT_OF_HOST_MEMORY or VK_ERROR_OUT_OF_DEVICE_MEMORY when
 *    memory is short.
 *  - A dispatch the driver refuses when it is submitted loses the device,
 *    except for a shortage of memory, which the submission reports.
 *  - vkGetBufferNativeAddressZEDBSD of a buffer not bound to memory answers
 *    VK_ERROR_INITIALIZATION_FAILED and gives 0.
 *
 * The code is not inspected: the device's page tables alone keep other
 * processes' memory from it.  An address outside the session's memory is
 * undefined behaviour of the program, and a fault it raises may lose the
 * device.  Queues, command buffers, memory, barriers and fences are the
 * ordinary Vulkan ones.
 */

#ifndef VULKAN_ZEDBSD_H_
#define VULKAN_ZEDBSD_H_ 1

#include "vulkan_core.h"
#include <uapi/gpu-native.h>

#ifdef __cplusplus
extern "C" {
#endif

/* zedBSD alias for blob-fd export/import (preserves Vulkan 0x200 handle bit). */
#define VK_EXTERNAL_MEMORY_HANDLE_TYPE_BLOB_FD_BIT_ZEDBSD 0x00000200

#define VK_STRUCTURE_TYPE_IMAGE_LAYOUT_ZEDBSD ((VkStructureType)0x7a650001)

typedef struct VkImageLayoutZEDBSD {
    VkStructureType sType;
    const void *pNext;
    uint32_t tiling;
    uint32_t parameter;
} VkImageLayoutZEDBSD;

#define VK_ZEDBSD_display_edid 1
#define VK_ZEDBSD_DISPLAY_EDID_SPEC_VERSION 1
#define VK_ZEDBSD_DISPLAY_EDID_EXTENSION_NAME "VK_ZEDBSD_display_edid"
#define VK_STRUCTURE_TYPE_DISPLAY_EDID_PROPERTIES_ZEDBSD ((VkStructureType)0x7a650002)
#define VK_ZEDBSD_DISPLAY_EDID_MAX 512U

typedef struct VkDisplayEdidPropertiesZEDBSD {
    VkStructureType sType;
    void *pNext;
    uint32_t edidSize;
    uint8_t edid[VK_ZEDBSD_DISPLAY_EDID_MAX];
} VkDisplayEdidPropertiesZEDBSD;

#define VK_ZEDBSD_native_compute 1
#define VK_ZEDBSD_NATIVE_COMPUTE_SPEC_VERSION 1
#define VK_ZEDBSD_NATIVE_COMPUTE_EXTENSION_NAME "VK_ZEDBSD_native_compute"
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NATIVE_COMPUTE_PROPERTIES_ZEDBSD ((VkStructureType)0x7a650003)
#define VK_STRUCTURE_TYPE_NATIVE_DISPATCH_INFO_ZEDBSD ((VkStructureType)0x7a650004)

typedef struct VkPhysicalDeviceNativeComputePropertiesZEDBSD {
    VkStructureType sType;
    void *pNext;
    struct gpu_native_properties properties;
} VkPhysicalDeviceNativeComputePropertiesZEDBSD;

typedef struct VkNativeDispatchInfoZEDBSD {
    VkStructureType sType;
    const void *pNext;
    uint32_t localSize[3];
    uint32_t groupCount[3];
    uint32_t sharedBytes;
    uint32_t pushBytes;
    const void *pPush;
} VkNativeDispatchInfoZEDBSD;

typedef VkResult (VKAPI_PTR *PFN_vkGetPhysicalDeviceNativeComputePropertiesZEDBSD)(VkPhysicalDevice physicalDevice, VkPhysicalDeviceNativeComputePropertiesZEDBSD *pProperties);
typedef VkResult (VKAPI_PTR *PFN_vkCreateNativePipelineZEDBSD)(VkDevice device, size_t blobSize, const void *pBlob, const VkAllocationCallbacks *pAllocator, VkPipeline *pPipeline);
typedef VkResult (VKAPI_PTR *PFN_vkGetBufferNativeAddressZEDBSD)(VkDevice device, VkBuffer buffer, uint64_t *pAddress);
typedef void (VKAPI_PTR *PFN_vkCmdDispatchNativeZEDBSD)(VkCommandBuffer commandBuffer, const VkNativeDispatchInfoZEDBSD *pDispatch);

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceNativeComputePropertiesZEDBSD(VkPhysicalDevice physicalDevice, VkPhysicalDeviceNativeComputePropertiesZEDBSD *pProperties);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateNativePipelineZEDBSD(VkDevice device, size_t blobSize, const void *pBlob, const VkAllocationCallbacks *pAllocator, VkPipeline *pPipeline);
VKAPI_ATTR VkResult VKAPI_CALL vkGetBufferNativeAddressZEDBSD(VkDevice device, VkBuffer buffer, uint64_t *pAddress);
VKAPI_ATTR void VKAPI_CALL vkCmdDispatchNativeZEDBSD(VkCommandBuffer commandBuffer, const VkNativeDispatchInfoZEDBSD *pDispatch);

/*
 * External scanout overlay helpers (VK_ZEDBSD_display_overlay) allowing the
 * desktop compositor to route NV12/RGB32 client buffers directly to display
 * controller overlay planes alongside a primary VkSwapchainKHR.
 *
 * An output may take the overlay picture off by itself (a display power
 * cycle, the end of the display's window, a mode change, a reset), which
 * leaves the primary's hole showing nothing until a state shows the
 * overlay again.  This is not a refusal: the overlay is not out of date,
 * and a later state may show it again.  The next vkScheduleOverlayZEDBSD
 * or vkCommitOverlayZEDBSD on an output of the same display node reports
 * it once with VK_SUBOPTIMAL_KHR, having taken its state as usual (the
 * kernel tells the loss for the node, not for one output).  A compositor that
 * draws nothing meanwhile (a paused video) learns it from the device event
 * VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD of vkRegisterDeviceEventEXT
 * (VK_EXT_display_control), whose fence is signaled when an output of the
 * device took an overlay picture off by itself after the registration, and
 * composes again what the overlay showed.
 */
#define VK_ZEDBSD_display_overlay 1
#define VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD ((VkDeviceEventTypeEXT)0x7a650100)

/*
 * The overlay plane's abilities on the swapchain's output.  scaleFlags are
 * GPU_DISPLAY_OVERLAY_SCALE_*; belowPrimary says the output stacks the
 * overlay below the primary (VkOverlayPresentZEDBSD.belowPrimary), blending
 * the primary's premultiplied alpha over it.  Without it a present asking
 * for belowPrimary is refused (VK_ERROR_OUT_OF_DATE_KHR).
 */
typedef struct VkOverlayCapsZEDBSD {
    uint32_t supported;
    uint32_t formats;
    uint32_t maxSrcWidth;
    uint32_t maxSrcHeight;
    uint32_t maxDstWidth;
    uint32_t maxDstHeight;
    uint32_t scaleFlags;
    VkBool32 belowPrimary;
} VkOverlayCapsZEDBSD;

/*
 * One overlay state.  acquireFenceFd is -1, or a fence fd that becomes
 * readable when the buffer's writes are done; the call only looks at it
 * (VK_NOT_READY while it is not readable) and never closes it, so the
 * caller keeps it and asks again.  vkCommitOverlayZEDBSD also reports
 * VK_NOT_READY, changing nothing, while the output cannot take a state at
 * once: one scheduled earlier has not been presented, or the last one is
 * not on the screen yet.  The caller keeps the buffer and asks again.
 */
typedef struct VkOverlayPresentZEDBSD {
    uint64_t bufferHandle;
    VkBool32 shown;
    uint32_t srcX;
    uint32_t srcY;
    uint32_t srcWidth;
    uint32_t srcHeight;
    uint32_t dstX;
    uint32_t dstY;
    uint32_t dstWidth;
    uint32_t dstHeight;
    int acquireFenceFd;
    VkBool32 belowPrimary;
} VkOverlayPresentZEDBSD;

struct gpu_image_descriptor;

/*
 * Reports the overlay's capabilities.  A scheduled state the output refused
 * is reported here once, as VK_ERROR_OUT_OF_DATE_KHR, and VK_NOT_READY says
 * that a scheduled state has not been decided yet; both leave pCaps zeroed.
 */
VkResult vkQueryOverlayCapsZEDBSD(VkSwapchainKHR swapchain, VkOverlayCapsZEDBSD *pCaps);
VkResult vkImportOverlayBufferZEDBSD(VkDevice device, VkSwapchainKHR swapchain, int fd, const struct gpu_image_descriptor *pDescriptor, uint64_t *pHandle);
void vkDestroyOverlayBufferZEDBSD(VkSwapchainKHR swapchain, uint64_t handle);
VkResult vkScheduleOverlayZEDBSD(VkSwapchainKHR swapchain, const VkOverlayPresentZEDBSD *pPresent);
VkResult vkCommitOverlayZEDBSD(VkSwapchainKHR swapchain, const VkOverlayPresentZEDBSD *pPresent);
VkBool32 vkOverlayBufferInUseZEDBSD(VkSwapchainKHR swapchain, uint64_t handle);

/*
 * The description the kernel recorded at a memory's last BLOB_FD export
 * (vkGetMemoryFdKHR with VK_EXTERNAL_MEMORY_HANDLE_TYPE_BLOB_FD_BIT_ZEDBSD):
 * the picture's layout as the renderer named it, its stride, offsets and
 * colour bits.  A program that hands the capability on (a decoder's picture
 * to a compositor) hands this description with it, as the importer's
 * display checks it against the kernel's.  VK_ERROR_FEATURE_NOT_PRESENT
 * before such an export.
 */
VkResult vkGetMemoryImageDescriptorZEDBSD(VkDevice device, VkDeviceMemory memory, struct gpu_image_descriptor *pDescriptor);

#ifdef __cplusplus
}
#endif

#endif
