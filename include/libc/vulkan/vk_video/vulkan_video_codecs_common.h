/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * The zedBSD selection and formatting of this file are Zlib.
 */

/*
 * Vulkan API declarations made from the Khronos registry (video.xml, v1.4.309) by
 * userland/desktop/libvulkan/tools/maintain-registry.py.
 * Copyright 2021-2025 The Khronos Group Inc.
 *
 * The registry is offered under Apache-2.0 or MIT; zedBSD takes it under MIT.
 *
 * SPDX-License-Identifier: MIT
 *
 * See API-PROVENANCE.md and LICENSE-API.
 */

#ifndef VULKAN_VIDEO_CODECS_COMMON_H_
#define VULKAN_VIDEO_CODECS_COMMON_H_ 1

#ifdef __cplusplus
extern "C" {
#endif

#define vulkan_video_codecs_common 1

#define VK_MAKE_VIDEO_STD_VERSION(major, minor, patch) \
    ((((uint32_t)(major)) << 22) | (((uint32_t)(minor)) << 12) | ((uint32_t)(patch)))

#if !defined(VK_NO_STDINT_H)
    #include <stdint.h>
#endif


#ifdef __cplusplus
}
#endif

#endif
