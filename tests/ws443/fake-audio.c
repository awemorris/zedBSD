/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake audio framework.  See fake-audio.h.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <kern/lock.h>

#include "fake-audio.h"
#include "fake-kern.h"

#define FREED_MAX	64U

struct fake_stream {
	int open;
	int running;
	void *ring;
	struct drv_dma_buffer buffer;
	uint64_t interrupts;
	uint64_t hardware;
	uint64_t application;
	unsigned underruns;
	int underrun_active;
	struct audio_format format;
};

struct drv_audio_device {
	const struct drv_audio_ops *ops;
	void *private_data;
	struct drv_dma_device *dma;
	struct spinlock lock;
	int gone;
	int consumed;
	struct fake_stream stream[2];
};

static struct drv_audio_device device;
static int registered;
static unsigned register_count;
static unsigned busy_left;
static struct {
	uint64_t start;
	uint64_t end;
} freed[FREED_MAX];
static unsigned freed_count;

void
fake_audio_reset(void)
{
	unsigned index;

	for (index = 0; index < 2; index++)
		free(device.stream[index].ring);
	memset(&device, 0, sizeof(device));
	registered = 0;
	register_count = 0;
	busy_left = 0;
	freed_count = 0;
}

void
fake_audio_busy_unregisters(
	unsigned count)
{
	busy_left = count;
}

int
fake_audio_registered(void)
{
	return registered;
}

unsigned
fake_audio_register_count(void)
{
	return register_count;
}

int
drv_audio_register(
	const struct drv_audio_ops *ops,
	void *private_data,
	struct drv_dma_device *dma,
	struct drv_audio_device **result)
{
	if (ops == NULL || result == NULL)
		return EINVAL;
	if (registered) {
		fake_fail(__FILE__, __LINE__, "a second device registered");
		return EBUSY;
	}
	memset(&device, 0, sizeof(device));
	device.ops = ops;
	device.private_data = private_data;
	device.dma = dma;
	spin_init(&device.lock, LOCK_RANK_DEVICE, "audio-device");
	registered = 1;
	register_count++;
	*result = &device;
	return 0;
}

int
drv_audio_unregister(
	struct drv_audio_device *handle)
{
	if (handle == NULL)
		return EINVAL;
	if (handle->consumed || !registered) {
		fake_fail(__FILE__, __LINE__, "unregister of a handle that is "
			  "already gone");
		return EINVAL;
	}
	if (busy_left != 0 || handle->stream[0].open ||
	    handle->stream[1].open) {
		if (busy_left != 0)
			busy_left--;
		return EBUSY;
	}
	handle->consumed = 1;
	registered = 0;
	return 0;
}

void
drv_audio_disconnect(
	struct drv_audio_device *handle)
{
	if (handle == NULL || handle->consumed) {
		fake_fail(__FILE__, __LINE__, "disconnect of a handle that is "
			  "gone");
		return;
	}
	handle->gone = 1;
}

/*
 * Brings the framework's hardware position up to date, with the floor and
 * the lead the real framework uses.  The device lock is held.
 */
static void
sync_locked(
	struct drv_audio_device *handle,
	int capture)
{
	struct fake_stream *stream;
	uint64_t floor;
	uint64_t measured;
	uint32_t offset;
	uint32_t lead;

	stream = &handle->stream[capture != 0];
	if (!stream->running)
		return;
	offset = handle->ops->position(handle->private_data, capture);
	offset %= FAKE_AUDIO_RING_BYTES;
	floor = stream->interrupts * FAKE_AUDIO_FRAGMENT_BYTES;
	lead = (uint32_t)((offset + FAKE_AUDIO_RING_BYTES -
	    (uint32_t)(floor % FAKE_AUDIO_RING_BYTES)) %
	    FAKE_AUDIO_RING_BYTES);
	measured = floor;
	if (lead < FAKE_AUDIO_RING_BYTES - FAKE_AUDIO_FRAGMENT_BYTES)
		measured += lead;
	if (measured > stream->hardware)
		stream->hardware = measured;
	if (capture == 0) {
		if (stream->hardware >= stream->application) {
			if (!stream->underrun_active)
				stream->underruns++;
			stream->underrun_active = 1;
		} else {
			stream->underrun_active = 0;
		}
	}
}

void
drv_audio_interrupt(
	struct drv_audio_device *handle,
	int capture)
{
	struct fake_stream *stream;
	unsigned long irq;

	if (handle == NULL)
		return;
	if (handle->consumed) {
		fake_fail(__FILE__, __LINE__, "interrupt on an unregistered "
			  "device");
		return;
	}
	stream = &handle->stream[capture != 0];
	irq = spin_lock_irqsave(&handle->lock);
	if (!stream->running) {
		spin_unlock_irqrestore(&handle->lock, irq);
		return;
	}
	stream->interrupts++;
	sync_locked(handle, capture);
	spin_unlock_irqrestore(&handle->lock, irq);
}

void
fake_audio_interrupt(
	int capture)
{
	drv_audio_interrupt(&device, capture);
}

/*
 * Gives the stream its ring and calls prepare, as the framework does at the
 * open of the device.
 */
int
fake_audio_prepare(
	int capture)
{
	struct fake_stream *stream;
	int error;

	stream = &device.stream[capture != 0];
	if (!registered || device.gone)
		return ENODEV;
	if (stream->open) {
		fake_fail(__FILE__, __LINE__, "stream opened twice");
		return EBUSY;
	}
	if (posix_memalign(&stream->ring, 4096, FAKE_AUDIO_RING_BYTES) != 0) {
		stream->ring = NULL;
		return ENOMEM;
	}
	memset(stream->ring, 0, FAKE_AUDIO_RING_BYTES);
	memset(&stream->buffer, 0, sizeof(stream->buffer));
	stream->buffer.address = stream->ring;
	stream->buffer.device_address = (uint64_t)(uintptr_t)stream->ring;
	stream->buffer.size = FAKE_AUDIO_RING_BYTES;
	stream->open = 1;
	stream->interrupts = 0;
	stream->hardware = 0;
	stream->application = 0;
	stream->underrun_active = 0;
	memset(&stream->format, 0, sizeof(stream->format));
	if (device.ops->formats != NULL)
		stream->format = device.ops->formats[0];
	error = device.ops->prepare(device.private_data, capture,
				    &stream->format, &stream->buffer,
				    FAKE_AUDIO_FRAGMENT_BYTES,
				    FAKE_AUDIO_FRAGMENT_COUNT);
	if (error != 0) {
		free(stream->ring);
		stream->ring = NULL;
		stream->open = 0;
	}
	return error;
}

/*
 * Calls start for a stream that was prepared.  A start that fails frees the
 * ring without a stop, as the framework does.
 */
int
fake_audio_start(
	int capture)
{
	struct fake_stream *stream;
	unsigned long irq;
	int error;

	stream = &device.stream[capture != 0];
	if (!stream->open) {
		fake_fail(__FILE__, __LINE__, "start of a stream that is not "
			  "open");
		return EINVAL;
	}
	irq = spin_lock_irqsave(&device.lock);
	stream->running = 1;
	spin_unlock_irqrestore(&device.lock, irq);
	error = device.ops->start(device.private_data, capture);
	if (error != 0) {
		irq = spin_lock_irqsave(&device.lock);
		stream->running = 0;
		spin_unlock_irqrestore(&device.lock, irq);
		irq = spin_lock_irqsave(&device.lock);
		if (freed_count != FREED_MAX) {
			freed[freed_count].start = stream->buffer.device_address;
			freed[freed_count].end = stream->buffer.device_address +
			    FAKE_AUDIO_RING_BYTES;
			freed_count++;
		}
		spin_unlock_irqrestore(&device.lock, irq);
		free(stream->ring);
		stream->ring = NULL;
		stream->open = 0;
	}
	return error;
}

/*
 * Calls prepare again for a stream that is already open, with the ring it
 * has, as the framework does before every start.
 */
int
fake_audio_reprepare(
	int capture)
{
	struct fake_stream *stream;

	stream = &device.stream[capture != 0];
	if (!stream->open) {
		fake_fail(__FILE__, __LINE__, "prepare of a stream that is "
			  "not open");
		return EINVAL;
	}
	return device.ops->prepare(device.private_data, capture,
				   &stream->format, &stream->buffer,
				   FAKE_AUDIO_FRAGMENT_BYTES,
				   FAKE_AUDIO_FRAGMENT_COUNT);
}

/*
 * The volume of the device, as the framework's ioctl reaches it.
 */
int
fake_audio_volume_set(
	const struct audio_volume *volume)
{
	return device.ops->set_volume(device.private_data, volume);
}

int
fake_audio_volume_get(
	struct audio_volume *volume)
{
	return device.ops->get_volume(device.private_data, volume);
}

/*
 * Opens a stream the way /dev/dsp does: prepare and start follow one another
 * with no lock between.
 */
int
fake_audio_open(
	int capture)
{
	int error;

	error = fake_audio_prepare(capture);
	if (error != 0)
		return error;
	return fake_audio_start(capture);
}

void
fake_audio_close(
	int capture)
{
	struct fake_stream *stream;
	unsigned long irq;

	stream = &device.stream[capture != 0];
	if (!stream->open)
		return;
	if (stream->running) {
		device.ops->stop(device.private_data, capture);
		irq = spin_lock_irqsave(&device.lock);
		stream->running = 0;
		stream->interrupts = 0;
		spin_unlock_irqrestore(&device.lock, irq);
	}
	irq = spin_lock_irqsave(&device.lock);
	if (freed_count != FREED_MAX) {
		freed[freed_count].start = stream->buffer.device_address;
		freed[freed_count].end = stream->buffer.device_address +
		    FAKE_AUDIO_RING_BYTES;
		freed_count++;
	}
	spin_unlock_irqrestore(&device.lock, irq);
	free(stream->ring);
	stream->ring = NULL;
	stream->open = 0;
}

uint32_t
fake_audio_expected_fragment(
	int capture)
{
	return (uint32_t)(device.stream[capture != 0].interrupts %
	    FAKE_AUDIO_FRAGMENT_COUNT);
}

uint64_t
fake_audio_ring_bus(
	int capture)
{
	return device.stream[capture != 0].buffer.device_address;
}

void
fake_audio_check_position(
	int capture)
{
	struct fake_stream *stream;
	uint32_t offset;
	uint32_t floor_offset;

	stream = &device.stream[capture != 0];
	if (!stream->running) {
		fake_fail(__FILE__, __LINE__, "position of a stream that is "
			  "not running");
		return;
	}
	offset = device.ops->position(device.private_data, capture) %
	    FAKE_AUDIO_RING_BYTES;
	floor_offset = (uint32_t)((stream->interrupts *
	    FAKE_AUDIO_FRAGMENT_BYTES) % FAKE_AUDIO_RING_BYTES);
	if (offset / FAKE_AUDIO_FRAGMENT_BYTES !=
	    floor_offset / FAKE_AUDIO_FRAGMENT_BYTES)
		fake_fail(__FILE__, __LINE__, "position %u is not in the "
			  "framework's fragment %u", (unsigned)offset,
			  (unsigned)(floor_offset / FAKE_AUDIO_FRAGMENT_BYTES));
}

uint64_t
fake_audio_hardware(
	int capture)
{
	return device.stream[capture != 0].hardware;
}

unsigned
fake_audio_interrupts(
	int capture)
{
	unsigned long irq;
	unsigned count;

	/* The worker raises interrupts of its own while a controller is broken. */
	irq = spin_lock_irqsave(&device.lock);
	count = (unsigned)device.stream[capture != 0].interrupts;
	spin_unlock_irqrestore(&device.lock, irq);

	return count;
}

unsigned
fake_audio_underruns(
	int capture)
{
	return device.stream[capture != 0].underruns;
}

void
fake_audio_application_advance(
	int capture,
	uint64_t bytes)
{
	device.stream[capture != 0].application += bytes;
}

int
fake_audio_dma_live(
	void *context,
	uint64_t bus_address)
{
	unsigned index;
	const struct fake_stream *stream;

	(void)context;
	for (index = 0; index < 2; index++) {
		stream = &device.stream[index];
		if (stream->ring != NULL &&
		    bus_address >= stream->buffer.device_address &&
		    bus_address < stream->buffer.device_address +
		    FAKE_AUDIO_RING_BYTES)
			return 1;
	}
	for (index = 0; index < freed_count; index++) {
		if (bus_address >= freed[index].start &&
		    bus_address < freed[index].end)
			return 0;
	}
	return 1;
}

int
fake_audio_bdl_reader(
	void *context,
	uint64_t bdl_bus,
	uint64_t *entry_address)
{
	const uint8_t *bdl;

	(void)context;
	bdl = (const uint8_t *)(uintptr_t)bdl_bus;
	memcpy(entry_address, bdl, sizeof(*entry_address));
	return 0;
}
