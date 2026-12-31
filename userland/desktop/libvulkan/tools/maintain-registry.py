#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
"""Generate zedBSD's Vulkan API headers from the Khronos XML registries.

The Khronos registries (vk.xml and video.xml) are distributed under
Apache-2.0 OR MIT.  zedBSD selects MIT and generates its public API headers
solely from the verified XML registry files.

Usage (from the repository root):
    /usr/bin/python3 -I userland/desktop/libvulkan/tools/maintain-registry.py \
        --registry-269 <vk-1.3.269.xml> \
        --registry-309 <vk-1.4.309.xml> \
        --video-309 <video-1.4.309.xml> \
        --registry-317 <vk-1.4.317.xml> \
        --video-317 <video-1.4.317.xml> \
        --output <directory>
"""

import argparse
import hashlib
import os
import re
import sys
import xml.etree.ElementTree as ET


EXPECTED_SHA256 = {
    "registry_269": "a6ddf1e499b7f72b9a5a8fc67cf8bbf20f8fbefe408f2d6942182cb98065a430",
    "registry_309": "1adbeb17c00be04771aac41bbb33850ff83c3503b42dcb2a25a96b4fd79c7e07",
    "video_309": "2b3958236872b5f29e257302653678b2c93d71e855bd89ccbc16b0a86acfc04c",
    "registry_317": "2981b59a274eaa85adcb7deeeea52dae6af73c1f913e01e52f9ca62bf20bfc81",
    "video_317": "6c2e54f08665e38101caeca53d95032657bb0f722c85693d8c406c14388114b4",
}

# ============================================================================
# Selection tables (declarative list of what each generated header contains)
# ============================================================================

# 1. vulkan_core.h (from vk.xml v1.3.269)
CORE_EXTENSIONS = [
    "VK_KHR_surface",
    "VK_KHR_swapchain",
    "VK_KHR_display",
    "VK_KHR_display_swapchain",
    "VK_KHR_incremental_present",
]

CORE_EXCLUDED_TYPES = {
    "VkDeviceGroupPresentModeFlagBitsKHR",
    "VkDeviceGroupPresentModeFlagsKHR",
    "VkImageSwapchainCreateInfoKHR",
    "VkBindImageMemorySwapchainInfoKHR",
    "VkAcquireNextImageInfoKHR",
    "VkDeviceGroupPresentCapabilitiesKHR",
    "VkDeviceGroupPresentInfoKHR",
    "VkDeviceGroupSwapchainCreateInfoKHR",
}

CORE_EXCLUDED_COMMANDS = {
    "vkGetDeviceGroupPresentCapabilitiesKHR",
    "vkGetDeviceGroupSurfacePresentModesKHR",
    "vkGetPhysicalDevicePresentRectanglesKHR",
    "vkAcquireNextImage2KHR",
}

CORE_PREAMBLE_TYPES = {
    "vk_platform",
    "VK_DEFINE_HANDLE",
    "VK_USE_64_BIT_PTR_DEFINES",
    "VK_DEFINE_NON_DISPATCHABLE_HANDLE",
    "VK_NULL_HANDLE",
    "VK_API_VERSION",
    "VK_API_VERSION_1_0",
    "VK_HEADER_VERSION",
    "VK_HEADER_VERSION_COMPLETE",
    "VK_MAKE_VERSION",
    "VK_VERSION_MAJOR",
    "VK_VERSION_MINOR",
    "VK_VERSION_PATCH",
    "VK_MAKE_API_VERSION",
    "VK_API_VERSION_VARIANT",
    "VK_API_VERSION_MAJOR",
    "VK_API_VERSION_MINOR",
    "VK_API_VERSION_PATCH",
}

# 2. vulkan_external.h (from vk.xml v1.3.269)
EXTERNAL_CONSTANTS = [
    "VK_LUID_SIZE",
]

EXTERNAL_CORE11_TYPES = [
    "VkExternalMemoryHandleTypeFlagBits",
    "VkExternalMemoryHandleTypeFlags",
    "VkExternalMemoryFeatureFlagBits",
    "VkExternalMemoryFeatureFlags",
    "VkExternalFenceHandleTypeFlagBits",
    "VkExternalFenceHandleTypeFlags",
    "VkExternalFenceFeatureFlagBits",
    "VkExternalFenceFeatureFlags",
    "VkFenceImportFlagBits",
    "VkFenceImportFlags",
    "VkMemoryDedicatedRequirements",
    "VkMemoryDedicatedAllocateInfo",
    "VkBufferMemoryRequirementsInfo2",
    "VkImageMemoryRequirementsInfo2",
    "VkImageSparseMemoryRequirementsInfo2",
    "VkMemoryRequirements2",
    "VkSparseImageMemoryRequirements2",
    "VkPhysicalDeviceFeatures2",
    "VkPhysicalDeviceProperties2",
    "VkFormatProperties2",
    "VkImageFormatProperties2",
    "VkPhysicalDeviceImageFormatInfo2",
    "VkQueueFamilyProperties2",
    "VkPhysicalDeviceMemoryProperties2",
    "VkSparseImageFormatProperties2",
    "VkPhysicalDeviceSparseImageFormatInfo2",
    "VkExternalMemoryProperties",
    "VkPhysicalDeviceExternalImageFormatInfo",
    "VkExternalImageFormatProperties",
    "VkPhysicalDeviceExternalBufferInfo",
    "VkExternalBufferProperties",
    "VkPhysicalDeviceIDProperties",
    "VkExternalMemoryImageCreateInfo",
    "VkExternalMemoryBufferCreateInfo",
    "VkExportMemoryAllocateInfo",
    "VkPhysicalDeviceExternalFenceInfo",
    "VkExternalFenceProperties",
    "VkExportFenceCreateInfo",
]

EXTERNAL_EXTENSIONS = [
    "VK_KHR_get_physical_device_properties2",
    "VK_KHR_external_memory_capabilities",
    "VK_KHR_external_memory",
    "VK_KHR_external_memory_fd",
    "VK_KHR_external_fence_capabilities",
    "VK_KHR_external_fence",
    "VK_KHR_external_fence_fd",
    "VK_KHR_get_surface_capabilities2",
    "VK_KHR_dedicated_allocation",
    "VK_KHR_get_memory_requirements2",
    "VK_EXT_surface_maintenance1",
    "VK_EXT_swapchain_maintenance1",
]

# 3. vulkan_wayland.h (from vk.xml v1.3.269)
WAYLAND_EXTENSIONS = [
    "VK_KHR_wayland_surface",
]

# 4 & 5. vulkan_core11.h, vulkan_core12.h (from vk.xml v1.4.309)
# Selected directly from feature VK_VERSION_1_1 / VK_VERSION_1_2 minus prior headers.

# 6. vulkan_video.h (from vk.xml v1.4.309)
VIDEO_SYNC2_CORE13_TYPES = [
    "VkFlags64",
    "VkPipelineStageFlags2",
    "VkPipelineStageFlagBits2",
    "VkAccessFlags2",
    "VkAccessFlagBits2",
    "VkSubmitFlagBits",
    "VkSubmitFlags",
    "VkMemoryBarrier2",
    "VkBufferMemoryBarrier2",
    "VkImageMemoryBarrier2",
    "VkDependencyInfo",
    "VkSemaphoreSubmitInfo",
    "VkCommandBufferSubmitInfo",
    "VkSubmitInfo2",
    "VkPhysicalDeviceSynchronization2Features",
]

VIDEO_EXTENSIONS = [
    "VK_KHR_video_queue",
    "VK_KHR_video_decode_queue",
    "VK_KHR_video_encode_h264",
    "VK_KHR_video_decode_h264",
    "VK_KHR_video_decode_h265",
    "VK_KHR_video_encode_queue",
    "VK_KHR_synchronization2",
]

# Taken from vk.xml v1.4.317, which the older registry does not yet have.
VIDEO_317_EXTENSIONS = [
    "VK_KHR_video_decode_vp9",
]

VIDEO_EXTENSION_INCLUDES = {
    "VK_KHR_video_encode_h264": [
        '#include "vk_video/vulkan_video_codec_h264std.h"',
        '#include "vk_video/vulkan_video_codec_h264std_encode.h"',
    ],
    "VK_KHR_video_decode_h264": [
        '#include "vk_video/vulkan_video_codec_h264std_decode.h"',
    ],
    "VK_KHR_video_decode_h265": [
        '#include "vk_video/vulkan_video_codec_h265std_decode.h"',
    ],
    "VK_KHR_video_decode_vp9": [
        '#include "vk_video/vulkan_video_codec_vp9std_decode.h"',
    ],
}

# 7. vulkan_display_control.h (from vk.xml v1.4.309)
DISPLAY_CONTROL_EXTENSIONS = [
    "VK_EXT_display_surface_counter",
    "VK_EXT_display_control",
    "VK_KHR_get_display_properties2",
]

# 8. vk_video/*.h (from video.xml v1.4.309): (relpath, extension_name, guard_macro)
VIDEO_STD_HEADERS = [
    ("vk_video/vulkan_video_codecs_common.h", "vulkan_video_codecs_common", "VULKAN_VIDEO_CODECS_COMMON_H_"),
    ("vk_video/vulkan_video_codec_h264std.h", "vulkan_video_codec_h264std", "VULKAN_VIDEO_CODEC_H264STD_H_"),
    ("vk_video/vulkan_video_codec_h264std_decode.h", "vulkan_video_codec_h264std_decode", "VULKAN_VIDEO_CODEC_H264STD_DECODE_H_"),
    ("vk_video/vulkan_video_codec_h264std_encode.h", "vulkan_video_codec_h264std_encode", "VULKAN_VIDEO_CODEC_H264STD_ENCODE_H_"),
    ("vk_video/vulkan_video_codec_h265std.h", "vulkan_video_codec_h265std", "VULKAN_VIDEO_CODEC_H265STD_H_"),
    ("vk_video/vulkan_video_codec_h265std_decode.h", "vulkan_video_codec_h265std_decode", "VULKAN_VIDEO_CODEC_H265STD_DECODE_H_"),
]

# 9. vk_video/*.h of the VP9 decode headers (from video.xml v1.4.317).
VIDEO_STD_HEADERS_317 = [
    ("vk_video/vulkan_video_codec_vp9std.h", "vulkan_video_codec_vp9std", "VULKAN_VIDEO_CODEC_VP9STD_H_"),
    ("vk_video/vulkan_video_codec_vp9std_decode.h", "vulkan_video_codec_vp9std_decode", "VULKAN_VIDEO_CODEC_VP9STD_DECODE_H_"),
]

# Callback function pointer typedefs emitted across multiple lines.
MULTILINE_FUNCPOINTERS = {
    "PFN_vkAllocationFunction",
    "PFN_vkFreeFunction",
    "PFN_vkInternalAllocationNotification",
    "PFN_vkInternalFreeNotification",
    "PFN_vkReallocationFunction",
}

CORE_PREAMBLE = """#define VK_VERSION_1_0 1
#define VK_HEADER_VERSION 269
#define VK_HEADER_VERSION_COMPLETE VK_MAKE_API_VERSION(0, 1, 0, VK_HEADER_VERSION)
#define VK_MAKE_VERSION(major, minor, patch) (((uint32_t)(major) << 22U) | ((uint32_t)(minor) << 12U) | (uint32_t)(patch))
#define VK_MAKE_API_VERSION(variant, major, minor, patch) (((uint32_t)(variant) << 29U) | VK_MAKE_VERSION(major, minor, patch))
#define VK_API_VERSION_1_0 VK_MAKE_VERSION(1, 0, 0)
#define VK_VERSION_MAJOR(version) ((uint32_t)(version) >> 22U)
#define VK_VERSION_MINOR(version) (((uint32_t)(version) >> 12U) & 0x3ffU)
#define VK_VERSION_PATCH(version) ((uint32_t)(version) & 0xfffU)
#define VK_API_VERSION_VARIANT(version) ((uint32_t)(version) >> 29U)
#define VK_API_VERSION_MAJOR(version) (((uint32_t)(version) >> 22U) & 0x7fU)
#define VK_API_VERSION_MINOR(version) VK_VERSION_MINOR(version)
#define VK_API_VERSION_PATCH(version) VK_VERSION_PATCH(version)

#ifndef VK_USE_64_BIT_PTR_DEFINES
#if defined(__LP64__) || defined(_WIN64) || defined(__aarch64__) || defined(__powerpc64__) || (defined(__riscv) && __riscv_xlen == 64)
#define VK_USE_64_BIT_PTR_DEFINES 1
#else
#define VK_USE_64_BIT_PTR_DEFINES 0
#endif
#endif

#define VK_DEFINE_HANDLE(object) typedef struct object##_T *object;
#ifndef VK_DEFINE_NON_DISPATCHABLE_HANDLE
#if VK_USE_64_BIT_PTR_DEFINES
#define VK_DEFINE_NON_DISPATCHABLE_HANDLE(object) typedef struct object##_T *object;
#else
#define VK_DEFINE_NON_DISPATCHABLE_HANDLE(object) typedef uint64_t object;
#endif
#endif

#ifndef VK_NULL_HANDLE
#if !VK_USE_64_BIT_PTR_DEFINES
#define VK_NULL_HANDLE 0ULL
#elif defined(__cplusplus) && __cplusplus >= 201103L
#define VK_NULL_HANDLE nullptr
#elif defined(__cplusplus)
#define VK_NULL_HANDLE 0
#else
#define VK_NULL_HANDLE ((void *)0)
#endif
#endif"""

# zedBSD compatibility macros supplying video-encode enumerants absent from
# the 1.3.269 core enumerations when beta extensions are not enabled.
VIDEO_ENCODE_COMPAT_ENUMS = """/* Video encode enumerants from Vulkan 1.4.309 absent from the 1.3.269 core header. */
#ifndef VK_KHR_video_encode_queue_ENUMS
#define VK_KHR_video_encode_queue_ENUMS 1
#define VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR ((VkResult)(-1000299000))
#define VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR ((VkQueryType)1000299000)
#define VK_FORMAT_FEATURE_VIDEO_ENCODE_INPUT_BIT_KHR ((VkFormatFeatureFlagBits)0x08000000)
#define VK_FORMAT_FEATURE_VIDEO_ENCODE_DPB_BIT_KHR ((VkFormatFeatureFlagBits)0x10000000)
#define VK_IMAGE_USAGE_VIDEO_ENCODE_DST_BIT_KHR ((VkImageUsageFlagBits)0x00002000)
#define VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR ((VkImageUsageFlagBits)0x00004000)
#define VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR ((VkImageUsageFlagBits)0x00008000)
#define VK_QUEUE_VIDEO_ENCODE_BIT_KHR ((VkQueueFlagBits)0x00000040)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR ((VkStructureType)1000299000)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR ((VkStructureType)1000299001)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_LAYER_INFO_KHR ((VkStructureType)1000299002)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR ((VkStructureType)1000299003)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_USAGE_INFO_KHR ((VkStructureType)1000299004)
#define VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR ((VkStructureType)1000299005)
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR ((VkStructureType)1000299006)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES_KHR ((VkStructureType)1000299007)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR ((VkStructureType)1000299008)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR ((VkStructureType)1000299009)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_FEEDBACK_INFO_KHR ((VkStructureType)1000299010)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_CAPABILITIES_KHR ((VkStructureType)1000038000)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR ((VkStructureType)1000038001)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR ((VkStructureType)1000038002)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PICTURE_INFO_KHR ((VkStructureType)1000038003)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_DPB_SLOT_INFO_KHR ((VkStructureType)1000038004)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_NALU_SLICE_INFO_KHR ((VkStructureType)1000038005)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_GOP_REMAINING_FRAME_INFO_KHR ((VkStructureType)1000038006)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR ((VkStructureType)1000038007)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_INFO_KHR ((VkStructureType)1000038008)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_LAYER_INFO_KHR ((VkStructureType)1000038009)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_CREATE_INFO_KHR ((VkStructureType)1000038010)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_QUALITY_LEVEL_PROPERTIES_KHR ((VkStructureType)1000038011)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_GET_INFO_KHR ((VkStructureType)1000038012)
#define VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_FEEDBACK_INFO_KHR ((VkStructureType)1000038013)
#endif"""

# The VP9 decode enumerants of vk.xml v1.4.317, which the older enumerations
# that are generated above do not have.
VIDEO_VP9_COMPAT_ENUMS = """/* VP9 decode enumerants from Vulkan 1.4.317 absent from the older enumerations above. */
#ifndef VK_KHR_video_decode_vp9_ENUMS
#define VK_KHR_video_decode_vp9_ENUMS 1
#define VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR ((VkVideoCodecOperationFlagBitsKHR)0x00000008)
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_DECODE_VP9_FEATURES_KHR ((VkStructureType)1000514000)
#define VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR ((VkStructureType)1000514001)
#define VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PICTURE_INFO_KHR ((VkStructureType)1000514002)
#define VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR ((VkStructureType)1000514003)
#endif"""


def file_sha256(path):
    """Return the lowercase hex SHA-256 digest of a file."""
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def verify_inputs(paths):
    """Verify SHA-256 digests of all required registry inputs before writing."""
    for key, expected in EXPECTED_SHA256.items():
        path = paths[key]
        if not os.path.isfile(path):
            print("maintain-registry: missing input file: %s" % path, file=sys.stderr)
            return False
        actual = file_sha256(path)
        if actual != expected:
            print(
                "maintain-registry: sha256 mismatch for %s: got %s, want %s"
                % (path, actual, expected),
                file=sys.stderr,
            )
            return False
    return True


def make_banner(registry_label, copyright_years):
    """Return the standard zedBSD/MIT file header banner."""
    return (
        "/*\n"
        " * zedBSD\n"
        " * Copyright (C) 2026 Awe Morris\n"
        " *\n"
        " * The zedBSD selection and formatting of this file are Zlib.\n"
        " */\n"
        "\n"
        "/*\n"
        " * Vulkan API declarations made from the Khronos registry (%s) by\n"
        " * userland/desktop/libvulkan/tools/maintain-registry.py.\n"
        " * Copyright %s The Khronos Group Inc.\n"
        " *\n"
        " * The registry is offered under Apache-2.0 or MIT; zedBSD takes it under MIT.\n"
        " *\n"
        " * SPDX-License-Identifier: MIT\n"
        " *\n"
        " * See API-PROVENANCE.md and LICENSE-API.\n"
        " */\n"
    ) % (registry_label, copyright_years)


def api_matches(elem):
    """Return True if the XML element applies to the Vulkan API."""
    api = elem.get("api")
    if not api:
        return True
    return "vulkan" in api.split(",")


def ext_supported(ext):
    """Return True if an XML extension is supported for Vulkan."""
    sup = ext.get("supported")
    if not sup:
        return False
    return "vulkan" in sup.split(",")


def text_without_comments(elem):
    """Collect an element's text and children's text, skipping <comment>."""
    parts = []
    if elem.text:
        parts.append(elem.text)
    for child in elem:
        if child.tag != "comment":
            parts.append(text_without_comments(child))
        if child.tail:
            parts.append(child.tail)
    return "".join(parts)


def compact_ws(text):
    """Collapse whitespace runs into single spaces and strip ends."""
    return re.sub(r"\s+", " ", text).strip()


def format_decl_from_xml(elem, ptr_style="type", pad_col=0):
    """Format a <member> or <param> XML element cleanly.

    ptr_style='type': 'const void* pNext'
    ptr_style='name': 'const void *pNext'
    pad_col>0: pad type portion to pad_col columns (minimum 1 space).
    """
    prefix_parts = []
    if elem.text:
        prefix_parts.append(elem.text)
    name_text = ""
    suffix_parts = []
    seen_name = False
    for child in elem:
        if child.tag == "comment":
            if child.tail:
                (suffix_parts if seen_name else prefix_parts).append(child.tail)
            continue
        if child.tag == "name":
            seen_name = True
            name_text = (child.text or "").strip()
            if child.tail:
                suffix_parts.append(child.tail)
            continue
        txt = text_without_comments(child)
        if not seen_name:
            prefix_parts.append(txt)
            if child.tail:
                prefix_parts.append(child.tail)
        else:
            suffix_parts.append(txt)
            if child.tail:
                suffix_parts.append(child.tail)

    type_str = compact_ws("".join(prefix_parts))
    type_str = re.sub(r"\s+\*", "*", type_str)
    type_str = re.sub(r"\*\s*const", "* const", type_str)
    type_str = re.sub(r"\*\s+\*", "**", type_str)

    suffix_str = compact_ws("".join(suffix_parts))
    if suffix_str.startswith(":"):
        suffix_str = " : " + suffix_str[1:].strip()
    elif suffix_str:
        suffix_str = re.sub(r"\s*\[\s*", "[", suffix_str)
        suffix_str = re.sub(r"\s*\]\s*", "]", suffix_str)

    if ptr_style == "name" and type_str.endswith("*") and "*" not in type_str[:-1]:
        base_type = type_str[:-1].rstrip()
        return "%s *%s%s" % (base_type, name_text, suffix_str)

    if pad_col > 0:
        spaces = max(1, pad_col - len(type_str))
        return "%s%s%s%s" % (type_str, " " * spaces, name_text, suffix_str)

    return "%s %s%s" % (type_str, name_text, suffix_str)


def max_enum_name(enum_name, vendor_tags):
    """Compute the synthetic *_MAX_ENUM enumerator name for an enum."""
    suffix = ""
    base = enum_name
    for tag in sorted(vendor_tags, key=len, reverse=True):
        if base.endswith(tag):
            suffix = "_" + tag
            base = base[:-len(tag)]
            break
    s = re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", base)
    s = re.sub(r"([A-Z]+)([A-Z][a-z])", r"\1_\2", s)
    return s.upper() + "_MAX_ENUM" + suffix


def format_constant_value(type_str, val_str):
    """Format an API Constant value with appropriate C literal suffix."""
    val = val_str.strip()
    if type_str == "uint32_t" and re.match(r"^[0-9]+$", val):
        return val + "U"
    if type_str == "uint64_t" and re.match(r"^[0-9]+$", val):
        return val + "ULL"
    return val


class VkRegistry:
    """Parsed view of a Khronos vk.xml or video.xml registry for Vulkan."""

    def __init__(self, xml_path):
        self.root = ET.parse(xml_path).getroot()
        self.tags = [t.get("name") for t in self.root.findall("./tags/tag") if t.get("name")]

        self.types = {}
        self.type_order = []
        self.api_constants = {}
        self.enums = {}
        self.enum_meta = {}
        self.commands = {}
        self.command_aliases = {}
        self.features = {}
        self.extensions = {}

        self._parse_types()
        self._parse_enums()
        self._parse_commands()
        self._parse_features_and_extensions()

    def _parse_types(self):
        types_el = self.root.find("types")
        if types_el is None:
            return
        for el in types_el.findall("type"):
            if not api_matches(el):
                continue
            name = el.get("name") or el.findtext("name")
            if not name:
                continue
            if name not in self.types:
                self.type_order.append(name)
            self.types[name] = el

    def _parse_enums(self):
        for el in self.root.findall("enums"):
            ename = el.get("name")
            if ename == "API Constants":
                for c in el.findall("enum"):
                    if not api_matches(c):
                        continue
                    cname = c.get("name")
                    self.api_constants[cname] = {
                        "type": c.get("type"),
                        "value": c.get("value"),
                        "alias": c.get("alias"),
                    }
                continue

            etype = el.get("type")
            bitwidth = int(el.get("bitwidth") or "32")
            self.enum_meta[ename] = {"type": etype, "bitwidth": bitwidth}
            entries = self.enums.setdefault(ename, [])
            seen = {item["name"]: item for item in entries}
            for c in el.findall("enum"):
                if not api_matches(c):
                    continue
                item = self._make_enum_entry(c, bitwidth, ext_number=None)
                if item["name"] not in seen:
                    entries.append(item)
                    seen[item["name"]] = item

    def _make_enum_entry(self, el, bitwidth, ext_number):
        name = el.get("name")
        beta = el.get("protect") == "VK_ENABLE_BETA_EXTENSIONS"
        alias = el.get("alias")
        if alias is not None:
            return {"name": name, "alias": alias, "value": None, "beta": beta}
        bitpos = el.get("bitpos")
        if bitpos is not None:
            val_int = 1 << int(bitpos)
            val_str = "0x%08X" % val_int
            if bitwidth == 64:
                val_str += "ULL"
            return {"name": name, "alias": None, "value": val_str, "beta": beta}
        offset = el.get("offset")
        if offset is not None:
            num = int(el.get("extnumber") or ext_number)
            val_int = 1000000000 + (num - 1) * 1000 + int(offset)
            if el.get("dir") == "-":
                val_int = -val_int
            val_str = str(val_int)
            if bitwidth == 64:
                val_str += "ULL"
            return {"name": name, "alias": None, "value": val_str, "beta": beta}
        val = el.get("value")
        if val is not None:
            val_str = val.strip()
            if bitwidth == 64 and not val_str.endswith("ULL"):
                val_str += "ULL"
            return {"name": name, "alias": None, "value": val_str, "beta": beta}
        raise ValueError("unhandled enum entry: %r" % (el.attrib,))

    def _add_extended_enum(self, el, ext_number):
        target = el.get("extends")
        if not target:
            return
        meta = self.enum_meta.get(target, {"type": "enum", "bitwidth": 32})
        entries = self.enums.setdefault(target, [])
        item = self._make_enum_entry(el, meta["bitwidth"], ext_number=ext_number)
        for existing in entries:
            if existing["name"] == item["name"]:
                if not item["beta"]:
                    existing["beta"] = False
                return
        entries.append(item)

    def _parse_commands(self):
        cmds_el = self.root.find("commands")
        if cmds_el is None:
            return
        for el in cmds_el.findall("command"):
            if not api_matches(el):
                continue
            alias = el.get("alias")
            if alias is not None:
                self.command_aliases[el.get("name")] = alias
                continue
            proto = el.find("proto")
            if proto is None:
                continue
            cname = proto.findtext("name")
            self.commands[cname] = el

    def _parse_features_and_extensions(self):
        for feat in self.root.findall("feature"):
            if not api_matches(feat):
                continue
            fname = feat.get("name")
            self.features[fname] = feat
            for req in feat.findall("require"):
                if not api_matches(req):
                    continue
                for e in req.findall("enum"):
                    if not api_matches(e):
                        continue
                    if e.get("extends"):
                        self._add_extended_enum(e, ext_number=None)

        exts_el = self.root.find("extensions")
        if exts_el is None:
            return
        for ext in exts_el.findall("extension"):
            if not ext_supported(ext):
                continue
            ename = ext.get("name")
            enum_num = ext.get("number")
            self.extensions[ename] = ext
            for req in ext.findall("require"):
                if not api_matches(req):
                    continue
                for e in req.findall("enum"):
                    if not api_matches(e):
                        continue
                    if e.get("extends"):
                        self._add_extended_enum(e, ext_number=enum_num)

    def resolve_command(self, name):
        """Return the XML <command> element for name, following aliases."""
        cur = name
        while cur in self.command_aliases:
            cur = self.command_aliases[cur]
        return self.commands[cur]

    def type_deps(self, name):
        """Return direct XML type dependencies required before declaring name."""
        el = self.types.get(name)
        if el is None:
            return []
        deps = []
        alias = el.get("alias")
        if alias:
            deps.append(alias)
            return deps
        cat = el.get("category")
        if cat == "bitmask":
            req = el.get("requires") or el.get("bitvalues")
            if req:
                deps.append(req)
            base_t = el.findtext("type")
            if base_t:
                deps.append(base_t)
        elif cat == "enum":
            meta = self.enum_meta.get(name)
            if meta and meta["bitwidth"] == 64:
                deps.append("VkFlags64")
        elif cat == "handle":
            parent = el.get("parent")
            if parent:
                for p in parent.split(","):
                    if p != name:
                        deps.append(p)
        elif cat in ("struct", "union"):
            for m in el.findall("member"):
                if not api_matches(m):
                    continue
                for t in m.findall("type"):
                    tname = (t.text or "").strip()
                    if tname and tname != name:
                        deps.append(tname)
        elif cat == "funcpointer":
            for t in el.findall("type"):
                tname = (t.text or "").strip()
                if tname and tname != name:
                    deps.append(tname)
        elif cat == "basetype":
            for t in el.findall("type"):
                tname = (t.text or "").strip()
                if tname and tname != name:
                    deps.append(tname)
        elif cat == "define":
            req = el.get("requires")
            if req:
                deps.append(req)
        return deps

    def order_types(self, requested, already_emitted, excluded=None, preserve_input_order=False):
        """Topologically order requested types (plus transitive deps), deterministically."""
        excluded = excluded or set()
        if preserve_input_order:
            seen = set()
            ordered_req = []
            for n in requested:
                if n not in seen:
                    seen.add(n)
                    ordered_req.append(n)
        else:
            doc_rank = {n: i for i, n in enumerate(self.type_order)}
            ordered_req = sorted(set(requested), key=lambda n: doc_rank.get(n, 10**9))

        result = []
        visiting = set()
        emitted = set(already_emitted)

        def visit(tname):
            if tname in emitted or tname in excluded or tname not in self.types:
                return
            if tname in visiting:
                return
            visiting.add(tname)
            for dep in self.type_deps(tname):
                visit(dep)
            visiting.remove(tname)
            emitted.add(tname)
            result.append(tname)

        for tname in ordered_req:
            visit(tname)
        return result

    def emit_api_constant(self, cname):
        """Emit a #define for an API Constant."""
        info = self.api_constants[cname]
        if info["alias"]:
            return "#define %s %s" % (cname, info["alias"])
        return "#define %s %s" % (cname, format_constant_value(info["type"], info["value"]))

    def emit_enum(self, ename):
        """Emit a 32-bit typedef enum or 64-bit static const flag set."""
        meta = self.enum_meta.get(ename, {"type": "enum", "bitwidth": 32})
        entries = self.enums.get(ename, [])

        if meta["bitwidth"] == 64:
            # Resolve alias values to numeric ULL literals (valid in C static const).
            resolved = {}
            for item in entries:
                if item["value"] is not None:
                    resolved[item["name"]] = item["value"]
            changed = True
            while changed:
                changed = False
                for item in entries:
                    if item["name"] not in resolved and item["alias"] in resolved:
                        resolved[item["name"]] = resolved[item["alias"]]
                        changed = True
            lines = ["typedef VkFlags64 %s;" % ename]
            for item in entries:
                val = resolved[item["name"]]
                if item["beta"]:
                    lines.append("#ifdef VK_ENABLE_BETA_EXTENSIONS")
                lines.append("static const %s %s = %s;" % (ename, item["name"], val))
                if item["beta"]:
                    lines.append("#endif")
            return "\n".join(lines)

        # Emit non-alias enumerators first, then alias enumerators in dependency
        # order so every alias target is already declared in C.
        base_entries = [item for item in entries if item["alias"] is None]
        alias_entries = [item for item in entries if item["alias"] is not None]
        ordered_entries = list(base_entries)
        declared = {item["name"] for item in base_entries}
        pending = list(alias_entries)
        while pending:
            progressed = []
            still_pending = []
            for item in pending:
                if item["alias"] in declared:
                    ordered_entries.append(item)
                    declared.add(item["name"])
                    progressed.append(item)
                else:
                    still_pending.append(item)
            if not progressed:
                ordered_entries.extend(still_pending)
                break
            pending = still_pending

        lines = ["typedef enum %s {" % ename]
        for item in ordered_entries:
            val = item["alias"] if item["alias"] is not None else item["value"]
            if item["beta"]:
                lines.append("#ifdef VK_ENABLE_BETA_EXTENSIONS")
            lines.append("\t%s = %s," % (item["name"], val))
            if item["beta"]:
                lines.append("#endif")
        lines.append("\t%s = 0x7FFFFFFF" % max_enum_name(ename, self.tags))
        lines.append("} %s;" % ename)
        return "\n".join(lines)

    def emit_type(self, name, ptr_style="type", allow_define=False):
        """Emit the C declaration for a registry <type>."""
        el = self.types[name]
        alias = el.get("alias")
        if alias:
            return "typedef %s %s;" % (alias, name)

        cat = el.get("category")
        if cat == "basetype":
            return compact_ws(text_without_comments(el))

        if cat == "handle":
            macro = el.findtext("type")
            return "%s(%s)" % (macro, name)

        if cat == "bitmask":
            base_t = el.findtext("type")
            return "typedef %s %s;" % (base_t, name)

        if cat == "enum":
            return self.emit_enum(name)

        if cat in ("struct", "union"):
            lines = ["typedef %s %s {" % (cat, name)]
            for m in el.findall("member"):
                if not api_matches(m):
                    continue
                lines.append("\t%s;" % format_decl_from_xml(m, ptr_style=ptr_style))
            lines.append("} %s;" % name)
            return "\n".join(lines)

        if cat == "funcpointer":
            raw = text_without_comments(el)
            if name in MULTILINE_FUNCPOINTERS:
                raw_lines = [l.strip() for l in raw.strip().splitlines() if l.strip()]
                out = [compact_ws(raw_lines[0])]
                for pl in raw_lines[1:]:
                    p = compact_ws(pl)
                    p = re.sub(r"\s+\*", "*", p)
                    out.append("\t" + p)
                return "\n".join(out)
            one = compact_ws(raw)
            one = re.sub(r"\s+\*", "*", one)
            return one

        if cat == "define":
            if not allow_define:
                return None
            # Strip trailing '//' comments that may appear in registry define text.
            raw = text_without_comments(el).strip()
            clean_lines = [re.sub(r"//[^\n]*", "", l).rstrip() for l in raw.splitlines()]
            return "\n".join(clean_lines)

        if cat is None or cat == "include":
            return None

        raise ValueError("unsupported type category %r for %s" % (cat, name))

    def emit_command_pfn(self, name, ptr_style="type"):
        """Emit single-line PFN typedef for a Vulkan command."""
        el = self.resolve_command(name)
        proto = el.find("proto")
        ret_parts = []
        if proto.text:
            ret_parts.append(proto.text)
        for ch in proto:
            if ch.tag == "name":
                break
            if ch.tag != "comment":
                ret_parts.append(text_without_comments(ch))
            if ch.tail:
                ret_parts.append(ch.tail)
        ret_type = compact_ws("".join(ret_parts))
        ret_type = re.sub(r"\s+\*", "*", ret_type)

        params = [format_decl_from_xml(p, ptr_style=ptr_style) for p in el.findall("param") if api_matches(p)]
        param_str = ", ".join(params) if params else "void"
        return "typedef %s (VKAPI_PTR *PFN_%s)(%s);" % (ret_type, name, param_str)

    def emit_command_proto(self, name, ptr_style="type", pad_col=0, one_line=False):
        """Emit VKAPI_ATTR ... VKAPI_CALL vkX(...); prototype."""
        el = self.resolve_command(name)
        proto = el.find("proto")
        ret_parts = []
        if proto.text:
            ret_parts.append(proto.text)
        for ch in proto:
            if ch.tag == "name":
                break
            if ch.tag != "comment":
                ret_parts.append(text_without_comments(ch))
            if ch.tail:
                ret_parts.append(ch.tail)
        ret_type = compact_ws("".join(ret_parts))
        ret_type = re.sub(r"\s+\*", "*", ret_type)

        params = [format_decl_from_xml(p, ptr_style=ptr_style, pad_col=pad_col) for p in el.findall("param") if api_matches(p)]
        if one_line:
            param_str = ", ".join(params) if params else "void"
            return "VKAPI_ATTR %s VKAPI_CALL %s(%s);" % (ret_type, name, param_str)
        if not params:
            return "VKAPI_ATTR %s VKAPI_CALL %s(void);" % (ret_type, name)
        lines = ["VKAPI_ATTR %s VKAPI_CALL %s(" % (ret_type, name)]
        for idx, p in enumerate(params):
            term = ");" if idx == len(params) - 1 else ","
            lines.append("\t%s%s" % (p, term))
        return "\n".join(lines)


def collect_extension_items(reg, ext_name, excluded_types=None, excluded_cmds=None):
    """Collect extension macros, types, commands, and includes from an XML extension."""
    excluded_types = excluded_types or set()
    excluded_cmds = excluded_cmds or set()
    ext = reg.extensions[ext_name]
    macros = []
    types = []
    cmds = []
    includes = []
    seen_macros = set()
    seen_types = set()
    seen_cmds = set()

    for req in ext.findall("require"):
        if not api_matches(req):
            continue
        for child in req:
            if not api_matches(child):
                continue
            if child.tag == "enum":
                if child.get("extends"):
                    continue
                ename = child.get("name")
                if ename in seen_macros:
                    continue
                seen_macros.add(ename)
                if child.get("value") is not None:
                    macros.append("#define %s %s" % (ename, child.get("value")))
                elif child.get("alias") is not None:
                    macros.append("#define %s %s" % (ename, child.get("alias")))
                elif ename in reg.api_constants:
                    macros.append(reg.emit_api_constant(ename))
            elif child.tag == "type":
                tname = child.get("name")
                if tname in excluded_types or tname in seen_types:
                    continue
                tel = reg.types.get(tname)
                if tel is not None and tel.get("category") == "include":
                    inc = text_without_comments(tel).strip()
                    if not inc and tname:
                        inc = '#include "%s"' % tname
                    if inc:
                        includes.append(inc)
                    continue
                seen_types.add(tname)
                types.append(tname)
            elif child.tag == "command":
                cname = child.get("name")
                if cname in excluded_cmds or cname in seen_cmds:
                    continue
                seen_cmds.add(cname)
                cmds.append(cname)
    return macros, types, cmds, includes


def emit_extension_block(reg, ext_name, emitted, emitted_consts=None, excluded_types=None, excluded_cmds=None,
                         ptr_style="type", pad_col=0, one_line_proto=False, extra_includes=None):
    """Emit a complete extension declaration block."""
    macros, etypes, ecmds, _ = collect_extension_items(
        reg, ext_name, excluded_types=excluded_types, excluded_cmds=excluded_cmds
    )
    out = ["#define %s 1" % ext_name]
    if extra_includes:
        for inc in extra_includes:
            out.append(inc)
    for m in macros:
        mname = m.split()[1]
        if emitted_consts is not None:
            if mname in emitted_consts:
                continue
            emitted_consts.add(mname)
        out.append(m)

    ordered = reg.order_types(etypes, emitted, excluded=excluded_types)
    for t in ordered:
        code = reg.emit_type(t, ptr_style=ptr_style)
        if code:
            out.append(code)
            out.append("")
    emitted.update(ordered)

    if ecmds:
        for cname in ecmds:
            out.append(reg.emit_command_pfn(cname, ptr_style=ptr_style))
        out.append("")
        out.append("#ifndef VK_NO_PROTOTYPES")
        for cname in ecmds:
            out.append(reg.emit_command_proto(cname, ptr_style=ptr_style, pad_col=pad_col, one_line=one_line_proto))
            if not one_line_proto:
                out.append("")
        out.append("#endif")
    out.append("")
    return "\n".join(out)


def generate_vulkan_core(reg269):
    """Generate include/libc/vulkan/vulkan_core.h from vk.xml v1.3.269."""
    out = [make_banner("vk.xml, v1.3.269", "2015-2023")]
    out.append(
        "#ifndef KERN_VULKAN_CORE_H\n"
        "#define KERN_VULKAN_CORE_H\n"
        "\n"
        '#include "vk_platform.h"\n'
        "\n"
        "#ifdef __cplusplus\n"
        'extern "C" {\n'
        "#endif\n"
    )
    out.append(CORE_PREAMBLE + "\n")

    feat10 = reg269.features["VK_VERSION_1_0"]
    core_types = []
    core_consts = []
    core_cmds = []
    seen_consts = set()
    seen_cmds = set()
    for req in feat10.findall("require"):
        if not api_matches(req):
            continue
        for child in req:
            if not api_matches(child):
                continue
            if child.tag == "type":
                tname = child.get("name")
                if tname not in CORE_PREAMBLE_TYPES:
                    core_types.append(tname)
            elif child.tag == "enum":
                if not child.get("extends"):
                    ename = child.get("name")
                    if ename not in seen_consts and ename in reg269.api_constants:
                        seen_consts.add(ename)
                        core_consts.append(ename)
            elif child.tag == "command":
                cname = child.get("name")
                if cname not in seen_cmds:
                    seen_cmds.add(cname)
                    core_cmds.append(cname)

    emitted = set(CORE_PREAMBLE_TYPES)
    all_core_ordered = reg269.order_types(core_types, emitted)

    basetypes = [t for t in all_core_ordered if reg269.types[t].get("category") == "basetype"]
    handles = [t for t in all_core_ordered if reg269.types[t].get("category") == "handle"]
    rest_types = [t for t in all_core_ordered if t not in set(basetypes) and t not in set(handles)]

    for t in basetypes:
        out.append(reg269.emit_type(t))
    for t in handles:
        out.append(reg269.emit_type(t))
    for c in core_consts:
        out.append(reg269.emit_api_constant(c))
    out.append("")

    for t in rest_types:
        code = reg269.emit_type(t)
        if code:
            out.append(code)
            out.append("")

    emitted.update(all_core_ordered)

    for cname in core_cmds:
        out.append(reg269.emit_command_pfn(cname))
    out.append("")
    out.append("#ifndef VK_NO_PROTOTYPES")
    for cname in core_cmds:
        out.append(reg269.emit_command_proto(cname))
        out.append("")
    out.append("#endif")
    out.append("")

    for ext_name in CORE_EXTENSIONS:
        out.append(emit_extension_block(
            reg269,
            ext_name,
            emitted,
            excluded_types=CORE_EXCLUDED_TYPES,
            excluded_cmds=CORE_EXCLUDED_COMMANDS,
        ))

    out.append('#include "vulkan_external.h"\n')
    out.append("#ifdef __cplusplus\n}\n#endif\n\n#endif\n")
    return "\n".join(out), emitted, set(core_consts)


def generate_vulkan_external(reg269, prior_types, prior_consts):
    """Generate include/libc/vulkan/vulkan_external.h from vk.xml v1.3.269."""
    emitted = set(prior_types)
    emitted_consts = set(prior_consts)
    out = [make_banner("vk.xml, v1.3.269", "2015-2023")]
    out.append(
        "#ifndef VULKAN_EXTERNAL_H_\n"
        "#define VULKAN_EXTERNAL_H_ 1\n"
        "\n"
        '#include "vulkan_core.h"\n'
        "\n"
        "#ifdef __cplusplus\n"
        'extern "C" {\n'
        "#endif\n"
    )

    for cname in EXTERNAL_CONSTANTS:
        out.append(reg269.emit_api_constant(cname))
        emitted_consts.add(cname)
    out.append("")

    ordered = reg269.order_types(EXTERNAL_CORE11_TYPES, emitted, preserve_input_order=True)
    for t in ordered:
        code = reg269.emit_type(t)
        if code:
            out.append(code)
            out.append("")
    emitted.update(ordered)

    for ext_name in EXTERNAL_EXTENSIONS:
        out.append(emit_extension_block(reg269, ext_name, emitted, emitted_consts=emitted_consts, pad_col=44))

    out.append("#ifdef __cplusplus\n}\n#endif\n\n#endif\n")
    return "\n".join(out), emitted, emitted_consts


def generate_vulkan_wayland(reg269, prior_types):
    """Generate include/libc/vulkan/vulkan_wayland.h from vk.xml v1.3.269."""
    emitted = set(prior_types)
    out = [make_banner("vk.xml, v1.3.269", "2015-2023")]
    out.append(
        "#ifndef KERN_VULKAN_WAYLAND_H\n"
        "#define KERN_VULKAN_WAYLAND_H\n"
        "\n"
        '#include "vulkan_core.h"\n'
        "\n"
        "#ifdef __cplusplus\n"
        'extern "C" {\n'
        "#endif\n"
        "\n"
        "struct wl_display;\n"
        "struct wl_surface;\n"
    )

    for ext_name in WAYLAND_EXTENSIONS:
        out.append(emit_extension_block(
            reg269,
            ext_name,
            emitted,
            ptr_style="name",
            one_line_proto=True,
        ))

    out.append("#ifdef __cplusplus\n}\n#endif\n\n#endif\n")
    return "\n".join(out), emitted


def generate_vulkan_core_version(reg309, feature_name, guard_name, include_header, prior_types, prior_consts):
    """Generate vulkan_core11.h or vulkan_core12.h from vk.xml v1.4.309."""
    emitted = set(prior_types)
    emitted_consts = set(prior_consts)
    feat = reg309.features[feature_name]

    version_macro = "VK_API_" + feature_name[3:]  # VK_VERSION_1_1 -> VK_API_VERSION_1_1

    feat_types = []
    feat_consts = []
    feat_cmds = []
    seen_consts = set()
    seen_cmds = set()
    for req in feat.findall("require"):
        if not api_matches(req):
            continue
        for child in req:
            if not api_matches(child):
                continue
            if child.tag == "type":
                tname = child.get("name")
                if tname not in emitted:
                    feat_types.append(tname)
            elif child.tag == "enum":
                if not child.get("extends"):
                    ename = child.get("name")
                    if ename not in seen_consts and ename not in emitted_consts and ename in reg309.api_constants:
                        seen_consts.add(ename)
                        feat_consts.append(ename)
            elif child.tag == "command":
                cname = child.get("name")
                if cname not in seen_cmds:
                    seen_cmds.add(cname)
                    feat_cmds.append(cname)

    out = [make_banner("vk.xml, v1.4.309", "2015-2025")]
    out.append(
        "#ifndef %s\n"
        "#define %s 1\n"
        "\n"
        '#include "%s"\n'
        "\n"
        "#ifdef __cplusplus\n"
        'extern "C" {\n'
        "#endif\n"
        "\n"
        "#define %s 1\n"
        % (guard_name, guard_name, include_header, feature_name)
    )
    out.append(reg309.emit_type(version_macro, allow_define=True))
    emitted.add(version_macro)
    out.append("")

    ordered = reg309.order_types(feat_types, emitted)
    handles = [t for t in ordered if reg309.types[t].get("category") == "handle"]
    rest = [t for t in ordered if t not in set(handles)]

    for t in handles:
        out.append(reg309.emit_type(t))
    for cname in feat_consts:
        out.append(reg309.emit_api_constant(cname))
        emitted_consts.add(cname)
    out.append("")

    for t in rest:
        code = reg309.emit_type(t)
        if code:
            out.append(code)
            out.append("")
    emitted.update(ordered)

    for cname in feat_cmds:
        out.append(reg309.emit_command_pfn(cname))
    out.append("")
    out.append("#ifndef VK_NO_PROTOTYPES")
    for cname in feat_cmds:
        out.append(reg309.emit_command_proto(cname, pad_col=44))
        out.append("")
    out.append("#endif")
    out.append("")

    out.append("#ifdef __cplusplus\n}\n#endif\n\n#endif\n")
    return "\n".join(out), emitted, emitted_consts


def generate_vulkan_video(reg309, reg317, prior_types):
    """Generate include/libc/vulkan/vulkan_video.h from vk.xml v1.4.309 and v1.4.317."""
    emitted = set(prior_types)
    # Mark external std video types (defined by vk_video/*.h) as already present.
    for registry in (reg309, reg317):
        for tname, tel in registry.types.items():
            if tname.startswith("StdVideo") and tel.get("requires", "").startswith("vk_video/"):
                emitted.add(tname)

    out = [make_banner("vk.xml, v1.4.309 and v1.4.317", "2015-2025")]
    out.append(
        "#ifndef VULKAN_VIDEO_H_\n"
        "#define VULKAN_VIDEO_H_ 1\n"
        "\n"
        '#include "vulkan_core.h"\n'
        '#include "vk_video/vulkan_video_codec_h264std_decode.h"\n'
        '#include "vk_video/vulkan_video_codec_h264std_encode.h"\n'
        "\n"
        "#ifdef __cplusplus\n"
        'extern "C" {\n'
        "#endif\n"
    )

    ordered = reg309.order_types(VIDEO_SYNC2_CORE13_TYPES, emitted, preserve_input_order=True)
    for t in ordered:
        code = reg309.emit_type(t)
        if code:
            out.append(code)
            out.append("")
    emitted.update(ordered)

    for ext_name in VIDEO_EXTENSIONS:
        out.append(emit_extension_block(
            reg309,
            ext_name,
            emitted,
            pad_col=44,
            extra_includes=VIDEO_EXTENSION_INCLUDES.get(ext_name),
        ))

    for ext_name in VIDEO_317_EXTENSIONS:
        out.append(emit_extension_block(
            reg317,
            ext_name,
            emitted,
            pad_col=44,
            extra_includes=VIDEO_EXTENSION_INCLUDES.get(ext_name),
        ))

    out.append(VIDEO_ENCODE_COMPAT_ENUMS + "\n")
    out.append(VIDEO_VP9_COMPAT_ENUMS + "\n")
    out.append("#ifdef __cplusplus\n}\n#endif\n\n#endif\n")
    return "\n".join(out), emitted


def generate_vulkan_display_control(reg309, prior_types):
    """Generate include/libc/vulkan/vulkan_display_control.h from vk.xml v1.4.309."""
    emitted = set(prior_types)
    out = [make_banner("vk.xml, v1.4.309", "2015-2025")]
    out.append(
        "#ifndef VULKAN_DISPLAY_CONTROL_H_\n"
        "#define VULKAN_DISPLAY_CONTROL_H_ 1\n"
        "\n"
        '#include "vulkan_core.h"\n'
        "\n"
        "#ifdef __cplusplus\n"
        'extern "C" {\n'
        "#endif\n"
    )

    for ext_name in DISPLAY_CONTROL_EXTENSIONS:
        out.append(emit_extension_block(reg309, ext_name, emitted, pad_col=44))

    out.append("#ifdef __cplusplus\n}\n#endif\n\n#endif\n")
    return "\n".join(out), emitted


def generate_video_std_header(vreg, ext_name, guard_name, header_emitted, registry_label):
    """Generate one vk_video/*.h standard header from the named video.xml."""
    ext = vreg.extensions[ext_name]
    out = [make_banner(registry_label, "2021-2025")]
    out.append(
        "#ifndef %s\n"
        "#define %s 1\n"
        "\n"
        "#ifdef __cplusplus\n"
        'extern "C" {\n'
        "#endif\n"
        "\n"
        "#define %s 1\n"
        % (guard_name, guard_name, ext_name)
    )

    emitted = set()
    own_emitted = set()
    for req in ext.findall("require"):
        if not api_matches(req):
            continue
        for child in req:
            if not api_matches(child):
                continue
            if child.tag == "type":
                tname = child.get("name")
                tel = vreg.types.get(tname)
                if tel is None:
                    continue
                cat = tel.get("category")
                if cat == "include":
                    out.append(text_without_comments(tel).strip())
                    out.append("")
                    # Record types already provided by the included std header.
                    if tname.startswith("vk_video/") and tname.endswith(".h"):
                        inc_ext = tname[len("vk_video/"):-2]
                        emitted.update(header_emitted.get(inc_ext, ()))
                elif cat == "define":
                    out.append(vreg.emit_type(tname, allow_define=True))
                    out.append("")
                else:
                    ordered = vreg.order_types([tname], emitted)
                    for t in ordered:
                        code = vreg.emit_type(t)
                        if code:
                            out.append(code)
                            out.append("")
                    emitted.update(ordered)
                    own_emitted.update(ordered)
            elif child.tag == "enum":
                ename = child.get("name")
                val = child.get("value")
                if val is not None:
                    out.append("#define %s %s" % (ename, val))
        out.append("")

    out.append("#ifdef __cplusplus\n}\n#endif\n\n#endif\n")
    header_emitted[ext_name] = emitted | own_emitted
    return "\n".join(out)


def write_text(path, content):
    """Write UTF-8 text creating parent directories as needed."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(content)


def main():
    parser = argparse.ArgumentParser(description="Generate zedBSD Vulkan headers from Khronos XML registries.")
    parser.add_argument("--registry-269", required=True, help="Path to Vulkan-Headers v1.3.269 vk.xml")
    parser.add_argument("--registry-309", required=True, help="Path to Vulkan-Headers v1.4.309 vk.xml")
    parser.add_argument("--video-309", required=True, help="Path to Vulkan-Headers v1.4.309 video.xml")
    parser.add_argument("--registry-317", required=True, help="Path to Vulkan-Headers v1.4.317 vk.xml")
    parser.add_argument("--video-317", required=True, help="Path to Vulkan-Headers v1.4.317 video.xml")
    parser.add_argument("--output", required=True, help="Output directory (e.g. include/libc/vulkan)")
    args = parser.parse_args()

    inputs = {
        "registry_269": args.registry_269,
        "registry_309": args.registry_309,
        "video_309": args.video_309,
        "registry_317": args.registry_317,
        "video_317": args.video_317,
    }
    if not verify_inputs(inputs):
        return 1

    reg269 = VkRegistry(args.registry_269)
    reg309 = VkRegistry(args.registry_309)
    vreg309 = VkRegistry(args.video_309)
    reg317 = VkRegistry(args.registry_317)
    vreg317 = VkRegistry(args.video_317)

    outputs = {}

    core_text, core_types, core_consts = generate_vulkan_core(reg269)
    outputs["vulkan_core.h"] = core_text

    ext_text, ext_types, ext_consts = generate_vulkan_external(reg269, core_types, core_consts)
    outputs["vulkan_external.h"] = ext_text

    wayland_text, _ = generate_vulkan_wayland(reg269, ext_types)
    outputs["vulkan_wayland.h"] = wayland_text

    core11_text, core11_types, core11_consts = generate_vulkan_core_version(
        reg309, "VK_VERSION_1_1", "VULKAN_CORE11_H_", "vulkan_core.h", ext_types, ext_consts
    )
    outputs["vulkan_core11.h"] = core11_text

    core12_text, _, _ = generate_vulkan_core_version(
        reg309, "VK_VERSION_1_2", "VULKAN_CORE12_H_", "vulkan_core11.h", core11_types, core11_consts
    )
    outputs["vulkan_core12.h"] = core12_text

    video_text, _ = generate_vulkan_video(reg309, reg317, ext_types)
    outputs["vulkan_video.h"] = video_text

    disp_text, _ = generate_vulkan_display_control(reg309, ext_types)
    outputs["vulkan_display_control.h"] = disp_text

    video_std_emitted = {}
    for relpath, ext_name, guard_name in VIDEO_STD_HEADERS:
        outputs[relpath] = generate_video_std_header(vreg309, ext_name, guard_name, video_std_emitted,
                                                     "video.xml, v1.4.309")
    # The VP9 headers include the common header above, so they share the record.
    for relpath, ext_name, guard_name in VIDEO_STD_HEADERS_317:
        outputs[relpath] = generate_video_std_header(vreg317, ext_name, guard_name, video_std_emitted,
                                                     "video.xml, v1.4.317")

    for relpath, text in outputs.items():
        write_text(os.path.join(args.output, relpath), text)

    return 0


if __name__ == "__main__":
    sys.exit(main())
