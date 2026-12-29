/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the two halves of the OneDrive adapter share: the adapter state, the
 * call wrapper and item parser of the reading half (onedrive.c), and the
 * writing callbacks (onedrive-write.c) that the vtable names.
 */

#ifndef CLOUDSYNC_ONEDRIVE_INTERNAL_H
#define CLOUDSYNC_ONEDRIVE_INTERNAL_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/cloudsync/remote.h"

struct mj_value;
struct ol_call;
struct onedrive_dl_entry;

#define CL_ONEDRIVE_SELECT	"$select=id,name,size,eTag,cTag,parentReference,folder,file,package,remoteItem,root,deleted,fileSystemInfo,webUrl,malware"

/*
 * Runtime state for one OneDrive remote service adapter instance.
 */
struct cl_onedrive {
	char *base;
	int64_t (*now_mono)(void);
	pthread_mutex_t lock;
	int lock_ready;
	char root_id[1025];
	struct onedrive_dl_entry *dl_cache;
	size_t dl_count;
	size_t dl_cap;
};

void cl_onedrive_call(struct cl_line *line, struct ol_call *call, int item_scoped, struct ol_outcome *outcome);
int cl_onedrive_parse_item(struct cl_onedrive *od, struct mj_value *obj, char id_out[1025], struct cl_item *item_out, char **dl_url_out, int *is_root_out, int *is_deleted_out, int *invalid_out);
int cl_onedrive_encode_component(const char *src, char *dst, size_t room, int allow_bang);
int cl_onedrive_format_url(const struct cl_onedrive *od, const char *suffix, char *out, size_t room);
int cl_onedrive_valid_https_url(const char *text, size_t max_len);

void cl_onedrive_make(void *remote, struct cl_line *line, const struct cl_edit *edit, struct cl_send *send, char id[1025], struct cl_item *item, struct ol_outcome *outcome);
void cl_onedrive_content(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, struct cl_send *send, struct cl_item *item, struct ol_outcome *outcome);
void cl_onedrive_change(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, const struct cl_edit *edit, struct cl_item *item, struct ol_outcome *outcome);
void cl_onedrive_bin(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, struct ol_outcome *outcome);

#endif
