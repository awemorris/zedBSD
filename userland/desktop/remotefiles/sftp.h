/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SFTP backend of Remote Files (backend.h).
 */

#ifndef REMOTEFILES_SFTP_H
#define REMOTEFILES_SFTP_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/sftp-connect.h"

extern const struct rf_backend rf_sftp_backend;

/* sftp-write.c: the functions of the table that change the server. */
int rf_sftp_open_changing(struct rf_sftp_place *place, struct rf_call *call, const char *path, unsigned flags, unsigned mode, struct rf_info *info, struct rf_file **file);
int rf_sftp_write(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, const void *bytes, size_t size);
int rf_sftp_resize(void *server, struct rf_call *call, struct rf_file *file, uint64_t size);
int rf_sftp_flush(void *server, struct rf_call *call, struct rf_file *file);
int rf_sftp_set(void *server, struct rf_call *call, const char *path, unsigned which, const struct rf_info *info);
int rf_sftp_look_file(void *server, struct rf_call *call, struct rf_file *file, struct rf_info *info);
int rf_sftp_set_file(void *server, struct rf_call *call, struct rf_file *file, unsigned which, const struct rf_info *info);
int rf_sftp_make_folder(void *server, struct rf_call *call, const char *path, unsigned mode);
int rf_sftp_remove_file(void *server, struct rf_call *call, const char *path);
int rf_sftp_remove_folder(void *server, struct rf_call *call, const char *path);
int rf_sftp_rename(void *server, struct rf_call *call, const char *from, const char *to, unsigned flags);

#endif
