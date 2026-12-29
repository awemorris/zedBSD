/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure validation helpers for daemon-supplied userfs messages and parameters.
 *
 * Every function operates only on kernel-copied input without taking locks,
 * allocating memory or reading kernel state.
 */

#ifndef KERN_FS_USERFS_CHECK_H
#define KERN_FS_USERFS_CHECK_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/types.h>
#include <uapi/userfs.h>

int userfs_check_name(const char *name, size_t length);
int userfs_check_attr(const struct userfs_attr *attr, uint64_t expected_node);
mode_t userfs_attr_mode(const struct userfs_attr *attr);
int userfs_check_error(uint32_t error);
int userfs_check_reply(const struct userfs_reply *reply, size_t given, uint32_t kind);
int userfs_check_entry(const void *record, size_t available, uint64_t position, const struct userfs_entry **entry, const char **name);
int userfs_check_buffer(const struct userfs_buffer *buffer, int is_receive);
int userfs_check_fill(uint64_t offset, uint64_t length, uint64_t size, uint64_t *end);
int userfs_check_present(uint64_t offset, uint64_t length, uint64_t size, uint64_t *end);
int userfs_check_mount(const struct userfs_mount *mount);
int userfs_check_space(const struct userfs_space *space);

#endif
