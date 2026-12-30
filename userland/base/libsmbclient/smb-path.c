/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of the SMB client that name a path, and the listing of a
 * folder.
 */

#include <errno.h>

#include "userland/base/libsmbclient/smb-client-private.h"

/*
 * Looks at what a path names.
 */
int
smb_client_look(
	struct smb_client *client,
	uint32_t tree,
	const char *path,
	uint32_t *id)
{
	(void)client;
	(void)tree;
	(void)path;
	(void)id;

	/* Not written yet. */
	return ENOSYS;
}

/*
 * Changes the facts of what a path names.
 */
int
smb_client_set_path(
	struct smb_client *client,
	uint32_t tree,
	const char *path,
	const struct smb_change *change,
	uint32_t *id)
{
	(void)client;
	(void)tree;
	(void)path;
	(void)change;
	(void)id;

	/* Not written yet. */
	return ENOSYS;
}

/*
 * Removes a file or an empty folder.
 */
int
smb_client_remove(
	struct smb_client *client,
	uint32_t tree,
	const char *path,
	int folder,
	uint32_t *id)
{
	(void)client;
	(void)tree;
	(void)path;
	(void)folder;
	(void)id;

	/* Not written yet. */
	return ENOSYS;
}

/*
 * Renames a path within a share.
 */
int
smb_client_rename(
	struct smb_client *client,
	uint32_t tree,
	const char *from,
	const char *to,
	int replace,
	uint32_t *id)
{
	(void)client;
	(void)tree;
	(void)from;
	(void)to;
	(void)replace;
	(void)id;

	/* Not written yet. */
	return ENOSYS;
}

/*
 * Asks how much room a share has.
 */
int
smb_client_space(
	struct smb_client *client,
	uint32_t tree,
	uint32_t *id)
{
	(void)client;
	(void)tree;
	(void)id;

	/* Not written yet. */
	return ENOSYS;
}

/*
 * Opens a folder and reads its first entries.
 */
int
smb_client_list(
	struct smb_client *client,
	uint32_t tree,
	const char *path,
	uint32_t *id)
{
	(void)client;
	(void)tree;
	(void)path;
	(void)id;

	/* Not written yet. */
	return ENOSYS;
}

/*
 * Reads the next entries of a folder.
 */
int
smb_client_list_next(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint32_t *id)
{
	(void)client;
	(void)handle;
	(void)id;

	/* Not written yet. */
	return ENOSYS;
}

/*
 * Takes one entry of a listing.
 */
int
smb_list_entry(
	const uint8_t *data,
	size_t size,
	size_t *offset,
	char *name,
	struct smb_info *info,
	size_t *skipped)
{
	(void)data;
	(void)size;
	(void)offset;
	(void)name;
	(void)info;
	(void)skipped;

	/* Not written yet. */
	return ENOSYS;
}

/*
 * Takes one answer of a request on paths into its reply.
 */
int
smb_path_answer(
	struct smb_client *client,
	struct smb_group *group,
	const struct smb_pending *pending,
	const uint8_t *message,
	size_t size,
	uint32_t *status)
{
	(void)client;
	(void)group;
	(void)pending;
	(void)message;
	(void)size;
	(void)status;

	/* Not written yet. */
	return ENOSYS;
}
