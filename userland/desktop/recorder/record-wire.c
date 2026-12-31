/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Sends and receives the messages between the compositor and the recorder
 * (record-wire.h): a stream of messages of known sizes, with a descriptor
 * beside each SLOT.  Both sides use it.  Nothing here waits: a full socket
 * answers EAGAIN and an empty one no message, so the compositor's threads are
 * never held.
 */

#include "userland/desktop/recorder/record-wire.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

static size_t record_type_size(unsigned type, int to_recorder);
static int record_keep_descriptors(struct record_reader *reader, struct msghdr *header);

/*
 * Fits a picture of width by height into the size it is recorded in.
 *
 * A longer side above longest (0: no limit) shrinks to it, keeping the ratio;
 * both sides are cut to even, and the coded size rounds them up to a multiple
 * of 16.  The same rule as the compositor's NV12 pass.
 */
void
record_fit(
	uint32_t width,
	uint32_t height,
	uint32_t longest,
	struct record_size *size)
{
	uint64_t seen_width;
	uint64_t seen_height;

	/* The size as it is, unless the limit shrinks it. */
	seen_width = width;
	seen_height = height;
	if (longest != 0U &&
	    (width > longest ||
	     height > longest)) {
		if (width >= height) {
			seen_width = longest;
			seen_height = ((uint64_t)height * longest) / width;
		} else {
			seen_height = longest;
			seen_width = ((uint64_t)width * longest) / height;
		}
	}

	/* The encoder takes even sides, and NV12's chroma is half each way. */
	size->width = (uint32_t)(seen_width & ~(uint64_t)1U);
	size->height = (uint32_t)(seen_height & ~(uint64_t)1U);

	/* The encoder codes whole macroblocks. */
	size->coded_width = (size->width + 15U) & ~15U;
	size->coded_height = (size->height + 15U) & ~15U;
}

/*
 * Sets the header of a message of a type and a whole size.
 */
void
record_header_set(
	struct record_header *header,
	unsigned type,
	size_t size)
{
	/* Every message says what it is, how long it is and which version wrote it. */
	header->type = (uint16_t)type;
	header->size = (uint16_t)size;
	header->version = RECORD_VERSION;
}

/*
 * Sends the bytes of a message not yet sent, and its descriptor with the first
 * byte.
 */
int
record_send(
	int socket,
	const void *message,
	size_t *sent,
	int descriptor)
{
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	const struct record_header *head;
	struct cmsghdr *item;
	struct msghdr header;
	struct iovec vector;
	ssize_t count;

	/* The message's own header says how many bytes it has. */
	head = message;

	/* Sends until the whole message went or the socket would make the caller wait. */
	while (*sent < head->size) {
		memset(&header, 0, sizeof(header));
		vector.iov_base = (unsigned char *)message + *sent;
		vector.iov_len = head->size - *sent;
		header.msg_iov = &vector;
		header.msg_iovlen = 1;

		/* The descriptor goes once, beside the first byte. */
		if (*sent == 0U && descriptor >= 0) {
			memset(&control, 0, sizeof(control));
			header.msg_control = control.space;
			header.msg_controllen = sizeof(control.space);
			item = CMSG_FIRSTHDR(&header);
			item->cmsg_level = SOL_SOCKET;
			item->cmsg_type = SCM_RIGHTS;
			item->cmsg_len = CMSG_LEN(sizeof(int));
			memcpy(CMSG_DATA(item), &descriptor, sizeof(descriptor));
		}

		/* Writes what fits, without a signal for a closed peer. */
		count = sendmsg(socket, &header, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (count < 0 && errno == EINTR)
			continue;

		/* A full socket is waited out later rather than here. */
		if (count < 0 &&
		    (errno == EAGAIN ||
		     errno == EWOULDBLOCK))
			return EAGAIN;

		/* Any other failure is the caller's to report. */
		if (count < 0)
			return errno;

		/* The next write starts where this one stopped. */
		*sent += (size_t)count;
	}

	/* Succeeded: the whole message is in the socket. */
	return 0;
}

/*
 * Empties a reader.
 */
void
record_reader_start(
	struct record_reader *reader)
{
	/* No bytes and no descriptors are held. */
	memset(reader, 0, sizeof(*reader));
}

/*
 * Reads what the socket holds without waiting.
 */
int
record_reader_fill(
	struct record_reader *reader,
	int socket)
{
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int) * RECORD_SLOTS_MAX)];
	} control;
	struct msghdr header;
	struct iovec vector;
	ssize_t count;
	int error;

	/* A full buffer holds a whole message, which the caller takes first. */
	if (reader->used == sizeof(reader->buffer.bytes))
		return 1;

	/* The bytes go after what is held, the descriptors into the control room. */
	memset(&header, 0, sizeof(header));
	memset(&control, 0, sizeof(control));
	vector.iov_base = reader->buffer.bytes + reader->used;
	vector.iov_len = sizeof(reader->buffer.bytes) - reader->used;
	header.msg_iov = &vector;
	header.msg_iovlen = 1;
	header.msg_control = control.space;
	header.msg_controllen = sizeof(control.space);

	/* Takes what is there; an interrupted or empty read is nothing yet. */
	count = recvmsg(socket, &header, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
	if (count < 0 &&
	    (errno == EINTR ||
	     errno == EAGAIN ||
	     errno == EWOULDBLOCK))
		return 0;

	/* A broken socket ends the talk. */
	if (count < 0)
		return -1;

	/* Keeps the descriptors before the end is looked at, so that none leaks. */
	error = record_keep_descriptors(reader, &header);
	if (error != 0)
		return -1;

	/* The other side closed the socket. */
	if (count == 0)
		return -1;

	/* The bytes are held until they make whole messages. */
	reader->used += (size_t)count;

	/* Succeeded: bytes came. */
	return 1;
}

/*
 * Takes the next whole message, checked.
 */
int
record_reader_next(
	struct record_reader *reader,
	int to_recorder,
	union record_message *message,
	int *descriptor)
{
	struct record_header head;
	size_t fixed;
	size_t size;
	unsigned index;
	const char *path;
	const char *end;

	/* No descriptor until a SLOT takes one. */
	*descriptor = -1;

	/* A header first. */
	if (reader->used < sizeof(head))
		return 0;

	/* Copies the header out, which the buffer may hold at any alignment. */
	memcpy(&head, reader->buffer.bytes, sizeof(head));

	/* A message of another version, type or size ends the talk. */
	if (head.version != RECORD_VERSION)
		return -1;

	/* The size covers the header at least and fits the room a message has. */
	size = head.size;
	if (size < sizeof(head) || size > RECORD_MESSAGE_MAX)
		return -1;

	/* A type this direction does not take ends the talk. */
	fixed = record_type_size(head.type, to_recorder);
	if (fixed == 0U)
		return -1;

	/* Only DONE carries more than its structure: the path. */
	if (head.type == RECORD_DONE) {
		if (size <= fixed)
			return -1;
	} else if (size != fixed) {
		return -1;
	}

	/* The rest has not come yet. */
	if (reader->used < size)
		return 0;

	/* Copies the message out and moves what follows it to the front. */
	memcpy(message->bytes, reader->buffer.bytes, size);
	reader->used -= size;
	memmove(reader->buffer.bytes, reader->buffer.bytes + size, reader->used);

	/* DONE's path must end inside the message. */
	if (head.type == RECORD_DONE) {
		path = (const char *)message->bytes + fixed;
		end = memchr(path, '\0', size - fixed);
		if (end == NULL)
			return -1;
	}

	/* SLOT takes the oldest descriptor; a SLOT without one is broken. */
	if (head.type == RECORD_SLOT) {
		if (reader->held == 0U)
			return -1;

		/* The oldest descriptor goes to this SLOT, and the others move up. */
		*descriptor = reader->descriptors[0];
		reader->held--;
		for (index = 0U; index < reader->held; index++)
			reader->descriptors[index] = reader->descriptors[index + 1U];
	}

	/* Succeeded: the message is the caller's. */
	return 1;
}

/*
 * Closes the descriptors no message took.
 */
void
record_reader_close(
	struct record_reader *reader)
{
	unsigned index;

	/* Each descriptor held is this process's own copy. */
	for (index = 0U; index < reader->held; index++)
		(void)close(reader->descriptors[index]);

	/* Nothing is held any more. */
	reader->held = 0U;
}

/* The size of the structure of a type in one direction, or 0 for a type that does not go that way. */
static size_t
record_type_size(
	unsigned type,
	int to_recorder)
{
	/* The compositor's messages. */
	if (to_recorder) {
		if (type == RECORD_START)
			return sizeof(struct record_start);

		/* A picture written into a slot. */
		if (type == RECORD_PICTURE)
			return sizeof(struct record_picture);

		/* The end of the recording. */
		if (type == RECORD_STOP)
			return sizeof(struct record_stop);

		/* A type the compositor does not send. */
		return 0U;
	}

	/* The recorder's messages. */
	if (type == RECORD_SLOT)
		return sizeof(struct record_slot);

	/* The answer that the encoder is open. */
	if (type == RECORD_READY)
		return sizeof(struct record_ready);

	/* A slot given back. */
	if (type == RECORD_FREE)
		return sizeof(struct record_free);

	/* The recording so far. */
	if (type == RECORD_STATUS)
		return sizeof(struct record_status);

	/* The end of the file. */
	if (type == RECORD_DONE)
		return sizeof(struct record_done);

	/* A type this direction does not have. */
	return 0U;
}

/* Keeps the descriptors that came with a read; more than the slots, or a cut control room, is broken. */
static int
record_keep_descriptors(
	struct record_reader *reader,
	struct msghdr *header)
{
	struct cmsghdr *item;
	const unsigned char *data;
	size_t count;
	size_t index;
	int descriptor;
	int error;

	/* Walks the control messages for descriptors. */
	error = 0;
	for (item = CMSG_FIRSTHDR(header); item != NULL; item = CMSG_NXTHDR(header, item)) {
		if (item->cmsg_level != SOL_SOCKET || item->cmsg_type != SCM_RIGHTS)
			continue;

		/* Takes each descriptor this control message carries. */
		data = CMSG_DATA(item);
		count = (item->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		for (index = 0U; index < count; index++) {
			memcpy(&descriptor, data + index * sizeof(int), sizeof(descriptor));

			/* A descriptor beyond the slots is closed and the talk is over. */
			if (reader->held == RECORD_SLOTS_MAX) {
				(void)close(descriptor);
				error = EPROTO;
				continue;
			}

			/* Kept for the SLOT it belongs to. */
			reader->descriptors[reader->held] = descriptor;
			reader->held++;
		}
	}

	/* A control room cut short lost descriptors. */
	if ((header->msg_flags & MSG_CTRUNC) != 0)
		return EPROTO;

	/* Succeeded unless there were too many. */
	return error;
}
