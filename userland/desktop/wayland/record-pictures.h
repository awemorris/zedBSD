/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pictures of a screen recording: the drawn frames copied into two
 * images (grabs), turned into NV12 by the GPU on a lane of its own, and put
 * into the slots the recorder gave.
 *
 * A grab is free, in the frame being drawn (its copy is recorded into the
 * frame's list), ready once that frame completed, on the lane, or kept as
 * the last picture sent, which is sent again while nothing changes.  A slot
 * is the compositor's, on the lane, or the recorder's until it gives it
 * back.  Nothing is queued: with no grab or no slot free a picture is
 * dropped, and of the pictures waiting for a slot only the newest is kept.
 *
 * Only the main thread calls these functions; the lane's thread runs the
 * GPU's conversion and the copy into shared memory, and waits for them.
 * Nothing here waits on the main thread but kwl_record_pictures_close, which
 * is called when the lane has nothing left or where waiting is allowed (the
 * GPU's loss, the session's end).
 */

#ifndef KWL_RECORD_PICTURES_H
#define KWL_RECORD_PICTURES_H

#include "draw-list.h"
#include "record-nv12.h"

#include "userland/desktop/recorder/record-wire.h"

#include <vulkan/vulkan.h>

#include <pthread.h>
#include <stdint.h>

/* The images the drawn frames are copied into. */
#define KWL_RECORD_GRABS	2U

/*
 * The device the pictures are made on: the compositor's, and the lock its
 * queue's users hold around each submit.
 */
struct kwl_record_device {
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	pthread_mutex_t *queue_lock;
};

/* The pictures of one recording. */
struct kwl_record_pictures;

/* What is done with a picture a slot now holds: the slot and the picture's time (CLOCK_MONOTONIC, nanoseconds). */
typedef void kwl_record_send_fn(void *context, uint32_t slot, int64_t time_ns);

int kwl_record_pictures_open(const struct kwl_record_device *device, const struct kwl_nv12_size *size, VkFormat format, int wake_main, struct kwl_record_pictures **out);
int kwl_record_pictures_slot(struct kwl_record_pictures *pictures, const struct record_slot *slot, int descriptor);
int kwl_record_pictures_release(struct kwl_record_pictures *pictures, uint32_t index);
unsigned kwl_record_pictures_draw(struct kwl_record_pictures *pictures, struct kwl_list *command, VkImage source, VkImageLayout layout, uint32_t width, uint32_t height);
void kwl_record_pictures_drawn(struct kwl_record_pictures *pictures, unsigned grab, int failed, int64_t time_ns);
void kwl_record_pictures_take(struct kwl_record_pictures *pictures, kwl_record_send_fn *send, void *context);
int kwl_record_pictures_resend(struct kwl_record_pictures *pictures, int64_t time_ns);
unsigned kwl_record_pictures_drawable(const struct kwl_record_pictures *pictures);
unsigned kwl_record_pictures_in_flight(const struct kwl_record_pictures *pictures);
unsigned kwl_record_pictures_waiting(const struct kwl_record_pictures *pictures);
unsigned kwl_record_pictures_replaced(struct kwl_record_pictures *pictures);
int kwl_record_pictures_error(const struct kwl_record_pictures *pictures);
void kwl_record_pictures_close(struct kwl_record_pictures *pictures);

#endif
