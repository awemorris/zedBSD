/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* The calls between the parts of the VideoCore cached memory host test. */

#ifndef TESTS_VIDEOCORE_CACHED_MEMORY_PARTS_H
#define TESTS_VIDEOCORE_CACHED_MEMORY_PARTS_H

#include <stdint.h>

struct bcm2711_render_device;
struct bcm2711_render_resource;
struct bcm2711_render_session;
struct bcm2711_vulkan_object;
struct bcm2711_vulkan_session;
struct gpu_image_descriptor;
struct i915_wire_reader;
struct i915_wire_writer;

void *cached_hevc_video_create(uint64_t picture_bytes);
const struct bcm2711_vulkan_object *cached_hevc_video_memory(const void *video, uint32_t index);
void cached_hevc_video_force(void *video, uint32_t index, struct bcm2711_vulkan_object *memory);
int cached_hevc_session_bind(struct bcm2711_vulkan_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
int cached_hevc_picture_address(const void *video, uint32_t index, uint64_t *physical, uint32_t *native);
int cached_render_export(struct bcm2711_render_device *controller, struct bcm2711_render_session *owner, struct bcm2711_render_resource *resource, const struct gpu_image_descriptor *image, void **result);

#endif
