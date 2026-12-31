/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * USB Audio Class streaming engine: a multi-URB Isochronous pipeline in which
 * each URB transfers in a buffer of its own and the worker thread copies
 * between that buffer and the audio ring, feedback endpoint handling, and
 * Bresenham rate generation.
 */

#include <drivers/audio/audio.h>
#include <drivers/usb/usb-audio.h>
#include <drivers/usb/usb.h>

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/waitq.h>
#include <drivers/kapi/sched-priority.h>
#include <uapi/errno.h>

/* Control transfer timeout for sample-rate requests. */
#define USB_AUDIO_CTRL_TIMEOUT_MS	1000U

/* Timeout when draining cancelled URBs during stop or disconnect. */
#define USB_AUDIO_DRAIN_MS		1000U

/* Retries for busy SET_INTERFACE transitions. */
#define USB_AUDIO_ALT_TRIES		10U
#define USB_AUDIO_ALT_STEP_MS		5U

/* Worker wake interval when waiting for completions. */
#define USB_AUDIO_WATCHDOG_MS		250U

/* Worker scheduling priority. */
#define USB_AUDIO_WORKER_PRIORITY	SCHED_PRIORITY_DEFAULT

/* The bytes a feedback transfer carries at most (10.14 in 3 bytes, 16.16 in 4). */
#define USB_AUDIO_FB_BYTES		4U

/* Wait before a failed submit is tried again. */
#define USB_AUDIO_RETRY_MS		1U

static const struct uac_as_alt *usb_audio_pick_alt(const struct usb_audio_stream *stream, const struct audio_format *format);
static int usb_audio_select_alt(struct usb_audio_stream *stream, unsigned setting);
static int usb_audio_set_sample_rate(struct usb_audio *audio, const struct uac_as_alt *alt, uint32_t rate);
static struct drv_usb_endpoint *usb_audio_find_ep(struct drv_usb_interface *iface, uint8_t ep_addr);
static int usb_audio_alloc_urbs(struct usb_audio_stream *stream);
static void usb_audio_free_urbs(struct usb_audio_stream *stream);
static int usb_audio_join_worker(struct usb_audio_stream *stream);
static void usb_audio_urb_cb(struct drv_usb_urb *urb, void *argument);
static void usb_audio_fb_cb(struct drv_usb_urb *urb, void *argument);
static void usb_audio_worker(void *argument);
static void usb_audio_process_urb(struct usb_audio_stream *stream, unsigned index);
static void usb_audio_process_fb(struct usb_audio_stream *stream);
static int usb_audio_submit_urb(struct usb_audio_stream *stream, unsigned index);
static int usb_audio_submit_fb(struct usb_audio_stream *stream);
static uint8_t *usb_audio_reserve_staging(struct drv_usb_urb *urb, size_t bytes, int *error);
static void usb_audio_note_submit_error(struct usb_audio_stream *stream, const char *what, unsigned index, int error);
static void usb_audio_advance_hw(struct usb_audio_stream *stream, uint32_t ring_bytes);
static int usb_audio_retire_urb(struct drv_usb_urb *urb);
static void usb_audio_sleep_ms(unsigned milliseconds);

/*
 * Initializes stream synchronization primitives.
 */
void
usb_audio_stream_init(
	struct usb_audio *audio,
	struct usb_audio_stream *stream,
	unsigned capture)
{
	/* Starts idle with its direction and its lock and wait queue. */
	kern_memset(stream, 0, sizeof(*stream));
	stream->audio = audio;
	stream->capture = capture;
	spin_init(&stream->lock, LOCK_RANK_DEVICE, "usb-audio stream");
	waitq_init(&stream->waitq, "usb-audio stream");

	/* Succeeded: the direction can be prepared. */
	return;
}

/*
 * Selects the exact matching native alternate setting, configures sample
 * rate, and binds the audio ring the worker copies to and from.
 */
int
usb_audio_stream_prepare(
	struct usb_audio_stream *stream,
	const struct audio_format *format,
	const struct drv_dma_buffer *buffer,
	uint32_t fragment_bytes,
	uint32_t fragment_count)
{
	const struct uac_as_alt *alt;
	unsigned long irq;
	int error;

	/* Refuses a call without a stream, format or ring. */
	if (stream == NULL || format == NULL || buffer == NULL || buffer->address == NULL)
		return EINVAL;

	/* A device that was pulled out cannot be prepared. */
	if (stream->audio->disconnected != 0U)
		return ENODEV;

	/* Only an alternate that carries the format as it is will do. */
	alt = usb_audio_pick_alt(stream, format);
	if (alt == NULL)
		return EINVAL;

	/* Selects the target alternate setting. */
	error = usb_audio_select_alt(stream, alt->alternate_setting);
	if (error != 0)
		return error;

	/* Programs the sample rate. */
	error = usb_audio_set_sample_rate(stream->audio, alt, format->rate);
	if (error != 0)
		return error;

	/* Binds the ring and starts its positions at zero. */
	irq = spin_lock_irqsave(&stream->lock);

	stream->active_alt = alt;
	stream->ring = (uint8_t *)buffer->address;
	stream->fragment_bytes = fragment_bytes;
	stream->fragment_count = fragment_count;
	stream->ring_bytes = fragment_bytes * fragment_count;
	stream->format = *format;
	stream->hw_pos = 0U;
	stream->submit_pos = 0U;
	stream->frag_accum = 0U;
	stream->prepared = 1U;

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Succeeded: stream prepared with native alternate and DMA ring. */
	return 0;
}

/*
 * Allocates URBs, starts the worker thread, and begins isochronous transfers.
 */
int
usb_audio_stream_start(
	struct usb_audio_stream *stream)
{
	const struct uac_as_alt *alt;
	unsigned long irq;
	uint32_t interval_shift;
	unsigned all_mask;
	int error;

	/* Refuses a stream that was never prepared. */
	if (stream == NULL || stream->prepared == 0U || stream->active_alt == NULL)
		return EINVAL;

	/* A device that was pulled out cannot start. */
	if (stream->audio->disconnected != 0U)
		return ENODEV;

	/* A stream already running needs nothing more. */
	if (stream->running != 0U)
		return 0;

	/* The alternate that prepare chose. */
	alt = stream->active_alt;

	/* Resolves the data endpoint. */
	stream->data_ep = usb_audio_find_ep(stream->usb_iface, alt->ep_address);
	if (stream->data_ep == NULL)
		return ENODEV;

	/* An asynchronous playback also has a feedback IN endpoint. */
	stream->fb_ep = NULL;
	if (stream->capture == 0U && alt->sync_ep_address != 0U)
		stream->fb_ep = usb_audio_find_ep(stream->usb_iface, alt->sync_ep_address);

	/* Computes packet rate and URB geometry for Full-Speed vs High-Speed. */
	if (stream->audio->speed == DRV_USB_SPEED_HIGH ||
	    stream->audio->speed == DRV_USB_SPEED_SUPER ||
	    stream->audio->speed == DRV_USB_SPEED_SUPER_PLUS) {
		stream->packet_count = USB_AUDIO_PACKETS_HS;
		interval_shift = 0U;

		/* bInterval is a power of two of microframes. */
		if (alt->ep_interval >= 1U && alt->ep_interval <= 4U)
			interval_shift = alt->ep_interval - 1U;

		/* 8000 microframes a second, one packet each interval. */
		stream->packets_per_sec = 8000U >> interval_shift;
	} else {
		stream->packet_count = USB_AUDIO_PACKETS_FS;
		stream->packets_per_sec = 1000U;
	}

	/* A shift that leaves no packets falls back to one per millisecond. */
	if (stream->packets_per_sec == 0U)
		stream->packets_per_sec = 1000U;

	/* Each URB holds a full packet for every packet slot. */
	stream->urb_bytes = (size_t)alt->ep_max_packet * stream->packet_count;
	if (stream->urb_bytes == 0U)
		return EINVAL;

	/* Initializes Bresenham and nominal feedback 16.16 fixed-point rate. */
	usb_audio_bresenham_init(&stream->bresenham, stream->format.rate, stream->packets_per_sec);
	stream->fb_nominal_q16 = (uint32_t)(((uint64_t)stream->format.rate << 16) / stream->packets_per_sec);
	stream->fb_rate_q16 = stream->fb_nominal_q16;
	stream->fb_accum_q16 = 0U;

	/* Allocates the URBs and their transfer buffers. */
	error = usb_audio_alloc_urbs(stream);
	if (error != 0) {
		usb_audio_free_urbs(stream);
		return error;
	}

	/* Marks every URB done, so the worker submits them all first. */
	all_mask = (1U << USB_AUDIO_URBS) - 1U;
	irq = spin_lock_irqsave(&stream->lock);

	stream->stopping = 0U;
	stream->submitting = 0U;
	stream->done_mask = all_mask;
	stream->submitted_mask = 0U;
	stream->next = 0U;
	stream->hw_pos = 0U;
	stream->submit_pos = 0U;
	stream->frag_accum = 0U;
	stream->fb_done = 0U;

	/* A feedback URB starts as done, to be submitted like the others. */
	if (stream->fb_urb != NULL)
		stream->fb_done = 1U;

	/* Nothing is in flight and nothing has failed yet. */
	stream->fb_submitted = 0U;
	stream->submit_errors = 0U;

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Creates the worker that runs the pipeline. */
	error = kthread_create(usb_audio_worker, stream, USB_AUDIO_WORKER_PRIORITY, &stream->worker);
	if (error != 0) {
		stream->worker = NULL;
		usb_audio_free_urbs(stream);
		return error;
	}

	/* Lets the worker go and records what was started. */
	stream->running = 1U;
	thread_start(stream->worker);
	kern_logf_debug(KERN_LOG_CLASS_USB,
			"usb-audio: %s: start %s alt=%u ep=0x%02x attr=0x%02x max=%u int=%u fb=0x%02x rate=%u pkts=%u/s\n",
			stream->audio->tag,
			stream->capture ? "IN" : "OUT",
			alt->alternate_setting,
			alt->ep_address,
			alt->ep_attributes,
			alt->ep_max_packet,
			alt->ep_interval,
			alt->sync_ep_address,
			stream->format.rate,
			stream->packets_per_sec);

	/* Succeeded: worker thread and URB pipeline active. */
	return 0;
}

/*
 * Stops the worker thread, cancels/drains URBs, and resets alternate 0.
 * Returns 0 or EBUSY if an URB did not retire from the HCD.
 */
int
usb_audio_stream_stop(
	struct usb_audio_stream *stream)
{
	unsigned long irq;
	unsigned submitting;
	unsigned index;
	unsigned retained;
	enum drv_usb_urb_status status;
	int join_error;
	int error;

	/* A missing stream has nothing to stop. */
	if (stream == NULL)
		return 0;

	/* An idle stream only needs its interface at alternate 0. */
	if (stream->running == 0U && stream->retained == 0U && stream->worker == NULL) {
		(void)usb_audio_select_alt(stream, 0U);
		return 0;
	}

	/* Signals worker to stop and forbids new submissions. */
	irq = spin_lock_irqsave(&stream->lock);

	stream->stopping = 1U;
	waitq_wake_all(&stream->waitq);

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Waits for any in-progress submission to finish before cancelling. */
	for (;;) {
		irq = spin_lock_irqsave(&stream->lock);

		submitting = stream->submitting;

		spin_unlock_irqrestore(&stream->lock, irq);

		/* No submit is between its admission and its end. */
		if (submitting == 0U)
			break;

		/* Lets the worker finish its submit. */
		usb_audio_sleep_ms(1U);
	}

	/* Cancels all pending data URBs. */
	for (index = 0U; index < USB_AUDIO_URBS; index++) {
		/* A slot that was never allocated has no URB. */
		if (stream->urbs[index] == NULL)
			continue;

		/* Only a URB still pending can be cancelled. */
		status = drv_usb_urb_status(stream->urbs[index]);
		if (status == DRV_USB_URB_PENDING)
			(void)drv_usb_urb_cancel(stream->urbs[index]);
	}

	/* Cancels a pending feedback URB too. */
	if (stream->fb_urb != NULL) {
		status = drv_usb_urb_status(stream->fb_urb);
		if (status == DRV_USB_URB_PENDING)
			(void)drv_usb_urb_cancel(stream->fb_urb);
	}

	/* Drains the data URBs and counts any still held by the HCD. */
	retained = 0U;
	for (index = 0U; index < USB_AUDIO_URBS; index++) {
		/* A slot that was never allocated has nothing to drain. */
		if (stream->urbs[index] == NULL)
			continue;

		/* A URB that does not drain stays with the controller. */
		error = drv_usb_urb_drain(stream->urbs[index], USB_AUDIO_DRAIN_MS);
		if (error != 0)
			retained++;
	}

	/* Counts the feedback URB the same way. */
	if (stream->fb_urb != NULL) {
		error = drv_usb_urb_drain(stream->fb_urb, USB_AUDIO_DRAIN_MS);
		if (error != 0)
			retained++;
	}

	/* Waits for the worker to leave. */
	join_error = usb_audio_join_worker(stream);
	if (join_error != 0)
		kern_logf("usb-audio: %s: worker join failed (%d)\n", stream->audio->tag, join_error);

	/* Gives the bandwidth back. */
	(void)usb_audio_select_alt(stream, 0U);
	stream->running = 0U;

	/* A URB the controller still holds keeps the URBs allocated. */
	if (retained != 0U) {
		stream->retained = retained;
		return EBUSY;
	}

	/* A worker that did not join keeps them too. */
	if (join_error != 0)
		return join_error;

	/* Every URB is back, so they can be freed. */
	stream->retained = 0U;
	usb_audio_free_urbs(stream);

	/* Succeeded: stream stopped and resources released. */
	return 0;
}

/*
 * Returns the current hardware byte offset within the DMA ring.
 */
uint32_t
usb_audio_stream_position(
	struct usb_audio_stream *stream)
{
	unsigned long irq;
	uint32_t pos;

	/* A missing stream is at the start of the ring. */
	if (stream == NULL)
		return 0U;

	/* Samples the position under the stream's lock. */
	irq = spin_lock_irqsave(&stream->lock);

	pos = stream->hw_pos;

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Succeeded: ring byte offset. */
	return pos;
}

/* Finds the exact native AudioStreaming alternate matching the requested PCM format. */
static const struct uac_as_alt *
usb_audio_pick_alt(
	const struct usb_audio_stream *stream,
	const struct audio_format *format)
{
	unsigned index;
	const struct uac_as_alt *alt;
	uint8_t want_subslot;
	uint8_t want_bits;
	uint8_t also_bits;
	int supported;

	/* S32_LE is a four-byte subslot of 32 or of 24 left-justified bits. */
	also_bits = 0U;
	if (format->format == KERN_AUDIO_FORMAT_U8) {
		want_subslot = 1U;
		want_bits = 8U;
	} else if (format->format == KERN_AUDIO_FORMAT_S16_LE) {
		want_subslot = 2U;
		want_bits = 16U;
	} else if (format->format == KERN_AUDIO_FORMAT_S24_3LE) {
		want_subslot = 3U;
		want_bits = 24U;
	} else if (format->format == KERN_AUDIO_FORMAT_S32_LE) {
		want_subslot = 4U;
		want_bits = 32U;
		also_bits = 24U;
	} else {
		return NULL;
	}

	/* Takes the first alternate that carries exactly this format and rate. */
	for (index = 0U; index < stream->alt_count; index++) {
		alt = &stream->alts[index];

		/* Only a PCM setting with a data endpoint can stream. */
		if (alt->is_pcm == 0U || alt->ep_address == 0U)
			continue;

		/* The channel count must match. */
		if ((uint32_t)alt->channels != format->channels)
			continue;

		/* So must the sample's size in the packet. */
		if (alt->subslot_size != want_subslot)
			continue;

		/* And its significant bits. */
		if (alt->bit_resolution != want_bits && (also_bits == 0U || alt->bit_resolution != also_bits))
			continue;

		/* And the rate. */
		supported = uac_desc_alt_supports_rate(alt, format->rate);
		if (supported != 0)
			return alt;
	}

	/* Reports that no setting carries the format. */
	return NULL;
}

/* Selects an alternate setting on the AudioStreaming interface. */
static int
usb_audio_select_alt(
	struct usb_audio_stream *stream,
	unsigned setting)
{
	unsigned attempt;
	int error;

	/* There is nothing to set without an interface or a device. */
	if (stream->usb_iface == NULL || stream->audio->disconnected != 0U)
		return 0;

	/* Tries again while the interface is busy. */
	error = 0;
	for (attempt = 0U; attempt < USB_AUDIO_ALT_TRIES; attempt++) {
		error = drv_usb_interface_set_alternate(stream->usb_iface, setting);

		/* A device that is gone needs no setting. */
		if (error == 0 || error == ENODEV) {
			error = 0;
			break;
		}

		/* Only a busy interface is worth another try. */
		if (error != EBUSY)
			return error;

		/* Gives the transition in progress time to end. */
		usb_audio_sleep_ms(USB_AUDIO_ALT_STEP_MS);
	}

	/* The interface stayed busy through every try. */
	if (error != 0)
		return error;

	/* Succeeded: the setting is selected. */
	return 0;
}

/* Sends SET_CUR to configure the endpoint (UAC 1.0) or Clock Source (UAC 2.0) rate. */
static int
usb_audio_set_sample_rate(
	struct usb_audio *audio,
	const struct uac_as_alt *alt,
	uint32_t rate)
{
	uint8_t buf[4];
	int error;

	/* UAC 1.0 sets the rate on the data endpoint. */
	if (audio->version == UAC_VERSION_1) {
		/* A fixed-rate endpoint takes no request. */
		if (alt->ep_freq_control == 0U)
			return 0;

		/* The rate is three bytes, little-endian. */
		buf[0] = (uint8_t)(rate & 0xffU);
		buf[1] = (uint8_t)((rate >> 8) & 0xffU);
		buf[2] = (uint8_t)((rate >> 16) & 0xffU);

		/* Sends the rate to the endpoint. */
		error = drv_usb_control(audio->device,
					DRV_USB_DIR_OUT | DRV_USB_REQUEST_CLASS | DRV_USB_RECIP_ENDPOINT,
					UAC1_SET_CUR,
					(uint16_t)(UAC_EP_SAMPLING_FREQ_CONTROL << 8),
					(uint16_t)alt->ep_address,
					buf,
					3U,
					USB_AUDIO_CTRL_TIMEOUT_MS,
					NULL);
		if (error != 0)
			return error;

		/* Succeeded: the endpoint runs at the rate. */
		return 0;
	}

	/* A UAC 2.0 path without a clock has no rate to set. */
	if (alt->clock_id == 0U)
		return 0;

	/* The rate is four bytes, little-endian. */
	buf[0] = (uint8_t)(rate & 0xffU);
	buf[1] = (uint8_t)((rate >> 8) & 0xffU);
	buf[2] = (uint8_t)((rate >> 16) & 0xffU);
	buf[3] = (uint8_t)((rate >> 24) & 0xffU);

	/* Sends the rate to the Clock Source. */
	error = drv_usb_control(audio->device,
				DRV_USB_DIR_OUT | DRV_USB_REQUEST_CLASS | DRV_USB_RECIP_INTERFACE,
				UAC2_CUR,
				(uint16_t)(UAC_CS_SAM_FREQ_CONTROL << 8),
				(uint16_t)(((uint16_t)alt->clock_id << 8) | audio->control_iface_num),
				buf,
				4U,
				USB_AUDIO_CTRL_TIMEOUT_MS,
				NULL);
	if (error != 0)
		return error;

	/* Succeeded: the clock runs at the rate. */
	return 0;
}

/* Finds an endpoint on an interface by its bEndpointAddress. */
static struct drv_usb_endpoint *
usb_audio_find_ep(
	struct drv_usb_interface *iface,
	uint8_t ep_addr)
{
	unsigned count;
	unsigned index;
	struct drv_usb_endpoint *ep;
	uint8_t address;

	/* Looks through the interface's current endpoints. */
	count = drv_usb_interface_endpoint_count(iface);
	for (index = 0U; index < count; index++) {
		ep = drv_usb_interface_endpoint(iface, index);
		if (ep == NULL)
			continue;

		/* This endpoint has the address. */
		address = drv_usb_endpoint_address(ep);
		if (address == ep_addr)
			return ep;
	}

	/* Reports that the setting has no such endpoint. */
	return NULL;
}

/*
 * Gives an URB the staging it transfers in, reserved with the host controller
 * so a submit needs no allocation.  Returns the staging, or NULL.  With NULL,
 * *error is 0 when the controller cannot reserve that much (the caller
 * supplies a buffer of its own) and an error value when the reservation failed.
 */
static uint8_t *
usb_audio_reserve_staging(
	struct drv_usb_urb *urb,
	size_t bytes,
	int *error)
{
	void *staging;
	size_t capacity;
	int reserve_error;

	/* No failure yet. */
	*error = 0;

	/* Asks the controller to keep a staging of this size. */
	reserve_error = drv_usb_urb_reserve_transfer(urb, bytes);
	if (reserve_error == EOPNOTSUPP || reserve_error == EMSGSIZE) {
		/* The controller has no reservation of this size. */
		return NULL;
	}

	/* Any other failure is the caller's error. */
	if (reserve_error != 0) {
		*error = reserve_error;
		return NULL;
	}

	/* Takes the staging the controller reserved. */
	capacity = 0U;
	staging = drv_usb_urb_reserved_buffer(urb, &capacity);
	if (staging == NULL) {
		/* A reservation without staging puts no limit on the buffer. */
		return NULL;
	}

	/* A staging smaller than asked breaks the controller's promise. */
	if (capacity < bytes) {
		*error = EIO;
		return NULL;
	}

	/* Succeeded: the URB's own staging. */
	return (uint8_t *)staging;
}

/* Allocates the data URBs and the optional feedback URB with their transfer buffers. */
static int
usb_audio_alloc_urbs(
	struct usb_audio_stream *stream)
{
	uint8_t *buffer;
	unsigned index;
	int error;

	/* Allocates each data URB and the buffer it transfers in. */
	for (index = 0U; index < USB_AUDIO_URBS; index++) {
		stream->urbs[index] = drv_usb_urb_alloc(stream->audio->device, stream->data_ep, stream->packet_count);
		if (stream->urbs[index] == NULL)
			return ENOMEM;

		/* The URB's reserved staging, or a block of ours when it has none. */
		buffer = usb_audio_reserve_staging(stream->urbs[index], stream->urb_bytes, &error);
		if (error != 0)
			return error;

		/* Records whose the buffer is, so only ours is freed. */
		if (buffer != NULL) {
			stream->urb_bufs[index] = buffer;
			stream->urb_buf_owned[index] = 0U;
		} else {
			buffer = (uint8_t *)kern_malloc(stream->urb_bytes);
			if (buffer == NULL)
				return ENOMEM;

			/* This block is ours to free. */
			stream->urb_bufs[index] = buffer;
			stream->urb_buf_owned[index] = 1U;
		}
	}

	/* An asynchronous playback also needs the feedback URB. */
	if (stream->fb_ep != NULL) {
		stream->fb_urb = drv_usb_urb_alloc(stream->audio->device, stream->fb_ep, 1U);
		if (stream->fb_urb == NULL)
			return ENOMEM;

		/* The feedback value is small enough for the stream's own bytes. */
		buffer = usb_audio_reserve_staging(stream->fb_urb, USB_AUDIO_FB_BYTES, &error);
		if (error != 0)
			return error;

		/* Without a staging the value arrives in the stream's bytes. */
		if (buffer == NULL)
			buffer = stream->fb_buf;

		/* Where the decoder reads the value from. */
		stream->fb_data = buffer;
	}

	/* Succeeded: every URB has its buffer. */
	return 0;
}

/* Frees all URBs owned by a stream, and the transfer buffers it allocated for them. */
static void
usb_audio_free_urbs(
	struct usb_audio_stream *stream)
{
	unsigned index;

	/* Frees each data URB and its buffer. */
	for (index = 0U; index < USB_AUDIO_URBS; index++) {
		/* A slot that was never allocated has no URB to free. */
		if (stream->urbs[index] != NULL)
			drv_usb_urb_free(stream->urbs[index]);

		/* The slot is empty again. */
		stream->urbs[index] = NULL;

		/* A reserved staging went with its URB; only a block of ours is freed. */
		if (stream->urb_buf_owned[index] != 0U)
			kern_free(stream->urb_bufs[index]);

		/* Forgets the buffer and whose it was. */
		stream->urb_bufs[index] = NULL;
		stream->urb_buf_owned[index] = 0U;
	}

	/* Frees the feedback URB. */
	if (stream->fb_urb != NULL) {
		drv_usb_urb_free(stream->fb_urb);
		stream->fb_urb = NULL;
	}

	/* The feedback's buffer went with it. */
	stream->fb_data = NULL;

	/* Succeeded: the stream holds no URB. */
	return;
}

/* Joins the worker thread once stopping is set. */
static int
usb_audio_join_worker(
	struct usb_audio_stream *stream)
{
	struct thread *worker;
	unsigned long irq;
	int error;

	/* A stream without a worker has none to join. */
	worker = stream->worker;
	if (worker == NULL)
		return 0;

	/* Wakes the worker so it sees it should stop. */
	irq = spin_lock_irqsave(&stream->lock);

	waitq_wake_all(&stream->waitq);

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Waits for the thread to reach its exit. */
	kern_thread_wait_exit(worker);

	/* Reaps the exited thread. */
	error = thread_wait(worker, NULL);
	if (error != 0)
		return error;

	/* Forgets the thread. */
	irq = spin_lock_irqsave(&stream->lock);

	stream->worker = NULL;

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Succeeded: the worker is gone. */
	return 0;
}

/* Isochronous data URB completion callback: only marks done bit and wakes worker. */
static void
usb_audio_urb_cb(
	struct drv_usb_urb *urb,
	void *argument)
{
	struct usb_audio_stream *stream;
	unsigned long irq;
	unsigned index;

	/* Ignores a completion without its stream. */
	stream = (struct usb_audio_stream *)argument;
	if (stream == NULL)
		return;

	/* Marks the URB done and wakes the worker, which handles it. */
	irq = spin_lock_irqsave(&stream->lock);

	/* Finds the slot of the completed URB. */
	for (index = 0U; index < USB_AUDIO_URBS; index++) {
		/* This is the URB that completed. */
		if (stream->urbs[index] == urb) {
			stream->done_mask |= (1U << index);
			break;
		}
	}

	/* The worker looks at the mask when it wakes. */
	waitq_wake_all(&stream->waitq);

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Succeeded: the completion is recorded. */
	return;
}

/* Feedback IN URB completion callback: only marks fb_done and wakes worker. */
static void
usb_audio_fb_cb(
	struct drv_usb_urb *urb,
	void *argument)
{
	struct usb_audio_stream *stream;
	unsigned long irq;

	/* There is one feedback URB, so the argument is enough. */
	(void)urb;

	/* Ignores a completion without its stream. */
	stream = (struct usb_audio_stream *)argument;
	if (stream == NULL)
		return;

	/* Marks the feedback done and wakes the worker. */
	irq = spin_lock_irqsave(&stream->lock);

	stream->fb_done = 1U;
	waitq_wake_all(&stream->waitq);

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Succeeded: the completion is recorded. */
	return;
}

/* Worker thread loop: processes completed URBs in ring order and resubmits. */
static void
usb_audio_worker(
	void *argument)
{
	struct usb_audio_stream *stream;
	unsigned long irq;
	uint64_t observed;
	uint64_t deadline;
	unsigned stopping;
	unsigned ready;
	unsigned fb_ready;
	unsigned bit;
	int error;

	/* Serves the next URB of the ring and the feedback until told to stop. */
	stream = (struct usb_audio_stream *)argument;
	for (;;) {
		bit = 1U << stream->next;
		ready = 0U;
		fb_ready = 0U;

		/* Sleeps, then takes what has completed. */
		irq = spin_lock_irqsave(&stream->lock);

		stopping = stream->stopping;

		/* The next URB of the ring has completed. */
		if ((stream->done_mask & bit) != 0U)
			ready = 1U;

		/* A completed feedback URB is work too. */
		if (stream->fb_done != 0U)
			fb_ready = 1U;

		/* With nothing to do, sleeps until a completion or the watchdog. */
		if (stopping == 0U && ready == 0U && fb_ready == 0U) {
			observed = waitq_sequence(&stream->waitq);
			deadline = clock_ticks() + kern_ms_to_ticks(USB_AUDIO_WATCHDOG_MS);
			(void)waitq_sleep(&stream->waitq, &stream->lock, observed, deadline, 0U);

			/* Looks again at what woke it. */
			stopping = stream->stopping;

			/* The data URB may have completed. */
			if ((stream->done_mask & bit) != 0U)
				ready = 1U;

			/* So may the feedback. */
			if (stream->fb_done != 0U)
				fb_ready = 1U;
		}

		/* Claims the URB it is about to handle. */
		if (stopping == 0U && ready != 0U)
			stream->done_mask &= ~bit;

		/* Claims the feedback as well. */
		if (stopping == 0U && fb_ready != 0U)
			stream->fb_done = 0U;

		spin_unlock_irqrestore(&stream->lock, irq);

		/* Stop owns the URBs from here. */
		if (stopping != 0U)
			return;

		/* Takes the new rate and asks for the next one. */
		if (fb_ready != 0U) {
			usb_audio_process_fb(stream);
			error = usb_audio_submit_fb(stream);
			if (error != 0) {
				/* Marks the feedback URB done again so the next turn submits it again. */
				irq = spin_lock_irqsave(&stream->lock);

				stream->fb_done = 1U;

				spin_unlock_irqrestore(&stream->lock, irq);

				/* Does not retry in a tight loop. */
				usb_audio_sleep_ms(USB_AUDIO_RETRY_MS);
			}
		}

		/* Handles the completed data URB and queues it again. */
		if (ready != 0U) {
			usb_audio_process_urb(stream, stream->next);
			error = usb_audio_submit_urb(stream, stream->next);
			if (error != 0) {
				/*
				 * Marks the URB done again so that its turn in the ring
				 * order comes back and submits it again, rather than
				 * waiting for a completion that will never come.
				 */
				irq = spin_lock_irqsave(&stream->lock);

				stream->done_mask |= bit;

				spin_unlock_irqrestore(&stream->lock, irq);

				/* Does not retry in a tight loop. */
				usb_audio_sleep_ms(USB_AUDIO_RETRY_MS);
			}

			/* The URBs complete in the order they were queued. */
			stream->next = (stream->next + 1U) % USB_AUDIO_URBS;
		}
	}
}

/* Retires a completed data URB and, for capture, copies its packets into the ring. */
static void
usb_audio_process_urb(
	struct usb_audio_stream *stream,
	unsigned index)
{
	struct drv_usb_urb *urb;
	unsigned long irq;
	unsigned submitted;
	enum drv_usb_urb_status status;
	enum drv_usb_iso_status pkt_status;
	const uint8_t *buffer;
	size_t actual;
	size_t offset;
	uint32_t pos;
	uint32_t total_actual;
	unsigned packet;
	int error;

	/* Takes the URB only when it was really in flight. */
	submitted = 0U;
	irq = spin_lock_irqsave(&stream->lock);

	/* It was submitted and not yet collected. */
	if ((stream->submitted_mask & (1U << index)) != 0U)
		submitted = 1U;

	/* It is collected now. */
	stream->submitted_mask &= ~(1U << index);

	spin_unlock_irqrestore(&stream->lock, irq);

	/* The first turn of each URB has nothing to collect. */
	if (submitted == 0U)
		return;

	/* Waits until the controller has let go of it. */
	urb = stream->urbs[index];
	error = usb_audio_retire_urb(urb);
	if (error != 0)
		return;

	/* A failed URB carries no data. */
	status = drv_usb_urb_status(urb);
	if (status != DRV_USB_URB_COMPLETE) {
		kern_logf("usb-audio: %s: urb %u ended status=%d\n",
			  stream->audio->tag,
			  index,
			  (int)status);
		return;
	}

	/* A recording's packets are moved into the ring. */
	if (stream->capture != 0U) {
		/*
		 * The packets sit in the buffer at the spacing they were laid out
		 * with, each as long as the device actually sent.  They go into the
		 * ring one after another from the hardware position, so the ring
		 * holds the stream without the gaps between the packets.
		 */
		irq = spin_lock_irqsave(&stream->lock);

		pos = stream->hw_pos;

		spin_unlock_irqrestore(&stream->lock, irq);

		/* Appends each good packet. */
		buffer = stream->urb_bufs[index];
		total_actual = 0U;
		for (packet = 0U; packet < stream->packet_count; packet++) {
			error = drv_usb_urb_iso_result(urb, packet, &actual, &pkt_status);
			if (error != 0 || actual == 0U)
				continue;

			/* A short packet still holds sound. */
			if (pkt_status != DRV_USB_ISO_OK && pkt_status != DRV_USB_ISO_SHORT)
				continue;

			/* Never copies more than the packet's slot. */
			offset = stream->packets[index][packet].offset;
			if (actual > stream->packets[index][packet].length)
				actual = stream->packets[index][packet].length;

			/* Copies it in at the position, wrapping at the ring's end. */
			pos = usb_audio_ring_write(stream->ring,
						   stream->ring_bytes,
						   pos,
						   buffer + offset,
						   (uint32_t)actual);
			total_actual += (uint32_t)actual;
		}

		/* Moves the hardware position past what arrived. */
		if (total_actual > 0U)
			usb_audio_advance_hw(stream, total_actual);
	}

	/* Succeeded: the URB is free to submit again. */
	return;
}

/* Decodes a completed feedback IN URB and updates the OUT packet rate. */
static void
usb_audio_process_fb(
	struct usb_audio_stream *stream)
{
	unsigned long irq;
	unsigned submitted;
	size_t actual;
	uint32_t q16;
	enum drv_usb_urb_status status;
	int error;

	/* A stream without feedback has nothing to decode. */
	if (stream->fb_urb == NULL)
		return;

	/* Takes the URB only when it was really in flight. */
	submitted = 0U;
	irq = spin_lock_irqsave(&stream->lock);

	/* It was submitted and not yet collected. */
	if (stream->fb_submitted != 0U)
		submitted = 1U;

	/* It is collected now. */
	stream->fb_submitted = 0U;

	spin_unlock_irqrestore(&stream->lock, irq);

	/* The first turn has nothing to decode. */
	if (submitted == 0U)
		return;

	/* Waits until the controller has let go of it. */
	error = usb_audio_retire_urb(stream->fb_urb);
	if (error != 0)
		return;

	/* A failed URB leaves the rate as it was. */
	status = drv_usb_urb_status(stream->fb_urb);
	if (status != DRV_USB_URB_COMPLETE)
		return;

	/* A value that cannot be believed falls back to the nominal rate. */
	actual = drv_usb_urb_actual_length(stream->fb_urb);
	error = usb_audio_decode_feedback(stream->fb_data, actual, stream->fb_nominal_q16, &q16);
	if (error == 0)
		stream->fb_rate_q16 = q16;
	else
		stream->fb_rate_q16 = stream->fb_nominal_q16;

	/* Succeeded: the next packets use the rate. */
	return;
}

/*
 * Submits one data URB.  For playback, the next bytes of the ring are copied
 * into the URB's buffer first; the ring position and the rate state move on
 * only when the submit succeeded, so a failed one is tried again with the
 * same data.  Returns 0 when it was submitted (or the stream is stopping),
 * else the error.
 */
static int
usb_audio_submit_urb(
	struct usb_audio_stream *stream,
	unsigned index)
{
	uint32_t pkt_bytes[USB_AUDIO_PACKETS_MAX];
	uint32_t iso_offsets[USB_AUDIO_PACKETS_MAX];
	uint32_t iso_lengths[USB_AUDIO_PACKETS_MAX];
	struct uac_bresenham saved_bresenham;
	uint32_t saved_accum;
	uint32_t frame_bytes;
	uint32_t frames;
	uint32_t total;
	uint32_t next_pos;
	uint8_t *buffer;
	unsigned long irq;
	unsigned admitted;
	unsigned packet;
	const char *step;
	int error;

	/* Admits the submit unless the stream is stopping, which waits for it. */
	admitted = 0U;
	irq = spin_lock_irqsave(&stream->lock);

	/* Counting the submit in makes stop wait for it. */
	if (stream->stopping == 0U && stream->audio->disconnected == 0U) {
		stream->submitting++;
		admitted = 1U;
	}

	spin_unlock_irqrestore(&stream->lock, irq);

	/* A stopping stream submits nothing. */
	if (admitted == 0U)
		return 0;

	/* The rate state as it was, to take back if this submit does not happen. */
	saved_bresenham = stream->bresenham;
	saved_accum = stream->fb_accum_q16;

	/* Sizes each packet. */
	frame_bytes = (uint32_t)stream->active_alt->channels * stream->active_alt->subslot_size;
	for (packet = 0U; packet < stream->packet_count; packet++) {
		/* Playback follows the rate; capture takes whatever comes. */
		if (stream->capture == 0U) {
			/* The device's feedback rate, when it gives one, else the nominal rate. */
			if (stream->fb_ep != NULL)
				frames = usb_audio_feedback_next(stream->fb_rate_q16, &stream->fb_accum_q16);
			else
				frames = usb_audio_bresenham_next(&stream->bresenham);

			/* A packet never exceeds the endpoint's maximum. */
			pkt_bytes[packet] = frames * frame_bytes;
			if (pkt_bytes[packet] > stream->active_alt->ep_max_packet) {
				frames = stream->active_alt->ep_max_packet / frame_bytes;
				pkt_bytes[packet] = frames * frame_bytes;
			}
		} else {
			pkt_bytes[packet] = stream->active_alt->ep_max_packet;
		}

		/* A packet carries at least one frame. */
		if (pkt_bytes[packet] == 0U)
			pkt_bytes[packet] = frame_bytes;
	}

	/* The packets one after another in the buffer; capture packets are one maximum apart. */
	total = usb_audio_plan_packets(pkt_bytes, stream->packet_count, iso_offsets, iso_lengths);
	buffer = stream->urb_bufs[index];
	next_pos = stream->submit_pos;

	/* The step a failure is reported under, and whether the plan fits. */
	step = "plan";
	error = EINVAL;
	if (total != 0U && total <= stream->urb_bytes && buffer != NULL)
		error = 0;

	/* Playback: the next bytes of the ring, wherever the ring wraps, go into the buffer. */
	if (error == 0 && stream->capture == 0U) {
		next_pos = usb_audio_ring_read(stream->ring,
					       stream->ring_bytes,
					       stream->submit_pos,
					       buffer,
					       total);
	}

	/* Fills the packet table and sets up the URB. */
	if (error == 0) {
		kern_memset(stream->packets[index], 0, sizeof(stream->packets[index]));
		for (packet = 0U; packet < stream->packet_count; packet++) {
			stream->packets[index][packet].offset = iso_offsets[packet];
			stream->packets[index][packet].length = iso_lengths[packet];
		}

		/* The URB transfers the whole plan from its buffer. */
		step = "setup";
		error = drv_usb_urb_setup(stream->urbs[index],
					  buffer,
					  total,
					  0U,
					  0U,
					  usb_audio_urb_cb,
					  stream);
	}

	/* Attaches the packet table. */
	if (error == 0) {
		step = "iso setup";
		error = drv_usb_urb_setup_isochronous(stream->urbs[index], stream->packets[index], stream->packet_count);
	}

	/* Hands the URB to the controller. */
	if (error == 0) {
		step = "submit";
		error = drv_usb_urb_submit(stream->urbs[index]);
	}

	/* Records the outcome and ends the admission. */
	irq = spin_lock_irqsave(&stream->lock);

	/* A submit that went through moves the ring position on. */
	if (error == 0) {
		stream->submitted_mask |= (1U << index);
		stream->submit_pos = next_pos;
	} else {
		/* The packets of this URB were not sent, so their frames are not spent. */
		stream->bresenham = saved_bresenham;
		stream->fb_accum_q16 = saved_accum;
	}

	/* Stop no longer waits for this submit. */
	stream->submitting--;

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Reports the step that failed. */
	if (error != 0) {
		usb_audio_note_submit_error(stream, step, index, error);
		return error;
	}

	/* A submitted playback has taken its bytes from the ring. */
	if (stream->capture == 0U && total > 0U)
		usb_audio_advance_hw(stream, total);

	/* Succeeded: the URB is in flight. */
	return 0;
}

/*
 * Submits the feedback IN URB for an asynchronous OUT stream.  Returns 0 when
 * it was submitted (or there is nothing to submit, or the stream is
 * stopping), else the error.
 */
static int
usb_audio_submit_fb(
	struct usb_audio_stream *stream)
{
	unsigned long irq;
	unsigned admitted;
	size_t fb_len;
	int error;

	/* A stream without feedback has nothing to submit. */
	if (stream->fb_urb == NULL)
		return 0;

	/* Admits the submit unless the stream is stopping. */
	admitted = 0U;
	irq = spin_lock_irqsave(&stream->lock);

	/* Counting the submit in makes stop wait for it. */
	if (stream->stopping == 0U && stream->audio->disconnected == 0U) {
		stream->submitting++;
		admitted = 1U;
	}

	spin_unlock_irqrestore(&stream->lock, irq);

	/* A stopping stream submits nothing. */
	if (admitted == 0U)
		return 0;

	/* Full speed reports three bytes, faster speeds four, within the endpoint's size. */
	fb_len = (stream->audio->speed == DRV_USB_SPEED_FULL) ? 3U : 4U;
	if (fb_len > stream->active_alt->sync_ep_max_packet && stream->active_alt->sync_ep_max_packet > 0U)
		fb_len = stream->active_alt->sync_ep_max_packet;

	/* One packet of that length. */
	stream->packets[0][0].offset = 0U;
	stream->packets[0][0].length = fb_len;

	/* Sets up and submits, stopping at the first step that fails. */
	error = drv_usb_urb_setup(stream->fb_urb, stream->fb_data, fb_len, DRV_USB_URB_SHORT_OK, 0U, usb_audio_fb_cb, stream);
	if (error == 0)
		error = drv_usb_urb_setup_isochronous(stream->fb_urb, &stream->packets[0][0], 1U);

	/* Hands the URB to the controller. */
	if (error == 0)
		error = drv_usb_urb_submit(stream->fb_urb);

	/* Records the outcome and ends the admission. */
	irq = spin_lock_irqsave(&stream->lock);

	/* A submit that went through is to be collected. */
	if (error == 0)
		stream->fb_submitted = 1U;

	/* Stop no longer waits for this submit. */
	stream->submitting--;

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Reports a feedback that was not queued. */
	if (error != 0) {
		usb_audio_note_submit_error(stream, "feedback submit", 0U, error);
		return error;
	}

	/* Succeeded: the feedback URB is in flight. */
	return 0;
}

/*
 * Counts a failed submit and logs it the first time and each time the count
 * doubles, so a submit that keeps failing does not flood the log.
 */
static void
usb_audio_note_submit_error(
	struct usb_audio_stream *stream,
	const char *what,
	unsigned index,
	int error)
{
	unsigned count;

	/* Counts this failure; only a power of two is logged. */
	stream->submit_errors++;
	count = stream->submit_errors;
	if ((count & (count - 1U)) != 0U)
		return;

	/* Says which step failed and how often it has. */
	kern_logf("usb-audio: %s: %s of urb %u failed err=%d (failure %u)\n",
		  stream->audio->tag,
		  what,
		  index,
		  error,
		  count);

	/* Succeeded: the failure is on record. */
	return;
}

/* Advances hw_pos and notifies the audio framework whenever a fragment completes. */
static void
usb_audio_advance_hw(
	struct usb_audio_stream *stream,
	uint32_t ring_bytes)
{
	unsigned long irq;
	unsigned interrupts;

	/* A stream without a ring has no position. */
	if (stream->ring_bytes == 0U || stream->fragment_bytes == 0U)
		return;

	/* Moves the position and counts the fragments it completed. */
	interrupts = 0U;
	irq = spin_lock_irqsave(&stream->lock);

	stream->hw_pos = (stream->hw_pos + ring_bytes) % stream->ring_bytes;
	stream->frag_accum += ring_bytes;

	/* One interrupt for each whole fragment passed. */
	while (stream->frag_accum >= stream->fragment_bytes) {
		stream->frag_accum -= stream->fragment_bytes;
		interrupts++;
	}

	spin_unlock_irqrestore(&stream->lock, irq);

	/* Reports each completed fragment outside the lock. */
	while (interrupts > 0U) {
		/* Only a registered audio device takes interrupts. */
		if (stream->audio->audio_dev != NULL)
			drv_audio_interrupt(stream->audio->audio_dev, (int)stream->capture);

		/* One fewer to report. */
		interrupts--;
	}

	/* Succeeded: the framework has seen the progress. */
	return;
}

/* Waits until an URB has retired from the HCD. */
static int
usb_audio_retire_urb(
	struct drv_usb_urb *urb)
{
	unsigned waited;
	int retired;

	/* Polls once a millisecond up to the drain limit. */
	for (waited = 0U; waited < USB_AUDIO_DRAIN_MS; waited++) {
		retired = drv_usb_urb_retired(urb);
		if (retired != 0)
			break;

		/* Gives the controller time to finish with it. */
		usb_audio_sleep_ms(1U);
	}

	/* The controller kept the URB past the limit. */
	if (waited == USB_AUDIO_DRAIN_MS)
		return ETIMEDOUT;

	/* Succeeded: the URB is ours again. */
	return 0;
}

/* Sleeps for approximately the requested number of milliseconds. */
static void
usb_audio_sleep_ms(
	unsigned milliseconds)
{
	uint64_t ticks;
	uint64_t now;

	/* A delay shorter than a tick still waits one. */
	ticks = kern_ms_to_ticks(milliseconds);
	if (ticks == 0U)
		ticks = 1U;

	/* Sleeps until that many ticks from now. */
	now = clock_ticks();
	kern_thread_sleep_until(now + ticks);

	/* Succeeded: the delay has passed. */
	return;
}
