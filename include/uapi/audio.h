/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OSS-style audio requests for /dev/dspN and /dev/mixerN.
 *
 * The names follow OSS soundcard.h, but the encoding is zedBSD's own and
 * no OSS binary compatibility is intended.  The kernel accepts only the
 * formats the hardware takes; it neither converts nor mixes.
 */

#ifndef KERN_UAPI_AUDIO_H
#define KERN_UAPI_AUDIO_H

#include <stdint.h>
#include <uapi/ioctl.h>

#define KERN_AUDIO_IOC_GROUP		'A'

/* Sample encodings. */
#define KERN_AUDIO_FORMAT_S16_LE	1U
#define KERN_AUDIO_FORMAT_S32_LE	2U
#define KERN_AUDIO_FORMAT_S24_3LE	3U
#define KERN_AUDIO_FORMAT_S24_LE	4U
#define KERN_AUDIO_FORMAT_U8		5U

/* One exact hardware format; reserved must be zero. */
struct audio_format {
	uint32_t format;
	uint32_t channels;
	uint32_t rate;
	uint32_t reserved;
};

/* The ring shape chosen by the framework; a frame of the format GET_FORMAT reports. */
struct audio_buffer_info {
	uint32_t fragment_bytes;
	uint32_t fragment_count;
	uint32_t bytes_per_frame;
	uint32_t reserved;
};

/*
 * Immediate room (playback) or data (capture), in the manner of OSS
 * audio_buf_info.  transferred counts every byte the hardware moved
 * since open; underruns and overruns count since open.
 */
struct audio_space {
	uint32_t fragments;
	uint32_t fragment_bytes;
	uint32_t bytes;
	uint32_t reserved;
	uint64_t transferred;
	uint32_t underruns;
	uint32_t overruns;
};

/* Volume in percent; 0..100 per channel and a mute flag of 0 or 1. */
struct audio_volume {
	uint32_t left;
	uint32_t right;
	uint32_t muted;
	uint32_t reserved;
};

/*
 * Formats.  Each direction of a device has its own list of the formats the
 * hardware takes, and its own format; an open starts with each list's
 * first.  SET_FORMAT sets the format of each direction of the open whose
 * list has it, so a direction that lacks it keeps its own; it fails with
 * EINVAL, giving back the format in effect, when none of them has it.
 * GET_FORMAT reports the playback's format, or the capture's on an open
 * without playback.  GET_IFORMAT and SET_IFORMAT read and set the
 * capture's alone (EBADF on an open without capture).  A direction that
 * would change while it runs or holds data refuses with EBUSY.
 */
#define KERN_AUDIO_GET_FORMAT	_IOR(KERN_AUDIO_IOC_GROUP, 1, struct audio_format)
#define KERN_AUDIO_SET_FORMAT	_IOWR(KERN_AUDIO_IOC_GROUP, 2, struct audio_format)
#define KERN_AUDIO_GET_BUFFER	_IOR(KERN_AUDIO_IOC_GROUP, 3, struct audio_buffer_info)
#define KERN_AUDIO_GET_OSPACE	_IOR(KERN_AUDIO_IOC_GROUP, 4, struct audio_space)
#define KERN_AUDIO_GET_ISPACE	_IOR(KERN_AUDIO_IOC_GROUP, 5, struct audio_space)
#define KERN_AUDIO_DRAIN	_IO(KERN_AUDIO_IOC_GROUP, 6)
#define KERN_AUDIO_FLUSH	_IO(KERN_AUDIO_IOC_GROUP, 7)

/*
 * Bytes written but not yet played: the write position minus the
 * hardware position.  Hardware FIFO and codec latency are not included.
 */
#define KERN_AUDIO_GET_DELAY	_IOR(KERN_AUDIO_IOC_GROUP, 8, uint32_t)

/*
 * Memory-mapped streaming, in the manner of OSS mmap.
 *
 * A direction may map its ring with mmap(fd, 0, mmap_bytes, ...) before
 * read or write has moved it; read or write of that direction is then
 * refused with EBUSY until close.  As in OSS, PROT_WRITE maps the playback
 * ring and PROT_READ alone the capture ring.  A device opened write-only
 * cannot be mapped, so playback maps from an O_RDWR open.  SET_TRIGGER starts and stops a mapped
 * direction.  GET_OPTR and GET_IPTR report the frontier: for playback the
 * position up to which the device has taken the mapping's bytes, for
 * capture the position up to which the mapping holds captured bytes.  The
 * mapping is the framework's ring itself.  The kernel does not silence what
 * the device has taken from it: a writer fills ahead of the frontier and
 * silences the bytes behind it.
 */
#define KERN_AUDIO_CAP_MMAP		0x1U
#define KERN_AUDIO_CAP_TRIGGER		0x2U

#define KERN_AUDIO_TRIGGER_OUTPUT	0x1U
#define KERN_AUDIO_TRIGGER_INPUT	0x2U

/*
 * What the stream node can do, and the mapping's shape.  mmap_lead_bytes,
 * how far the playback frontier runs ahead of the hardware, is zero.
 */
struct audio_caps {
	uint32_t caps;
	uint32_t mmap_bytes;
	uint32_t mmap_lead_bytes;
	uint32_t reserved;
};

/*
 * The frontier of a mapped direction, in the manner of OSS count_info:
 * bytes since the trigger, whole fragments it moved since the previous
 * request of this kind, and its offset within the mapping.
 */
struct audio_mmap_position {
	uint64_t bytes;
	uint32_t fragments;
	uint32_t offset;
};

#define KERN_AUDIO_GET_CAPS	_IOR(KERN_AUDIO_IOC_GROUP, 9, struct audio_caps)
#define KERN_AUDIO_GET_OPTR	_IOR(KERN_AUDIO_IOC_GROUP, 10, struct audio_mmap_position)
#define KERN_AUDIO_GET_IPTR	_IOR(KERN_AUDIO_IOC_GROUP, 11, struct audio_mmap_position)
#define KERN_AUDIO_SET_TRIGGER	_IOW(KERN_AUDIO_IOC_GROUP, 12, uint32_t)
#define KERN_AUDIO_GET_IFORMAT	_IOR(KERN_AUDIO_IOC_GROUP, 13, struct audio_format)
#define KERN_AUDIO_SET_IFORMAT	_IOWR(KERN_AUDIO_IOC_GROUP, 14, struct audio_format)

/*
 * One of a direction's formats, by its place in the driver's list: the
 * caller sets direction and index and asks for 0, 1, 2 and so on until
 * ENOENT; a direction the device does not have answers ENOENT at index 0,
 * and an unknown direction EINVAL.  It changes nothing and works on any
 * open, whichever directions it has.
 */
#define KERN_AUDIO_DIRECTION_PLAYBACK	0U
#define KERN_AUDIO_DIRECTION_CAPTURE	1U

struct audio_format_entry {
	uint32_t direction;
	uint32_t index;
	struct audio_format format;
};

#define KERN_AUDIO_GET_FORMAT_ENTRY	_IOWR(KERN_AUDIO_IOC_GROUP, 15, struct audio_format_entry)

#define KERN_AUDIO_GET_VOLUME	_IOR(KERN_AUDIO_IOC_GROUP, 16, struct audio_volume)
#define KERN_AUDIO_SET_VOLUME	_IOW(KERN_AUDIO_IOC_GROUP, 17, struct audio_volume)

#endif
