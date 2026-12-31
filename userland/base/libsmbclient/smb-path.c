/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of the SMB client that name a path, and the listing of a
 * folder (MS-SMB2 3.2.4.1.4, 3.2.5.14 to 3.2.5.19).
 *
 * A request on a path is one compound: a CREATE that opens the name itself (a
 * link is not followed), what is asked of it, and a CLOSE, the later messages
 * on the handle of the CREATE before them.  A handle the CLOSE did not close
 * is closed by the engine.  A listing is a CREATE of the folder with its
 * first entries; the handle is the caller's, who reads the rest with it and
 * closes it.
 *
 * The answers of CREATE, CLOSE and SET_INFO are judged by those of the
 * requests on files; this file reads QUERY_INFO, QUERY_DIRECTORY and the
 * entries of a listing, whose fields a bad server chooses.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "userland/base/libsmbclient/smb-client-private.h"
#include "userland/base/libsmbclient/smb-name.h"

/* What a CREATE asks for each request: the rights, and SYNCHRONIZE with them. */
#define ACCESS_LOOK		0x00100080U		/* read attributes */
#define ACCESS_SET		0x00100100U		/* write attributes */
#define ACCESS_WRITE_DATA	0x00000002U		/* added when the size changes */
#define ACCESS_DELETE		0x00110080U		/* delete, read attributes */
#define ACCESS_LIST		0x00100081U		/* list the folder, read attributes */

/* The fixed values of a CREATE: open what is there, of a kind, and a link itself. */
#define DISPOSITION_OPEN	1U
#define OPTION_FOLDER		0x00000001U
#define OPTION_FILE		0x00000040U
#define OPTION_LINK_ITSELF	0x00200000U

/* The sizes of the fixed parts of the bodies of QUERY_INFO and QUERY_DIRECTORY. */
#define QUERY_INFO_BODY		41U			/* with the one byte of its buffer */
#define QUERY_DIRECTORY_HEAD	32U
#define QUERY_DIRECTORY_BODY	34U			/* with the pattern "*" */

/* The information types and classes asked and set (MS-FSCC 2.4 and 2.5). */
#define INFO_FILE		1U
#define INFO_FILE_SYSTEM	2U
#define CLASS_BASIC		4U
#define CLASS_RENAME		10U
#define CLASS_DISPOSITION	13U
#define CLASS_ALL		18U
#define CLASS_END_OF_FILE	20U
#define CLASS_ATTRIBUTE_TAG	35U
#define CLASS_FS_FULL_SIZE	7U
#define CLASS_ID_BOTH		0x25U

/* What is asked of each: the bytes of an answer. */
#define ALL_LENGTH		4096U
#define TAG_LENGTH		8U
#define SPACE_LENGTH		32U

/* The least bytes of FileAllInformation read, and the sizes of the data a SET_INFO sends. */
#define ALL_LEAST		100U
#define BASIC_SIZE		40U
#define END_OF_FILE_SIZE	8U
#define RENAME_NAME		20U			/* where the name of FileRenameInformation begins */
#define RENAME_LEAST		24U

/* The bytes of one QUERY_DIRECTORY: with large requests and the credits for it, or one unit. */
#define LIST_LARGE		(256U * 1024U)
#define LIST_LARGE_CREDITS	5U			/* one for the CREATE, four for the listing */
#define LIST_SMALL		SMB_ENGINE_CREDIT_BYTES

/* The restart of a listing from its start, and the fixed part of one entry before its name. */
#define RESTART_SCANS		0x01U
#define ENTRY_HEAD		104U

/* One message of a CREATE, its body and the name after it, held until it is sent. */
struct opening {
	uint8_t head[SMB_CREATE_HEAD];
	uint8_t *name;
	size_t name_size;
};

static int request_check(struct smb_client *client, uint32_t tree);
static int opening_make(struct opening *opening, struct smb_message *message, const char *path, uint32_t access, uint32_t options);
static void closing_make(uint8_t *body, struct smb_message *message);
static void query_make(uint8_t *body, struct smb_message *message, uint8_t type, uint8_t class_, uint32_t length, const uint8_t *file_id);
static void listing_make(uint8_t *body, struct smb_message *message, const struct smb_client *client, uint8_t flags, const uint8_t *file_id);
static void times_read(const uint8_t *bytes, struct smb_info *info);
static int info_answer(struct smb_group *group, const struct smb_pending *pending, const uint8_t *message, size_t size, uint32_t *status);
static int all_answer(struct smb_group *group, const uint8_t *data, uint32_t length);
static void tag_answer(struct smb_group *group, const uint8_t *data, uint32_t length);
static int space_answer(struct smb_group *group, const uint8_t *data, uint32_t length);
static int directory_answer(struct smb_group *group, const struct smb_pending *pending, const uint8_t *message, size_t size, uint32_t *status);
static int answer_data(const uint8_t *message, size_t size, uint32_t want, const uint8_t **data, uint32_t *length);
static uint64_t room_bytes(uint64_t units, uint64_t block);

/*
 * Looks at what a path names; "" is the top of the share.
 */
int
smb_client_look(
	struct smb_client *client,
	uint32_t tree,
	const char *path,
	uint32_t *id)
{
	struct opening opening;
	struct smb_message messages[4];
	uint8_t all[QUERY_INFO_BODY];
	uint8_t tag[QUERY_INFO_BODY];
	uint8_t closing[SMB_CLOSE_BODY];
	int error;

	/* The caller gives a path and takes the id. */
	if (path == NULL || id == NULL)
		return EINVAL;

	/* Only in a tree of a ready connection. */
	error = request_check(client, tree);
	if (error != 0)
		return error;

	/* Opens the name itself. */
	memset(messages, 0, sizeof(messages));
	error = opening_make(&opening, &messages[0], path, ACCESS_LOOK, OPTION_LINK_ITSELF);
	if (error != 0)
		return error;

	/* Its facts, then its reparse tag, then the CLOSE. */
	query_make(all, &messages[1], INFO_FILE, CLASS_ALL, ALL_LENGTH, NULL);
	query_make(tag, &messages[2], INFO_FILE, CLASS_ATTRIBUTE_TAG, TAG_LENGTH, NULL);
	closing_make(closing, &messages[3]);
	error = smb_engine_send(client, messages, 4U, SMB_REPLY_LOOK, tree, id);
	free(opening.name);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Asks for the facts of an open file, which stay told when its name is gone.
 * The reparse tag is not asked for.
 */
int
smb_client_look_handle(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint32_t *id)
{
	uint8_t all[QUERY_INFO_BODY];
	struct smb_message message;
	int error;

	/* The caller gives a handle and takes the id. */
	if (handle == NULL || id == NULL)
		return EINVAL;

	/* Only in a tree of a ready connection. */
	error = request_check(client, handle->tree);
	if (error != 0)
		return error;

	/* One QUERY_INFO, on the handle given. */
	memset(&message, 0, sizeof(message));
	query_make(all, &message, INFO_FILE, CLASS_ALL, ALL_LENGTH, handle->id);
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_LOOK, handle->tree, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Changes the facts of what a path names; "" is the top of the share.
 *
 * The size goes before the times, so that the times given are those the file
 * is left with.  When the request fails, the parts before the one that failed
 * may still have been applied: after a change of the size, the size of the
 * file may be either one.
 */
int
smb_client_set_path(
	struct smb_client *client,
	uint32_t tree,
	const char *path,
	const struct smb_change *change,
	uint32_t *id)
{
	struct opening opening;
	struct smb_message messages[4];
	uint8_t size_body[SMB_SET_HEAD + END_OF_FILE_SIZE];
	uint8_t basic_body[SMB_SET_HEAD + BASIC_SIZE];
	uint8_t closing[SMB_CLOSE_BODY];
	uint32_t access;
	uint32_t options;
	size_t count;
	int error;

	/* The caller gives a path and a change, and takes the id. */
	if (path == NULL || change == NULL || id == NULL)
		return EINVAL;

	/* Only in a tree of a ready connection. */
	error = request_check(client, tree);
	if (error != 0)
		return error;

	/* Something that can be said. */
	error = smb_file_change_check(change);
	if (error != 0)
		return error;

	/* A change of the size needs the right to write, and only a file has one. */
	access = ACCESS_SET;
	options = OPTION_LINK_ITSELF;
	if ((change->set & SMB_SET_SIZE) != 0U) {
		access |= ACCESS_WRITE_DATA;
		options |= OPTION_FILE;
	}

	/* Opens the name itself. */
	memset(messages, 0, sizeof(messages));
	error = opening_make(&opening, &messages[0], path, access, options);
	if (error != 0)
		return error;

	/* The new size, on the handle of the CREATE. */
	count = 1U;
	if ((change->set & SMB_SET_SIZE) != 0U) {
		smb_file_set_head(size_body, INFO_FILE, CLASS_END_OF_FILE, END_OF_FILE_SIZE, NULL);
		smb_put64(size_body + SMB_SET_HEAD, change->size);
		messages[count].command = SMB_COMMAND_SET_INFO;
		messages[count].head = size_body;
		messages[count].head_size = sizeof(size_body);
		count++;
	}

	/* The times and the attributes. */
	if ((change->set & (SMB_SET_ACCESSED | SMB_SET_MODIFIED | SMB_SET_ATTRIBUTES)) != 0U) {
		smb_file_set_head(basic_body, INFO_FILE, CLASS_BASIC, BASIC_SIZE, NULL);
		smb_file_basic(basic_body + SMB_SET_HEAD, change);
		messages[count].command = SMB_COMMAND_SET_INFO;
		messages[count].head = basic_body;
		messages[count].head_size = sizeof(basic_body);
		count++;
	}

	/* The CLOSE ends it. */
	closing_make(closing, &messages[count]);
	count++;
	error = smb_engine_send(client, messages, count, SMB_REPLY_SET, tree, id);
	free(opening.name);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Removes a file, a link or an empty folder; folder says which it must be.
 *
 * The removal is marked on the handle and done when the server closes it.  A
 * success says the server took the mark; when it refuses the CLOSE that
 * follows, the name may stay until the engine's own CLOSE, which a new
 * listing of its folder shows.
 */
int
smb_client_remove(
	struct smb_client *client,
	uint32_t tree,
	const char *path,
	int folder,
	uint32_t *id)
{
	struct opening opening;
	struct smb_message messages[3];
	uint8_t disposition[SMB_SET_HEAD + 1U];
	uint8_t closing[SMB_CLOSE_BODY];
	uint32_t options;
	int error;

	/* The caller gives a path and takes the id. */
	if (path == NULL || id == NULL)
		return EINVAL;

	/* The top of the share cannot be removed. */
	if (path[0] == '\0')
		return EINVAL;

	/* Only in a tree of a ready connection. */
	error = request_check(client, tree);
	if (error != 0)
		return error;

	/* A folder or a file; the server refuses the other kind. */
	options = OPTION_LINK_ITSELF | OPTION_FILE;
	if (folder != 0)
		options = OPTION_LINK_ITSELF | OPTION_FOLDER;

	/* Opens the name itself. */
	memset(messages, 0, sizeof(messages));
	error = opening_make(&opening, &messages[0], path, ACCESS_DELETE, options);
	if (error != 0)
		return error;

	/* Marks it to be deleted (FileDispositionInformation), then the CLOSE. */
	smb_file_set_head(disposition, INFO_FILE, CLASS_DISPOSITION, 1U, NULL);
	disposition[SMB_SET_HEAD] = 1U;
	messages[1].command = SMB_COMMAND_SET_INFO;
	messages[1].head = disposition;
	messages[1].head_size = sizeof(disposition);
	closing_make(closing, &messages[2]);
	error = smb_engine_send(client, messages, 3U, SMB_REPLY_REMOVE, tree, id);
	free(opening.name);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Renames a path within a share; replace says whether a file at the new name
 * goes away.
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
	struct opening opening;
	struct smb_message messages[3];
	uint8_t closing[SMB_CLOSE_BODY];
	uint8_t *body;
	uint8_t *target;
	size_t target_size;
	size_t data_size;
	int error;

	/* The caller gives both paths and takes the id. */
	if (from == NULL || to == NULL || id == NULL)
		return EINVAL;

	/* The top of the share can neither be renamed nor taken over. */
	if (from[0] == '\0' || to[0] == '\0')
		return EINVAL;

	/* Only in a tree of a ready connection. */
	error = request_check(client, tree);
	if (error != 0)
		return error;

	/* The new name as it goes on the wire, with no "\" in front. */
	error = smb_file_name(to, &target, &target_size);
	if (error != 0)
		return error;

	/* A long path takes about 64 KiB, so the body is allocated (FileRenameInformation). */
	data_size = RENAME_NAME + target_size;
	if (data_size < RENAME_LEAST)
		data_size = RENAME_LEAST;
	body = calloc(1U, SMB_SET_HEAD + data_size);
	if (body == NULL) {
		free(target);
		return ENOMEM;
	}

	/* The body of the SET_INFO. */
	smb_file_set_head(body, INFO_FILE, CLASS_RENAME, data_size, NULL);
	body[SMB_SET_HEAD] = replace != 0;
	smb_put32(body + SMB_SET_HEAD + 16U, (uint32_t)target_size);
	memcpy(body + SMB_SET_HEAD + RENAME_NAME, target, target_size);
	free(target);

	/* Opens the old name itself. */
	memset(messages, 0, sizeof(messages));
	error = opening_make(&opening, &messages[0], from, ACCESS_DELETE, OPTION_LINK_ITSELF);
	if (error != 0) {
		free(body);
		return error;
	}

	/* The rename, then the CLOSE. */
	messages[1].command = SMB_COMMAND_SET_INFO;
	messages[1].head = body;
	messages[1].head_size = SMB_SET_HEAD + data_size;
	closing_make(closing, &messages[2]);
	error = smb_engine_send(client, messages, 3U, SMB_REPLY_RENAME, tree, id);
	free(opening.name);
	free(body);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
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
	struct opening opening;
	struct smb_message messages[3];
	uint8_t query[QUERY_INFO_BODY];
	uint8_t closing[SMB_CLOSE_BODY];
	int error;

	/* The caller takes the id. */
	if (id == NULL)
		return EINVAL;

	/* Only in a tree of a ready connection. */
	error = request_check(client, tree);
	if (error != 0)
		return error;

	/* Opens the top of the share. */
	memset(messages, 0, sizeof(messages));
	error = opening_make(&opening, &messages[0], "", ACCESS_LOOK, OPTION_FOLDER);
	if (error != 0)
		return error;

	/* The room of its file system (FileFsFullSizeInformation), then the CLOSE. */
	query_make(query, &messages[1], INFO_FILE_SYSTEM, CLASS_FS_FULL_SIZE, SPACE_LENGTH, NULL);
	closing_make(closing, &messages[2]);
	error = smb_engine_send(client, messages, 3U, SMB_REPLY_SPACE, tree, id);
	free(opening.name);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Opens a folder and reads its first entries; "" is the top of the share.  The
 * reply's handle, when it has one, is the caller's to close.
 */
int
smb_client_list(
	struct smb_client *client,
	uint32_t tree,
	const char *path,
	uint32_t *id)
{
	struct opening opening;
	struct smb_message messages[2];
	uint8_t listing[QUERY_DIRECTORY_BODY];
	int error;

	/* The caller gives a path and takes the id. */
	if (path == NULL || id == NULL)
		return EINVAL;

	/* Only in a tree of a ready connection. */
	error = request_check(client, tree);
	if (error != 0)
		return error;

	/* Opens the folder. */
	memset(messages, 0, sizeof(messages));
	error = opening_make(&opening, &messages[0], path, ACCESS_LIST, OPTION_FOLDER);
	if (error != 0)
		return error;

	/* Its first entries, from the start. */
	listing_make(listing, &messages[1], client, RESTART_SCANS, NULL);
	error = smb_engine_send(client, messages, 2U, SMB_REPLY_LIST, tree, id);
	free(opening.name);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads the next entries of a folder whose listing gave the handle.
 */
int
smb_client_list_next(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint32_t *id)
{
	struct smb_message message;
	uint8_t listing[QUERY_DIRECTORY_BODY];
	int error;

	/* The caller gives a handle and takes the id. */
	if (handle == NULL || id == NULL)
		return EINVAL;

	/* Only in a tree of a ready connection. */
	error = request_check(client, handle->tree);
	if (error != 0)
		return error;

	/* Where the listing stopped. */
	memset(&message, 0, sizeof(message));
	listing_make(listing, &message, client, 0U, handle->id);
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_LIST, handle->tree, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes one entry of a listing (FileIdBothDirectoryInformation).
 *
 * "." and ".." are left out after the name is read, since the private use
 * characters can spell them too.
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
	const uint8_t *entry;
	uint32_t next;
	uint32_t name_size;
	uint32_t attributes;
	uint32_t tag;
	uint64_t number;
	size_t left;
	size_t span;
	int tagged;
	int dot;
	int double_dot;
	int error;

	/* Past the entries that are left out, to the next one to give. */
	for (;;) {
		if (*offset >= size)
			return EAGAIN;

		/* The fixed part of the entry is there. */
		left = size - *offset;
		if (left < ENTRY_HEAD)
			return EPROTO;

		/* The next entry is past this one and within the bytes; the last one reaches the end. */
		entry = data + *offset;
		next = smb_get32(entry);
		span = left;
		if (next != 0U) {
			if (next < ENTRY_HEAD || next > left)
				return EPROTO;
			span = next;
		}

		/* The name is within the entry. */
		name_size = smb_get32(entry + 60);
		if (name_size > span - ENTRY_HEAD)
			return EPROTO;

		/* A name a file here cannot have is left out and counted. */
		error = smb_name_read(entry + ENTRY_HEAD, name_size, name);
		if (error != 0) {
			if (skipped != NULL)
				(*skipped)++;
			*offset += span;
			continue;
		}

		/* The folder itself and its parent are no entries of it. */
		dot = strcmp(name, ".");
		double_dot = strcmp(name, "..");
		if (dot == 0 || double_dot == 0) {
			*offset += span;
			continue;
		}

		/* This one is given. */
		break;
	}

	/* The times, sizes and attributes. */
	memset(info, 0, sizeof(*info));
	times_read(entry + 8, info);
	info->size = smb_get64(entry + 40);
	info->allocation = smb_get64(entry + 48);
	attributes = smb_get32(entry + 56);
	info->attributes = attributes;
	info->have = SMB_INFO_SIZE | SMB_INFO_TIMES | SMB_INFO_ATTRIBUTES;

	/* An id of 0 or of all ones names no file. */
	number = smb_get64(entry + 96);
	if (number != 0U && number != ~(uint64_t)0) {
		info->file_id = number;
		info->have |= SMB_INFO_ID;
	}

	/* The field of the size of the extended attributes holds the tag of a reparse point. */
	tagged = 0;
	tag = 0U;
	if ((attributes & SMB_ATTRIBUTE_REPARSE) != 0U) {
		tagged = 1;
		tag = smb_get32(entry + 64);
		info->reparse_tag = tag;
		info->have |= SMB_INFO_TAG;
	}

	/* What it is. */
	info->kind = smb_file_kind(attributes, tagged, tag);

	/* Succeeded. */
	*offset += span;
	return 0;
}

/*
 * Takes one answer of a request that names a path, or of a listing, into its
 * reply.
 *
 * *status is that of the message; a success said otherwise becomes 0.  The
 * CLOSE that ends a compound does not fail a request whose other parts
 * succeeded: its handle stays open for the engine to close.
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
	int error;

	/* The answer is read as its command says. */
	switch (pending->command) {
	case SMB_COMMAND_CREATE:
	case SMB_COMMAND_SET_INFO:
		error = smb_file_answer(client, group, pending, message, size, status);
		break;
	case SMB_COMMAND_CLOSE:
		error = smb_file_answer(client, group, pending, message, size, status);
		if (group->parts > 1U)
			*status = 0U;
		break;
	case SMB_COMMAND_QUERY_INFO:
		error = info_answer(group, pending, message, size, status);
		break;
	case SMB_COMMAND_QUERY_DIRECTORY:
		error = directory_answer(group, pending, message, size, status);
		break;
	default:
		/* No request on paths sends any other command. */
		error = EPROTO;
		break;
	}

	/* Tells why the answer is not one of its form. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* What a request in a tree answers first: the state, then whether the tree takes requests. */
static int
request_check(
	struct smb_client *client,
	uint32_t tree)
{
	struct smb_tree *connected;
	int error;

	/* Only a ready connection takes requests. */
	error = smb_engine_ready(client);
	if (error != 0)
		return error;

	/* Only in a tree that is connected. */
	connected = smb_engine_tree(client, tree);
	if (connected == NULL)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Fills the CREATE at the head of a compound; opening->name is freed after the send. */
static int
opening_make(
	struct opening *opening,
	struct smb_message *message,
	const char *path,
	uint32_t access,
	uint32_t options)
{
	size_t tail_size;
	int error;

	/* The name as it goes on the wire. */
	error = smb_file_name(path, &opening->name, &opening->name_size);
	if (error != 0)
		return error;

	/* The empty name of the top of the share still has two bytes of buffer. */
	tail_size = opening->name_size;
	if (tail_size == 0U)
		tail_size = 2U;

	/* The request (2.2.13): the name follows the fixed part. */
	smb_file_create_head(opening->head, access, 0U, DISPOSITION_OPEN, options, opening->name_size);
	message->command = SMB_COMMAND_CREATE;
	message->head = opening->head;
	message->head_size = sizeof(opening->head);
	message->tail = opening->name;
	message->tail_size = tail_size;

	/* Succeeded. */
	return 0;
}

/* Fills the CLOSE at the end of a compound, on the handle of the CREATE. */
static void
closing_make(
	uint8_t *body,
	struct smb_message *message)
{
	/* The request (2.2.15). */
	smb_file_close_body(body, NULL);
	message->command = SMB_COMMAND_CLOSE;
	message->head = body;
	message->head_size = SMB_CLOSE_BODY;
}

/* Fills a QUERY_INFO, on the handle given or, with NULL, that of the message before in a compound (2.2.37). */
static void
query_make(
	uint8_t *body,
	struct smb_message *message,
	uint8_t type,
	uint8_t class_,
	uint32_t length,
	const uint8_t *file_id)
{
	/* What is asked and how much of it. */
	memset(body, 0, QUERY_INFO_BODY);
	smb_put16(body, 41U);
	body[2] = type;
	body[3] = class_;
	smb_put32(body + 4, length);
	if (file_id == NULL)
		memset(body + 24, 0xff, 16U);
	else
		memcpy(body + 24, file_id, 16U);

	/* The message, which keeps the length for the check of the answer. */
	message->command = SMB_COMMAND_QUERY_INFO;
	message->want = length;
	message->head = body;
	message->head_size = QUERY_INFO_BODY;
}

/* Fills a QUERY_DIRECTORY of every name, on the handle given or, with NULL, that of the CREATE (2.2.33). */
static void
listing_make(
	uint8_t *body,
	struct smb_message *message,
	const struct smb_client *client,
	uint8_t flags,
	const uint8_t *file_id)
{
	uint32_t length;

	/* Several units of bytes when the server takes them and the credits pay. */
	length = LIST_SMALL;
	if (client->large && client->credits >= LIST_LARGE_CREDITS) {
		length = client->transact_max;
		if (length > LIST_LARGE)
			length = LIST_LARGE;
	}

	/* The fixed part. */
	memset(body, 0, QUERY_DIRECTORY_BODY);
	smb_put16(body, 33U);
	body[2] = CLASS_ID_BOTH;
	body[3] = flags;
	if (file_id == NULL)
		memset(body + 8, 0xff, 16U);
	else
		memcpy(body + 8, file_id, 16U);

	/* The pattern "*" after it. */
	smb_put16(body + 24, (uint16_t)(SMB_HEADER_SIZE + QUERY_DIRECTORY_HEAD));
	smb_put16(body + 26, 2U);
	smb_put32(body + 28, length);
	smb_put16(body + QUERY_DIRECTORY_HEAD, '*');

	/* The message: its charge and the check of the answer go by the length. */
	message->command = SMB_COMMAND_QUERY_DIRECTORY;
	message->length = length;
	message->want = length;
	message->head = body;
	message->head_size = QUERY_DIRECTORY_BODY;
}

/* Takes four times laid one after another: creation, access, write and change. */
static void
times_read(
	const uint8_t *bytes,
	struct smb_info *info)
{
	uint64_t filetime;

	/* One after another. */
	filetime = smb_get64(bytes);
	smb_time_read(filetime, &info->created);
	filetime = smb_get64(bytes + 8);
	smb_time_read(filetime, &info->accessed);
	filetime = smb_get64(bytes + 16);
	smb_time_read(filetime, &info->modified);
	filetime = smb_get64(bytes + 24);
	smb_time_read(filetime, &info->changed);
}

/* Takes the answer of a QUERY_INFO; which one it is, its place in the compound says. */
static int
info_answer(
	struct smb_group *group,
	const struct smb_pending *pending,
	const uint8_t *message,
	size_t size,
	uint32_t *status)
{
	const uint8_t *data;
	uint32_t length;
	int tag;
	int all;
	int error;

	/* The facts of a look (of a handle: the only part), its tag, or the room of a share. */
	all = group->reply.type == SMB_REPLY_LOOK && (group->parts == 1U || pending->part == 1U);
	tag = group->reply.type == SMB_REPLY_LOOK && pending->part == 2U;

	/* The tag only adds to what is known: without it the facts stand as they are. */
	if (tag && *status != 0U) {
		*status = 0U;
		return 0;
	}

	/* FileAllInformation cut to the room asked for still has its fixed part. */
	if (all && *status == SMB_STATUS_BUFFER_OVERFLOW)
		*status = 0U;

	/* Any other failure carries no data. */
	if (*status != 0U)
		return 0;

	/* The data, within the message and the room asked for. */
	error = answer_data(message, size, pending->want, &data, &length);
	if (error != 0)
		return error;

	/* Read as the class that was asked. */
	if (all) {
		error = all_answer(group, data, length);
		if (error != 0)
			return error;
	} else if (tag) {
		tag_answer(group, data, length);
	} else if (group->reply.type == SMB_REPLY_SPACE && pending->part == 1U) {
		error = space_answer(group, data, length);
		if (error != 0)
			return error;
	} else {
		/* No other request asks for information. */
		return EPROTO;
	}

	/* Succeeded. */
	return 0;
}

/* Takes the facts of FileAllInformation (MS-FSCC 2.4.2). */
static int
all_answer(
	struct smb_group *group,
	const uint8_t *data,
	uint32_t length)
{
	struct smb_info *info;
	uint32_t attributes;
	uint64_t number;

	/* The basic, standard and internal parts must be there. */
	if (length < ALL_LEAST)
		return EPROTO;

	/* The times, sizes, attributes and links. */
	info = &group->reply.info;
	memset(info, 0, sizeof(*info));
	times_read(data, info);
	attributes = smb_get32(data + 32);
	info->attributes = attributes;
	info->allocation = smb_get64(data + 40);
	info->size = smb_get64(data + 48);
	info->links = smb_get32(data + 56);
	info->have = SMB_INFO_SIZE | SMB_INFO_TIMES | SMB_INFO_ATTRIBUTES | SMB_INFO_LINKS;

	/* An id of 0 or of all ones names no file. */
	number = smb_get64(data + 64);
	if (number != 0U && number != ~(uint64_t)0) {
		info->file_id = number;
		info->have |= SMB_INFO_ID;
	}

	/* A reparse point whose tag is not known is shown as something else, so that nothing opens it as its contents. */
	info->kind = smb_file_kind(attributes, 0, 0U);
	if ((attributes & SMB_ATTRIBUTE_REPARSE) != 0U)
		info->kind = SMB_KIND_OTHER;

	/* Succeeded. */
	return 0;
}

/* Takes the reparse tag of FileAttributeTagInformation; a short answer adds nothing. */
static void
tag_answer(
	struct smb_group *group,
	const uint8_t *data,
	uint32_t length)
{
	struct smb_info *info;
	uint32_t tag;

	/* Only a reparse point has a tag. */
	info = &group->reply.info;
	if (length < TAG_LENGTH || (info->attributes & SMB_ATTRIBUTE_REPARSE) == 0U)
		return;

	/* The tag, after the attributes, says what it is (MS-FSCC 2.4.6). */
	tag = smb_get32(data + 4);
	info->reparse_tag = tag;
	info->have |= SMB_INFO_TAG;
	info->kind = smb_file_kind(info->attributes, 1, tag);
}

/* Takes the room of a file system from FileFsFullSizeInformation (MS-FSCC 2.5.4). */
static int
space_answer(
	struct smb_group *group,
	const uint8_t *data,
	uint32_t length)
{
	uint64_t units;
	uint64_t block;
	uint32_t sectors;
	uint32_t bytes;

	/* The fixed form. */
	if (length < SPACE_LENGTH)
		return EPROTO;

	/* The size of one allocation unit, something and no more than 32 bits. */
	sectors = smb_get32(data + 24);
	bytes = smb_get32(data + 28);
	block = (uint64_t)sectors * bytes;
	if (block == 0U || block > 0xffffffffU)
		return EPROTO;

	/* The counts of units in bytes. */
	group->reply.space.block_size = (uint32_t)block;
	units = smb_get64(data);
	group->reply.space.total = room_bytes(units, block);
	units = smb_get64(data + 8);
	group->reply.space.available = room_bytes(units, block);
	units = smb_get64(data + 16);
	group->reply.space.free = room_bytes(units, block);

	/* Succeeded. */
	return 0;
}

/* Takes the entries of a QUERY_DIRECTORY answer (2.2.34), or the end of the folder. */
static int
directory_answer(
	struct smb_group *group,
	const struct smb_pending *pending,
	const uint8_t *message,
	size_t size,
	uint32_t *status)
{
	const uint8_t *data;
	uint32_t length;
	int error;

	/* Nothing is left, or nothing was ever there: no failure. */
	if (*status == SMB_STATUS_NO_MORE_FILES || *status == SMB_STATUS_NO_SUCH_FILE) {
		*status = 0U;
		group->reply.end = 1;
		return 0;
	}

	/* A failure carries no entries. */
	if (*status != 0U)
		return 0;

	/* The entries, within the message and the room asked for. */
	error = answer_data(message, size, pending->want, &data, &length);
	if (error != 0)
		return error;

	/* A success with nothing ends the folder too. */
	if (length == 0U) {
		group->reply.end = 1;
		return 0;
	}

	/* The bytes stay in the frame until the next answer is taken. */
	group->reply.data = data;
	group->reply.size = length;

	/* Succeeded. */
	return 0;
}

/* Finds the data of a QUERY_INFO or QUERY_DIRECTORY answer: a place of 2 bytes and a length of 4. */
static int
answer_data(
	const uint8_t *message,
	size_t size,
	uint32_t want,
	const uint8_t **data,
	uint32_t *length)
{
	const uint8_t *body;
	uint16_t offset;
	uint32_t told;
	int error;

	/* The fixed body. */
	error = smb_wire_body(message, size, 9U, 8U, &body);
	if (error != 0)
		return EPROTO;

	/* The data lies within the message, after the fixed part. */
	offset = smb_get16(body + 2);
	told = smb_get32(body + 4);
	error = smb_wire_slice(message, size, offset, told, SMB_HEADER_SIZE + 8U, data);
	if (error != 0)
		return EPROTO;

	/* Never more than was asked. */
	if (told > want)
		return EPROTO;

	/* Succeeded. */
	*length = told;
	return 0;
}

/* The bytes of a count of allocation units, the most there is when they do not fit. */
static uint64_t
room_bytes(
	uint64_t units,
	uint64_t block)
{
	/* Stops at the largest instead of wrapping. */
	if (units > UINT64_MAX / block)
		return UINT64_MAX;

	/* Succeeded. */
	return units * block;
}
