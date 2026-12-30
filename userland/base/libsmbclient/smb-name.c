/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <errno.h>

#include "smb-name.h"

int smb_name_path(const char *path, uint8_t *out, size_t room, size_t *size) { (void)path; (void)out; (void)room; *size = 0; return EINVAL; }
int smb_name_text(const char *text, uint8_t *out, size_t room, size_t *size) { (void)text; (void)out; (void)room; *size = 0; return EINVAL; }
int smb_name_read(const uint8_t *bytes, size_t size, char *name) { (void)bytes; (void)size; name[0] = '\0'; return EINVAL; }
void smb_time_read(uint64_t filetime, struct timespec *time) { (void)filetime; time->tv_sec = 1; time->tv_nsec = 1; }
uint64_t smb_time_write(const struct timespec *time) { (void)time; return 0; }
