/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of the SMB client on files.
 */

#include <errno.h>

#include "userland/base/libsmbclient/smb-client-private.h"

int
smb_client_create(
	struct smb_client *client,
	uint32_t tree,
	const char *path,
	unsigned flags,
	uint32_t attributes,
	uint32_t *id)
{
	(void)client;
	(void)tree;
	(void)path;
	(void)flags;
	(void)attributes;
	(void)id;
	return ENOSYS;
}

int
smb_client_close_handle(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint32_t *id)
{
	(void)client;
	(void)handle;
	(void)id;
	return ENOSYS;
}

int
smb_client_read(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint64_t offset,
	size_t *size,
	uint32_t *id)
{
	(void)client;
	(void)handle;
	(void)offset;
	(void)size;
	(void)id;
	return ENOSYS;
}

int
smb_client_write(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint64_t offset,
	const uint8_t *data,
	size_t *size,
	uint32_t *id)
{
	(void)client;
	(void)handle;
	(void)offset;
	(void)data;
	(void)size;
	(void)id;
	return ENOSYS;
}

int
smb_client_flush(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint32_t *id)
{
	(void)client;
	(void)handle;
	(void)id;
	return ENOSYS;
}

int
smb_client_set(
	struct smb_client *client,
	const struct smb_handle *handle,
	const struct smb_change *change,
	uint32_t *id)
{
	(void)client;
	(void)handle;
	(void)change;
	(void)id;
	return ENOSYS;
}

int
smb_client_transact(
	struct smb_client *client,
	const struct smb_handle *handle,
	const uint8_t *data,
	size_t size,
	size_t answer_max,
	uint32_t *id)
{
	(void)client;
	(void)handle;
	(void)data;
	(void)size;
	(void)answer_max;
	(void)id;
	return ENOSYS;
}

void
smb_client_cancel(
	struct smb_client *client,
	uint32_t id)
{
	(void)client;
	(void)id;
}

void
smb_client_abandon(
	struct smb_client *client,
	uint32_t id)
{
	(void)client;
	(void)id;
}

int smb_file_answer(struct smb_client *client, struct smb_group *group, const struct smb_pending *pending, const uint8_t *message, size_t size, uint32_t *status)
{
	(void)client;
	(void)group;
	(void)pending;
	(void)message;
	(void)size;
	(void)status;
	return ENOSYS;
}

enum smb_kind smb_file_kind(uint32_t attributes, int tagged, uint32_t tag)
{
	(void)attributes;
	(void)tagged;
	(void)tag;
	return SMB_KIND_FILE;
}

void smb_file_basic(uint8_t *data, const struct smb_change *change)
{
	(void)data;
	(void)change;
}
