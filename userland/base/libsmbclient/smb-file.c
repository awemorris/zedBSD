/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of the SMB client on files: opening and closing, reading and
 * writing, flushing, changing the facts of a file and the transaction of a
 * pipe (MS-SMB2 3.2.4.3, 3.2.4.6, 3.2.4.7, 3.2.4.24), and the judgement of
 * their answers (3.2.5.7 to 3.2.5.12).
 *
 * A handle a CREATE opened is the caller's once the reply with it is given.
 * One that nobody is told of (the request was given up, or a later part of
 * its compound failed to close it) is put on a list and closed by the engine
 * as soon as a credit pays for the CLOSE.  Every request on a file is sent in
 * the tree of its handle; a tree being left takes no more.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "userland/base/libsmbclient/smb-client-private.h"
#include "userland/base/libsmbclient/smb-name.h"

/* The fixed parts of the request bodies that are not declared for the compounds. */
#define READ_BODY		49U			/* with the one byte of its buffer */
#define WRITE_HEAD		48U
#define FLUSH_BODY		24U
#define IOCTL_HEAD		56U

/* Where a READ asks for its data to start in the answer. */
#define READ_PADDING		0x50U

/* What a CREATE asks: the rights of reading and of writing, and the fixed values. */
#define ACCESS_READ		0x00120089U
#define ACCESS_WRITE		0x00100196U
#define IMPERSONATION		2U
#define SHARE_ALL		7U			/* others may read, write and delete */
#define DISPOSITION_OPEN	1U
#define DISPOSITION_CREATE	2U
#define OPTION_FOLDER		0x00000001U
#define OPTION_FILE		0x00000040U

/* The attributes a new file may be given, and those a change may set. */
#define ATTRIBUTES_NEW		(SMB_ATTRIBUTE_READ_ONLY | SMB_ATTRIBUTE_HIDDEN | SMB_ATTRIBUTE_SYSTEM | \
				SMB_ATTRIBUTE_ARCHIVE | SMB_ATTRIBUTE_NORMAL)
#define ATTRIBUTES_SET		(ATTRIBUTES_NEW | SMB_ATTRIBUTE_DIRECTORY)

/* The information a change writes (MS-FSCC 2.4.7 and 2.4.13) and its sizes. */
#define INFO_FILE		1U
#define CLASS_BASIC		4U
#define CLASS_END_OF_FILE	20U
#define BASIC_SIZE		40U
#define END_OF_FILE_SIZE	8U

/* CLOSE asks for the facts of the file. */
#define CLOSE_FACTS		0x0001U

/* The transaction of a named pipe, and the most it carries either way. */
#define FSCTL_PIPE_TRANSCEIVE	0x0011c017U
#define IOCTL_IS_FSCTL		0x00000001U
#define TRANSACT_MAX		65536U

/* The last place of a file that a read or a write may name. */
#define PLACE_LIMIT		((uint64_t)1 << 63)

/* A large read or write is not cut into smaller pieces than this while others are on their way. */
#define SPLIT_LEAST		262144U

/* The reparse tags that name something that is not a file or a folder (MS-FSCC 2.1.2.1). */
#define TAG_NAME_SURROGATE	0x20000000U
#define TAG_NFS			0x80000014U

static int handle_ready(struct smb_client *client, const struct smb_handle *handle);
static int place_check(uint64_t offset, size_t size);
static int io_length(const struct smb_client *client, uint32_t server_max, size_t want, uint32_t *length);
static void info_read(const uint8_t *body, struct smb_info *info);
static int create_answer(struct smb_group *group, const uint8_t *message, size_t size);
static int close_answer(struct smb_group *group, const uint8_t *message, size_t size);
static int read_answer(struct smb_group *group, const struct smb_pending *pending, const uint8_t *message, size_t size, uint32_t *status);
static int write_answer(struct smb_group *group, const struct smb_pending *pending, const uint8_t *message, size_t size);
static int ioctl_answer(struct smb_group *group, const struct smb_pending *pending, const uint8_t *message, size_t size, uint32_t *status);

/*
 * Opens a file or a folder of a tree.
 *
 * With SMB_OPEN_NEW the name must be free, and attributes are those of what
 * is made.  The reply holds the handle and the facts of what was opened.
 */
int
smb_client_create(
	struct smb_client *client,
	uint32_t tree,
	const char *path,
	unsigned flags,
	uint32_t attributes,
	uint32_t *id)
{
	uint8_t head[SMB_CREATE_HEAD];
	struct smb_message message;
	struct smb_tree *connected;
	uint8_t *name;
	uint32_t access;
	uint32_t wire_attributes;
	uint32_t disposition;
	uint32_t options;
	size_t name_size;
	size_t tail_size;
	int error;

	/* The caller gives a path and takes the id. */
	if (path == NULL || id == NULL)
		return EINVAL;

	/* Reading, writing or both must be asked for. */
	if ((flags & (SMB_OPEN_READ | SMB_OPEN_WRITE)) == 0U)
		return EINVAL;

	/* No flag but these is known. */
	if ((flags & ~(SMB_OPEN_READ | SMB_OPEN_WRITE | SMB_OPEN_NEW | SMB_OPEN_FOLDER)) != 0U)
		return EINVAL;

	/* A folder is only read. */
	if ((flags & SMB_OPEN_FOLDER) != 0U && (flags & SMB_OPEN_WRITE) != 0U)
		return EINVAL;

	/* Only these attributes are chosen by the caller. */
	if ((attributes & ~ATTRIBUTES_NEW) != 0U)
		return EINVAL;

	/* The top of the share is a folder that is already there. */
	if (path[0] == '\0' && ((flags & SMB_OPEN_FOLDER) == 0U || (flags & SMB_OPEN_NEW) != 0U))
		return EINVAL;

	/* Only a ready connection takes requests. */
	error = smb_engine_ready(client);
	if (error != 0)
		return error;

	/* Only in a tree that is connected. */
	connected = smb_engine_tree(client, tree);
	if (connected == NULL)
		return EINVAL;

	/* The rights the flags ask for. */
	access = 0U;
	if ((flags & SMB_OPEN_READ) != 0U)
		access |= ACCESS_READ;

	/* The rights of writing come on top of those of reading. */
	if ((flags & SMB_OPEN_WRITE) != 0U)
		access |= ACCESS_WRITE;

	/* A folder or a file, and whether it has to be made. */
	options = OPTION_FILE;
	if ((flags & SMB_OPEN_FOLDER) != 0U)
		options = OPTION_FOLDER;

	/* An open takes what is there; making it takes attributes too. */
	disposition = DISPOSITION_OPEN;
	wire_attributes = 0U;
	if ((flags & SMB_OPEN_NEW) != 0U) {
		disposition = DISPOSITION_CREATE;
		wire_attributes = attributes;
		if ((flags & SMB_OPEN_FOLDER) != 0U)
			wire_attributes |= SMB_ATTRIBUTE_DIRECTORY;
		else if (attributes == 0U)
			wire_attributes = SMB_ATTRIBUTE_NORMAL;
	}

	/* The name as it goes on the wire. */
	error = smb_file_name(path, &name, &name_size);
	if (error != 0)
		return error;

	/* The empty name of the top of the share still has two bytes of buffer. */
	tail_size = name_size;
	if (tail_size == 0U)
		tail_size = 2U;

	/* The request (2.2.13): the name follows the fixed part. */
	smb_file_create_head(head, access, wire_attributes, disposition, options, name_size);
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_CREATE;
	message.head = head;
	message.head_size = sizeof(head);
	message.tail = name;
	message.tail_size = tail_size;
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_CREATE, tree, id);
	free(name);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Closes a handle, asking for the facts of the file as it was left.
 */
int
smb_client_close_handle(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint32_t *id)
{
	uint8_t body[SMB_CLOSE_BODY];
	struct smb_message message;
	int error;

	/* The caller gives a handle and takes the id. */
	if (handle == NULL || id == NULL)
		return EINVAL;

	/* Only a handle of a connected tree. */
	error = handle_ready(client, handle);
	if (error != 0)
		return error;

	/* The request (2.2.15). */
	smb_file_close_body(body, handle->id);
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_CLOSE;
	message.head = body;
	message.head_size = sizeof(body);
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_CLOSE, handle->tree, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads from a file or a pipe.  *size is what is wanted and becomes what the
 * request asks for.
 */
int
smb_client_read(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint64_t offset,
	size_t *size,
	uint32_t *id)
{
	uint8_t body[READ_BODY];
	struct smb_message message;
	uint32_t length;
	int error;

	/* The caller gives a handle and a size, and takes the id. */
	if (handle == NULL || size == NULL || id == NULL)
		return EINVAL;

	/* Only a handle of a connected tree. */
	error = handle_ready(client, handle);
	if (error != 0)
		return error;

	/* Something, at a place a file can have. */
	error = place_check(offset, *size);
	if (error != 0)
		return error;

	/* As much of it as one request carries. */
	error = io_length(client, client->facts.read_max, *size, &length);
	if (error != 0)
		return error;

	/* The request (2.2.19): the last byte is its empty buffer. */
	memset(body, 0, sizeof(body));
	smb_put16(body, 49U);
	body[2] = READ_PADDING;
	smb_put32(body + 4, length);
	smb_put64(body + 8, offset);
	memcpy(body + 16, handle->id, sizeof(handle->id));
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_READ;
	message.length = length;
	message.want = length;
	message.head = body;
	message.head_size = sizeof(body);
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_READ, handle->tree, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	*size = length;
	return 0;
}

/*
 * Writes to a file or a pipe.  *size is what is wanted and becomes what the
 * request carries; the reply says how much of it was written.
 */
int
smb_client_write(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint64_t offset,
	const uint8_t *data,
	size_t *size,
	uint32_t *id)
{
	uint8_t head[WRITE_HEAD];
	struct smb_message message;
	uint32_t length;
	int error;

	/* The caller gives a handle, the bytes and their size, and takes the id. */
	if (handle == NULL || data == NULL || size == NULL || id == NULL)
		return EINVAL;

	/* Only a handle of a connected tree. */
	error = handle_ready(client, handle);
	if (error != 0)
		return error;

	/* Something, at a place a file can have. */
	error = place_check(offset, *size);
	if (error != 0)
		return error;

	/* As much of it as one request carries. */
	error = io_length(client, client->facts.write_max, *size, &length);
	if (error != 0)
		return error;

	/* The request (2.2.21): the data follows the fixed part. */
	memset(head, 0, sizeof(head));
	smb_put16(head, 49U);
	smb_put16(head + 2, (uint16_t)(SMB_HEADER_SIZE + WRITE_HEAD));
	smb_put32(head + 4, length);
	smb_put64(head + 8, offset);
	memcpy(head + 16, handle->id, sizeof(handle->id));
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_WRITE;
	message.length = length;
	message.want = length;
	message.head = head;
	message.head_size = sizeof(head);
	message.tail = data;
	message.tail_size = length;
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_WRITE, handle->tree, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	*size = length;
	return 0;
}

/*
 * Asks the server to put what was written to a file on its disk.
 */
int
smb_client_flush(
	struct smb_client *client,
	const struct smb_handle *handle,
	uint32_t *id)
{
	uint8_t body[FLUSH_BODY];
	struct smb_message message;
	int error;

	/* The caller gives a handle and takes the id. */
	if (handle == NULL || id == NULL)
		return EINVAL;

	/* Only a handle of a connected tree. */
	error = handle_ready(client, handle);
	if (error != 0)
		return error;

	/* The request (2.2.17). */
	memset(body, 0, sizeof(body));
	smb_put16(body, 24U);
	memcpy(body + 8, handle->id, sizeof(handle->id));
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_FLUSH;
	message.head = body;
	message.head_size = sizeof(body);
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_FLUSH, handle->tree, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Changes the size, the times and the attributes of an open file.  The size
 * goes first, so that the times given are those the file is left with.
 */
int
smb_client_set(
	struct smb_client *client,
	const struct smb_handle *handle,
	const struct smb_change *change,
	uint32_t *id)
{
	uint8_t size_body[SMB_SET_HEAD + END_OF_FILE_SIZE];
	uint8_t basic_body[SMB_SET_HEAD + BASIC_SIZE];
	struct smb_message messages[2];
	const uint8_t *file_id;
	size_t count;
	int error;

	/* The caller gives a handle and a change, and takes the id. */
	if (handle == NULL || change == NULL || id == NULL)
		return EINVAL;

	/* Only a handle of a connected tree. */
	error = handle_ready(client, handle);
	if (error != 0)
		return error;

	/* Something that can be said. */
	error = smb_file_change_check(change);
	if (error != 0)
		return error;

	/* The new size (MS-FSCC 2.4.13), which names the handle. */
	memset(messages, 0, sizeof(messages));
	count = 0U;
	file_id = handle->id;
	if ((change->set & SMB_SET_SIZE) != 0U) {
		smb_file_set_head(size_body, INFO_FILE, CLASS_END_OF_FILE, END_OF_FILE_SIZE, file_id);
		smb_put64(size_body + SMB_SET_HEAD, change->size);
		messages[count].command = SMB_COMMAND_SET_INFO;
		messages[count].head = size_body;
		messages[count].head_size = sizeof(size_body);
		count++;
		file_id = NULL;
	}

	/* The times and the attributes, on the handle of the message before when there is one. */
	if ((change->set & (SMB_SET_ACCESSED | SMB_SET_MODIFIED | SMB_SET_ATTRIBUTES)) != 0U) {
		smb_file_set_head(basic_body, INFO_FILE, CLASS_BASIC, BASIC_SIZE, file_id);
		smb_file_basic(basic_body + SMB_SET_HEAD, change);
		messages[count].command = SMB_COMMAND_SET_INFO;
		messages[count].head = basic_body;
		messages[count].head_size = sizeof(basic_body);
		count++;
	}

	/* One request or a compound of the two. */
	error = smb_engine_send(client, messages, count, SMB_REPLY_SET, handle->tree, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes a message into a named pipe and reads the answer to it in one
 * request (FSCTL_PIPE_TRANSCEIVE).  What does not fit answer_max stays in the
 * pipe and is read afterwards.
 */
int
smb_client_transact(
	struct smb_client *client,
	const struct smb_handle *handle,
	const uint8_t *data,
	size_t size,
	size_t answer_max,
	uint32_t *id)
{
	uint8_t head[IOCTL_HEAD];
	struct smb_message message;
	size_t length;
	int error;

	/* The caller gives a pipe's handle and the message, and takes the id. */
	if (handle == NULL || data == NULL || id == NULL)
		return EINVAL;

	/* Something to say and room for an answer, within one credit's bytes. */
	if (size == 0U || size > TRANSACT_MAX)
		return EINVAL;

	/* The same bounds for the answer. */
	if (answer_max == 0U || answer_max > TRANSACT_MAX)
		return EINVAL;

	/* Only a handle of a connected tree. */
	error = handle_ready(client, handle);
	if (error != 0)
		return error;

	/* The request (2.2.31): the input follows the fixed part. */
	memset(head, 0, sizeof(head));
	smb_put16(head, 57U);
	smb_put32(head + 4, FSCTL_PIPE_TRANSCEIVE);
	memcpy(head + 8, handle->id, sizeof(handle->id));
	smb_put32(head + 24, (uint32_t)(SMB_HEADER_SIZE + IOCTL_HEAD));
	smb_put32(head + 28, (uint32_t)size);
	smb_put32(head + 44, (uint32_t)answer_max);
	smb_put32(head + 48, IOCTL_IS_FSCTL);

	/* It costs what the larger of the two needs. */
	length = size;
	if (answer_max > length)
		length = answer_max;

	/* The message of the IOCTL, its input behind the fixed part. */
	memset(&message, 0, sizeof(message));
	message.command = SMB_COMMAND_IOCTL;
	message.length = (uint32_t)length;
	message.want = (uint32_t)answer_max;
	message.head = head;
	message.head_size = sizeof(head);
	message.tail = data;
	message.tail_size = size;
	error = smb_engine_send(client, &message, 1U, SMB_REPLY_TRANSACT, handle->tree, id);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes one answer of a request on files into its reply.
 *
 * *status is that of the message; a success said otherwise (the end of a
 * file, an answer cut to the room asked for) becomes 0.
 */
int
smb_file_answer(
	struct smb_client *client,
	struct smb_group *group,
	const struct smb_pending *pending,
	const uint8_t *message,
	size_t size,
	uint32_t *status)
{
	const uint8_t *body;
	int error;

	(void)client;

	/* A failure carries nothing to read; a READ and an IOCTL judge their status themselves. */
	if (*status != 0U && pending->command != SMB_COMMAND_READ && pending->command != SMB_COMMAND_IOCTL)
		return 0;

	/* The answer is read as its command says. */
	switch (pending->command) {
	case SMB_COMMAND_READ:
		error = read_answer(group, pending, message, size, status);
		break;
	case SMB_COMMAND_IOCTL:
		error = ioctl_answer(group, pending, message, size, status);
		break;
	case SMB_COMMAND_CREATE:
		error = create_answer(group, message, size);
		break;
	case SMB_COMMAND_CLOSE:
		error = close_answer(group, message, size);
		break;
	case SMB_COMMAND_WRITE:
		error = write_answer(group, pending, message, size);
		break;
	case SMB_COMMAND_FLUSH:
		error = smb_wire_body(message, size, 4U, 4U, &body);
		break;
	case SMB_COMMAND_SET_INFO:
		error = smb_wire_body(message, size, 2U, 2U, &body);
		break;
	default:
		/* No request on files sends any other command. */
		error = EPROTO;
		break;
	}

	/* Tells why the answer is not one of its form. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Puts an open handle on the list of those the engine closes itself.
 */
void
smb_file_drop(
	struct smb_client *client,
	const struct smb_handle *handle)
{
	/* There is always room: a request is refused while the list and the requests are full together. */
	if (client->closing_count >= SMB_CLIENT_REQUESTS)
		return;

	/* Adds it at the end of the list. */
	client->closing[client->closing_count] = *handle;
	client->closing_count++;
}

/*
 * Sends the CLOSEs of the handles the engine closes itself, as far as there
 * are credits.
 */
void
smb_file_poll(
	struct smb_client *client)
{
	uint8_t body[SMB_CLOSE_BODY];
	struct smb_message message;
	struct smb_tree *connected;
	int error;

	/* After LOGOFF the server closes everything itself. */
	if (client->state != SMB_STATE_READY)
		return;

	/* Takes them from the head of the list. */
	while (client->closing_count != 0U) {
		/* A tree that is left takes its handles with it. */
		connected = smb_engine_tree(client, client->closing[0].tree);
		if (connected != NULL) {
			/* Without a credit they wait for the next answer. */
			if (client->credits == 0U)
				return;

			/* The CLOSE as the engine's own request. */
			smb_file_close_body(body, client->closing[0].id);
			memset(&message, 0, sizeof(message));
			message.command = SMB_COMMAND_CLOSE;
			message.head = body;
			message.head_size = sizeof(body);
			error = smb_engine_send(client, &message, 1U, SMB_REPLY_CLOSE, client->closing[0].tree, NULL);
			if (error != 0)
				return;
		}

		/* Off the list. */
		client->closing_count--;
		memmove(&client->closing[0], &client->closing[1], client->closing_count * sizeof(client->closing[0]));
	}
}

/*
 * Writes the fixed part of a CREATE body; the name follows it.
 */
void
smb_file_create_head(
	uint8_t *head,
	uint32_t access,
	uint32_t attributes,
	uint32_t disposition,
	uint32_t options,
	size_t name_size)
{
	/* The fixed values: no oplock, the client impersonates, others may do anything. */
	memset(head, 0, SMB_CREATE_HEAD);
	smb_put16(head, 57U);
	smb_put32(head + 4, IMPERSONATION);
	smb_put32(head + 32, SHARE_ALL);

	/* What is asked for. */
	smb_put32(head + 24, access);
	smb_put32(head + 28, attributes);
	smb_put32(head + 36, disposition);
	smb_put32(head + 40, options);

	/* The name right after the fixed part. */
	smb_put16(head + 44, (uint16_t)(SMB_HEADER_SIZE + SMB_CREATE_HEAD));
	smb_put16(head + 46, (uint16_t)name_size);
}

/*
 * Writes the fixed part of a SET_INFO body; the data follows it.
 */
void
smb_file_set_head(
	uint8_t *head,
	uint8_t type,
	uint8_t class_,
	size_t data_size,
	const uint8_t *file_id)
{
	/* What is written and where its data is. */
	memset(head, 0, SMB_SET_HEAD);
	smb_put16(head, 33U);
	head[2] = type;
	head[3] = class_;
	smb_put32(head + 4, (uint32_t)data_size);
	smb_put16(head + 8, (uint16_t)(SMB_HEADER_SIZE + SMB_SET_HEAD));

	/* The handle, or that of the message before. */
	if (file_id == NULL)
		memset(head + 16, 0xff, 16U);
	else
		memcpy(head + 16, file_id, 16U);
}

/*
 * Writes a CLOSE body that asks for the facts of the file.
 */
void
smb_file_close_body(
	uint8_t *body,
	const uint8_t *file_id)
{
	/* The fixed values. */
	memset(body, 0, SMB_CLOSE_BODY);
	smb_put16(body, 24U);
	smb_put16(body + 2, CLOSE_FACTS);

	/* The handle, or that of the message before. */
	if (file_id == NULL)
		memset(body + 8, 0xff, 16U);
	else
		memcpy(body + 8, file_id, 16U);
}

/*
 * Turns a path into the bytes that go on the wire, allocated, at least two of
 * them.
 */
int
smb_file_name(
	const char *path,
	uint8_t **name,
	size_t *size)
{
	uint8_t *wire;
	size_t length;
	size_t room;
	int error;

	/* A byte of UTF-8 never needs more than one unit of UTF-16; a longer path is refused by the conversion. */
	length = strlen(path);
	room = SMB_NAME_PATH_SIZE + 2U;
	if (length < SMB_NAME_PATH_UNITS)
		room = 2U * length + 2U;

	/* Zeros, so that the empty name is two bytes of them. */
	wire = calloc(1U, room);
	if (wire == NULL)
		return ENOMEM;

	/* Converts it. */
	error = smb_name_path(path, wire, room, size);
	if (error != 0) {
		free(wire);
		return error;
	}

	/* Succeeded. */
	*name = wire;
	return 0;
}

/*
 * Writes the FileBasicInformation of a change; what it does not set stays 0,
 * which the server reads as "keep".
 */
void
smb_file_basic(
	uint8_t *data,
	const struct smb_change *change)
{
	uint64_t written;

	/* The creation and change times are never set. */
	memset(data, 0, BASIC_SIZE);

	/* The access time. */
	if ((change->set & SMB_SET_ACCESSED) != 0U) {
		written = smb_time_write(&change->accessed);
		smb_put64(data + 8, written);
	}

	/* The write time. */
	if ((change->set & SMB_SET_MODIFIED) != 0U) {
		written = smb_time_write(&change->modified);
		smb_put64(data + 16, written);
	}

	/* The attributes that can be set. */
	if ((change->set & SMB_SET_ATTRIBUTES) != 0U)
		smb_put32(data + 32, change->attributes & ATTRIBUTES_SET);
}

/*
 * Checks that a change can be sent.
 */
int
smb_file_change_check(
	const struct smb_change *change)
{
	/* Something known has to be set. */
	if (change->set == 0U)
		return EINVAL;

	/* Nothing unknown can be set. */
	if ((change->set & ~(SMB_SET_SIZE | SMB_SET_ACCESSED | SMB_SET_MODIFIED | SMB_SET_ATTRIBUTES)) != 0U)
		return EINVAL;

	/* No attribute at all would say "keep them". */
	if ((change->set & SMB_SET_ATTRIBUTES) != 0U && change->attributes == 0U)
		return EINVAL;

	/* A size a file can have. */
	if ((change->set & SMB_SET_SIZE) != 0U && change->size >= PLACE_LIMIT)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/*
 * Says what a name is from its attributes and, when the tag is known, its
 * reparse tag.
 */
enum smb_kind
smb_file_kind(
	uint32_t attributes,
	int tagged,
	uint32_t tag)
{
	/* A link, a junction or a special file that the server does not open as what it points to. */
	if (tagged && (attributes & SMB_ATTRIBUTE_REPARSE) != 0U) {
		if ((tag & TAG_NAME_SURROGATE) != 0U || tag == TAG_NFS)
			return SMB_KIND_OTHER;
	}

	/* A folder or a file. */
	if ((attributes & SMB_ATTRIBUTE_DIRECTORY) != 0U)
		return SMB_KIND_FOLDER;

	/* Anything else is a file. */
	return SMB_KIND_FILE;
}

/* What a request on a handle answers first: the state, then whether its tree takes requests. */
static int
handle_ready(
	struct smb_client *client,
	const struct smb_handle *handle)
{
	struct smb_tree *connected;
	int error;

	/* Only a ready connection takes requests. */
	error = smb_engine_ready(client);
	if (error != 0)
		return error;

	/* A tree that is left or unknown has no handles. */
	connected = smb_engine_tree(client, handle->tree);
	if (connected == NULL)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Checks that a read or a write moves something and stays within the places a file can have. */
static int
place_check(
	uint64_t offset,
	size_t size)
{
	/* Nothing to move. */
	if (size == 0U)
		return EINVAL;

	/* Past the last place, without adding the two. */
	if (offset > PLACE_LIMIT || (uint64_t)size > PLACE_LIMIT - offset)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* How much of want one READ or WRITE carries now. */
static int
io_length(
	const struct smb_client *client,
	uint32_t server_max,
	size_t want,
	uint32_t *length)
{
	uint64_t most;
	uint64_t paid;
	uint64_t least;

	/* At most what the server takes, what one request may carry and what large requests allow. */
	most = want;
	if (most > server_max)
		most = server_max;

	/* No request carries more than this. */
	if (most > SMB_CLIENT_IO_MAX)
		most = SMB_CLIENT_IO_MAX;

	/* Without large requests one credit's bytes is the most. */
	if (!client->large && most > SMB_ENGINE_CREDIT_BYTES)
		most = SMB_ENGINE_CREDIT_BYTES;

	/* While others are on their way, credits for a fair piece are waited for. */
	paid = (uint64_t)client->credits * SMB_ENGINE_CREDIT_BYTES;
	least = most;
	if (least > SPLIT_LEAST)
		least = SPLIT_LEAST;

	/* A shorter piece waits for the answers that bring credits. */
	if (paid < least && client->pending_count != 0U)
		return EAGAIN;

	/* Alone, it goes with what the credits pay. */
	if (most > paid)
		most = paid;

	/* Without one credit nothing goes. */
	if (most == 0U)
		return EAGAIN;

	/* Succeeded. */
	*length = (uint32_t)most;
	return 0;
}

/* Takes the facts that a CREATE and a CLOSE answer lay out alike. */
static void
info_read(
	const uint8_t *body,
	struct smb_info *info)
{
	uint32_t attributes;
	uint64_t filetime;

	/* The four times. */
	filetime = smb_get64(body + 8);
	smb_time_read(filetime, &info->created);
	filetime = smb_get64(body + 16);
	smb_time_read(filetime, &info->accessed);
	filetime = smb_get64(body + 24);
	smb_time_read(filetime, &info->modified);
	filetime = smb_get64(body + 32);
	smb_time_read(filetime, &info->changed);

	/* The sizes and the attributes; a server opens a reparse point it follows, so the folder bit says the kind. */
	info->allocation = smb_get64(body + 40);
	info->size = smb_get64(body + 48);
	attributes = smb_get32(body + 56);
	info->attributes = attributes;
	info->kind = smb_file_kind(attributes, 0, 0U);
	info->have = SMB_INFO_SIZE | SMB_INFO_TIMES | SMB_INFO_ATTRIBUTES;
}

/* Takes the handle and the facts of a CREATE answer (2.2.14). */
static int
create_answer(
	struct smb_group *group,
	const uint8_t *message,
	size_t size)
{
	const uint8_t *body;
	int error;

	/* The fixed body. */
	error = smb_wire_body(message, size, 89U, 88U, &body);
	if (error != 0)
		return EPROTO;

	/* The handle is open at the server from here on. */
	memcpy(group->handle.id, body + 64, sizeof(group->handle.id));
	group->handle.tree = group->tree;
	group->opened = 1;
	info_read(body, &group->reply.info);

	/* Succeeded. */
	return 0;
}

/* Takes the answer of a CLOSE (2.2.16): the handle is gone, and the facts are told for a caller's CLOSE. */
static int
close_answer(
	struct smb_group *group,
	const uint8_t *message,
	size_t size)
{
	const uint8_t *body;
	uint16_t flags;
	int error;

	/* The server closed it whatever its answer looks like. */
	group->opened = 0;
	if (group->reply.type != SMB_REPLY_CLOSE)
		return 0;

	/* The fixed body. */
	error = smb_wire_body(message, size, 60U, 60U, &body);
	if (error != 0)
		return EPROTO;

	/* The facts, when the server gives them. */
	flags = smb_get16(body + 2);
	if ((flags & CLOSE_FACTS) != 0U)
		info_read(body, &group->reply.info);

	/* Succeeded. */
	return 0;
}

/* Takes the data of a READ answer (2.2.20), or the end of the file. */
static int
read_answer(
	struct smb_group *group,
	const struct smb_pending *pending,
	const uint8_t *message,
	size_t size,
	uint32_t *status)
{
	const uint8_t *body;
	const uint8_t *data;
	uint32_t length;
	int error;

	/* Past the end of the file there is nothing, which is no failure. */
	if (*status == SMB_STATUS_END_OF_FILE) {
		*status = 0U;
		group->reply.end = 1;
		return 0;
	}

	/* A pipe that holds more of its message gives the head of it. */
	if (*status == SMB_STATUS_BUFFER_OVERFLOW) {
		*status = 0U;
		group->reply.more = 1;
	}

	/* Any other failure carries no data. */
	if (*status != 0U)
		return 0;

	/* The fixed body; its place of the data is one byte. */
	error = smb_wire_body(message, size, 17U, 16U, &body);
	if (error != 0)
		return EPROTO;

	/* The data lies within the message. */
	length = smb_get32(body + 4);
	error = smb_wire_slice(message, size, body[2], length, SMB_HEADER_SIZE + 16U, &data);
	if (error != 0)
		return EPROTO;

	/* Never more than was asked. */
	if (length > pending->want)
		return EPROTO;

	/* The bytes stay in the frame until the next answer is taken. */
	group->reply.data = data;
	group->reply.size = length;
	if (length == 0U && !group->reply.more)
		group->reply.end = 1;

	/* Succeeded. */
	return 0;
}

/* Takes the number of bytes a WRITE wrote (2.2.22). */
static int
write_answer(
	struct smb_group *group,
	const struct smb_pending *pending,
	const uint8_t *message,
	size_t size)
{
	const uint8_t *body;
	uint32_t count;
	int error;

	/* The fixed body. */
	error = smb_wire_body(message, size, 17U, 16U, &body);
	if (error != 0)
		return EPROTO;

	/* Something of what was sent, and no more than that. */
	count = smb_get32(body + 4);
	if (count == 0U || count > pending->want)
		return EPROTO;

	/* The reply says how much was written. */
	group->reply.size = count;

	/* Succeeded. */
	return 0;
}

/* Takes the output of a transaction on a pipe (2.2.32). */
static int
ioctl_answer(
	struct smb_group *group,
	const struct smb_pending *pending,
	const uint8_t *message,
	size_t size,
	uint32_t *status)
{
	const uint8_t *body;
	const uint8_t *data;
	uint32_t code;
	uint32_t offset;
	uint32_t length;
	int error;

	/* An answer cut to the room asked for leaves the rest in the pipe. */
	if (*status == SMB_STATUS_BUFFER_OVERFLOW) {
		*status = 0U;
		group->reply.more = 1;
	}

	/* A failure carries no output. */
	if (*status != 0U)
		return 0;

	/* The fixed body, of the same control. */
	error = smb_wire_body(message, size, 49U, 48U, &body);
	if (error != 0)
		return EPROTO;

	/* It names the control and where the output is. */
	code = smb_get32(body + 4);
	offset = smb_get32(body + 32);
	length = smb_get32(body + 36);
	if (code != FSCTL_PIPE_TRANSCEIVE)
		return EPROTO;

	/* The output, within the message and the room asked for. */
	error = smb_wire_slice(message, size, offset, length, SMB_HEADER_SIZE + 48U, &data);
	if (error != 0)
		return EPROTO;

	/* Never more than was asked. */
	if (length > pending->want)
		return EPROTO;

	/* The bytes stay in the frame until the next answer is taken. */
	group->reply.data = data;
	group->reply.size = length;

	/* Succeeded. */
	return 0;
}
