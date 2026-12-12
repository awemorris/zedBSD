/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Vulkan object table.
 *
 * libvulkan numbers the objects it creates, and the executor remembers
 * which of its objects each number names.  The table indexes the objects
 * by session, kind and identity (every process numbers its objects from
 * the same start); the objects themselves belong to the parts that created
 * them, which free them.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_OBJECT_H
#define DRIVERS_GPU_XE_VK_VK_OBJECT_H

#include "vk-internal.h"

int drv_xe_vk_object_table_create(struct xe_object_table **out);
void drv_xe_vk_object_table_destroy(struct xe_object_table *table);
int drv_xe_vk_object_insert(struct xe_vk_session *session, enum xe_vk_object_kind kind, i915_vk_handle handle, void *object);
void *drv_xe_vk_object_lookup(struct xe_vk_session *session, enum xe_vk_object_kind kind, i915_vk_handle handle);
void drv_xe_vk_object_remove(struct xe_vk_session *session, enum xe_vk_object_kind kind, i915_vk_handle handle);
void *drv_xe_vk_object_take(struct xe_vk_session *session, enum xe_vk_object_kind kind, int (*match)(void *object, void *argument), void *argument);
void drv_xe_vk_object_each(struct xe_vk_session *session, enum xe_vk_object_kind kind, void (*visit)(void *object, void *argument), void *argument);
void drv_xe_vk_object_forget(struct xe_vk_session *session);

#endif
