/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the compositor and /usr/libexec/keiland-recorder say to each other over
 * a SOCK_STREAM socketpair.
 *
 * Both are of one build, so there is one version; a message of another version
 * or an unknown type ends the recording.  Every message is a header and
 * size - 8 bytes more, at most RECORD_MESSAGE_MAX in all.  Integers are the
 * machine's.
 *
 * The compositor sends START, then a PICTURE for each slot it has written and
 * STOP at the end.  The recorder answers START with one SLOT (and its file
 * descriptor) for each slot and READY, after which every slot is the
 * compositor's.  A slot the compositor sends in a PICTURE is the recorder's
 * until the recorder gives a slot back in FREE.  STATUS comes while the
 * recording runs and DONE once, at its end.
 *
 * A shared-memory slot holds an NV12 picture of the coded size of READY, its
 * planes where SLOT says; the rows and columns past the visible size repeat
 * the last one.  A GPU slot is memory of the encoder's device, to be imported
 * with the descriptor, the memory type and the size of SLOT.
 */

#ifndef RECORDER_RECORD_WIRE_H
#define RECORDER_RECORD_WIRE_H

#include <stddef.h>
#include <stdint.h>

/* The version of the messages, the largest message, and the most slots. */
#define RECORD_VERSION		1U
#define RECORD_MESSAGE_MAX	2048U
#define RECORD_SLOTS_MAX	8U

/* The environment variable that names the recorder's socket. */
#define RECORD_SOCKET_VARIABLE	"RECORD_SOCKET"

/*
 * With this variable set to 1 the recorder only tries the hardware encoder and
 * ends: 0 when this machine can record, RECORD_PROBE_UNUSABLE when it cannot.
 */
#define RECORD_PROBE_VARIABLE	"RECORD_PROBE"
#define RECORD_PROBE_UNUSABLE	3

/* The messages from the compositor to the recorder. */
#define RECORD_START		1U
#define RECORD_PICTURE		2U
#define RECORD_STOP		3U

/* The messages from the recorder to the compositor. */
#define RECORD_SLOT		16U
#define RECORD_READY		17U
#define RECORD_FREE		18U
#define RECORD_STATUS		19U
#define RECORD_DONE		20U

/* The bits of record_start.flags: software encoding is allowed; the system's sound and the microphone are recorded. */
#define RECORD_ALLOW_SOFTWARE	0x1U
#define RECORD_SYSTEM_SOUND	0x2U
#define RECORD_MICROPHONE	0x4U

/*
 * The bits of record_done.flags: the system's sound, or the microphone, was
 * asked for and is missing from all or part of the file; the file was moved or
 * renamed, or removed, while it was written (the path of DONE is then empty).
 */
#define RECORD_DONE_SYSTEM_PARTIAL	0x1U
#define RECORD_DONE_MICROPHONE_PARTIAL	0x2U
#define RECORD_DONE_MOVED		0x4U
#define RECORD_DONE_DELETED		0x8U

/* The free room of the file's disk below which the person is warned, and below which no recording starts or goes on. */
#define RECORD_DISK_LOW_BYTES	1000000000ULL
#define RECORD_DISK_STOP_BYTES	300000000ULL

/* The kinds of record_slot.kind: memory of the encoder's GPU, or shared memory the CPU reads. */
#define RECORD_SLOT_GPU		1U
#define RECORD_SLOT_SHARED	2U

/* The start of every message: its type, its whole size in bytes, and RECORD_VERSION. */
struct record_header {
	uint16_t type;
	uint16_t size;
	uint32_t version;
};

/*
 * Starts a recording of pictures of width by height, shrunk so that the longer
 * side is at most longest (0: as they are), rate pictures a second at most.
 * The uuids are the compositor's device's (all zero: any).
 */
struct record_start {
	struct record_header header;
	uint32_t width;
	uint32_t height;
	uint32_t longest;
	uint32_t rate;
	uint32_t flags;
	uint32_t reserved;
	uint8_t device_uuid[16];
	uint8_t driver_uuid[16];
};

/* The picture in slot was shown at time_ns (CLOCK_MONOTONIC); the slot is the recorder's now. */
struct record_picture {
	struct record_header header;
	uint32_t slot;
	uint32_t reserved;
	int64_t time_ns;
};

/* The recording ends at time_ns (CLOCK_MONOTONIC). */
struct record_stop {
	struct record_header header;
	int64_t time_ns;
};

/*
 * One slot: its index and kind, the memory type (GPU) and bytes of its memory,
 * and where the Y plane (offset[0], pitch[0] bytes a row) and the CbCr plane
 * (offset[1], pitch[1]) are.  One descriptor comes with the message.
 */
struct record_slot {
	struct record_header header;
	uint32_t index;
	uint32_t kind;
	uint32_t memory_type;
	uint32_t reserved;
	uint64_t bytes;
	uint64_t offset[2];
	uint64_t pitch[2];
};

/* The encoder is open: the slots, whether it is hardware, and the size the pictures are recorded in. */
struct record_ready {
	struct record_header header;
	uint32_t slots;
	uint32_t hardware;
	uint32_t width;
	uint32_t height;
	uint32_t coded_width;
	uint32_t coded_height;
};

/* The slot is the compositor's again. */
struct record_free {
	struct record_header header;
	uint32_t index;
	uint32_t reserved;
};

/* The recording so far: the file's bytes, its pictures' length, the pictures, the quantizer (0: the encoder's own) and the disk's free bytes (UINT64_MAX: unknown). */
struct record_status {
	struct record_header header;
	uint64_t bytes;
	int64_t duration_us;
	uint32_t pictures;
	uint32_t quantizer;
	uint64_t disk_free;
};

/*
 * The end: 0 or an errno value, what of the sound asked for is missing and
 * what became of the file's name (RECORD_DONE_*), and the file's length in
 * time and bytes.  The file's path, NUL-terminated, follows the structure
 * (empty: no file was kept, or it was moved or removed).
 */
struct record_done {
	struct record_header header;
	int32_t error;
	uint32_t flags;
	int64_t duration_us;
	uint64_t bytes;
};

/* Room for any message, aligned for every one of them. */
union record_message {
	struct record_header header;
	struct record_start start;
	struct record_picture picture;
	struct record_stop stop;
	struct record_slot slot;
	struct record_ready ready;
	struct record_free free;
	struct record_status status;
	struct record_done done;
	unsigned char bytes[RECORD_MESSAGE_MAX];
};

/* Both sides are one build, so the sizes are only kept from changing by accident. */
_Static_assert(sizeof(struct record_header) == 8, "record header");
_Static_assert(sizeof(struct record_start) == 64, "record start");
_Static_assert(sizeof(struct record_picture) == 24, "record picture");
_Static_assert(sizeof(struct record_stop) == 16, "record stop");
_Static_assert(sizeof(struct record_slot) == 64, "record slot");
_Static_assert(sizeof(struct record_ready) == 32, "record ready");
_Static_assert(sizeof(struct record_free) == 16, "record free");
_Static_assert(sizeof(struct record_status) == 40, "record status");
_Static_assert(sizeof(struct record_done) == 32, "record done");
_Static_assert(sizeof(union record_message) == RECORD_MESSAGE_MAX, "record message");

/* The size a picture is recorded in: what is seen, and the encoder's multiple of 16. */
struct record_size {
	uint32_t width;
	uint32_t height;
	uint32_t coded_width;
	uint32_t coded_height;
};

/*
 * The bytes of a socket not yet taken as messages, and the descriptors that
 * came with them, in order.  One reader reads one socket.
 */
struct record_reader {
	union record_message buffer;
	size_t used;
	int descriptors[RECORD_SLOTS_MAX];
	unsigned held;
};

/* Fits a picture of width by height into the size it is recorded in (longest 0: no limit). */
void record_fit(uint32_t width, uint32_t height, uint32_t longest, struct record_size *size);

/* Sets the header of a message of a type and a whole size. */
void record_header_set(struct record_header *header, unsigned type, size_t size);

/*
 * Sends the bytes of a message not yet sent, from *sent, with descriptor (-1:
 * none) beside its first byte.  Returns 0 once all of it went; EAGAIN when the
 * socket is full (*sent keeps the place); an errno value.
 */
int record_send(int socket, const void *message, size_t *sent, int descriptor);

/* Empties a reader. */
void record_reader_start(struct record_reader *reader);

/* Reads what the socket holds without waiting.  Returns 1 when bytes came, 0 when none waited, -1 when the socket ended or broke. */
int record_reader_fill(struct record_reader *reader, int socket);

/*
 * Takes the next whole message, checked: its version, its type (one the
 * recorder receives when to_recorder is 1, one the compositor receives when 0)
 * and its size.  *descriptor is SLOT's descriptor (the caller closes it), -1
 * otherwise.  Returns 1 with a message, 0 when none is whole yet, -1 when the
 * other side broke the protocol.
 */
int record_reader_next(struct record_reader *reader, int to_recorder, union record_message *message, int *descriptor);

/* Closes the descriptors no message took. */
void record_reader_close(struct record_reader *reader);

#endif
