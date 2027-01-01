/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The audio framework side of the Intel ACE audio driver.
 *
 * The driver publishes one device node with one playback and one recording
 * stream.  The
 * framework calls prepare before every start, with no driver lock between
 * the two, and never calls stop for a start that failed, so each operation
 * that fails puts back by itself everything it took.  Every operation runs
 * under the controller's mutex, and the stream's state, its remembered ring
 * and the clock reference it holds change only there.
 *
 * Procedure referenced: Linux 7.1 sound/soc/sof/intel/hda-dai.c
 * (sdw_hda_dai_hw_params, hda_link_dma_hw_params) and
 * sound/soc/sof/intel/hda-stream.c (hda_dsp_stream_hw_params).
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/audio/audio.h>
#include <drivers/kapi/klog.h>
#include <uapi/errno.h>

#include "ace-internal.h"
#include "ace-regs.h"

/*
 * The data interfaces of the manager that carry the playback and the
 * recording stream, the channels they carry, and how long a prepare or a
 * start waits for the controller to be ready, in milliseconds.
 *
 * Value(s) referenced: the manager's data interface 2 is the output
 * interface and 3 the input interface that the stream tag is mapped to.
 */
#define ACE_AUDIO_PDI_PLAYBACK 2U
#define ACE_AUDIO_PDI_CAPTURE 3U
#define ACE_AUDIO_CHANNELS 2U
#define ACE_AUDIO_READY_MS 15000U

/*
 * How the amplifiers are paused when the data stops: not at all, waiting for
 * the locks the pause needs, or without waiting for any of them (the way a
 * reboot and a detach stop them).
 */
#define ACE_AUDIO_AMPS_KEEP 0U
#define ACE_AUDIO_AMPS_PAUSE 1U
#define ACE_AUDIO_AMPS_QUICK 2U

/*
 * The format of the one stream the hardware takes: 16-bit stereo at 48 kHz.
 */
#define ACE_AUDIO_RATE 48000U
#define ACE_AUDIO_BITS 16U

/* The formats the device offers for playback and for recording. */
static const struct audio_format ace_audio_formats[1] = {
	{ KERN_AUDIO_FORMAT_S16_LE, ACE_AUDIO_CHANNELS, ACE_AUDIO_RATE, 0U }
};

/* Forward declarations of the static functions. */
static int audio_prepare(void *private_data, int capture, const struct audio_format *format, const struct drv_dma_buffer *buffer, uint32_t fragment_bytes, uint32_t fragment_count);
static int audio_start(void *private_data, int capture);
static void audio_stop(void *private_data, int capture);
static uint32_t audio_position(void *private_data, int capture);
static int audio_get_volume(void *private_data, struct audio_volume *volume);
static int audio_set_volume(void *private_data, const struct audio_volume *volume);
static int audio_usable(struct ace_controller *ctl);
static int audio_prepare_hw(struct ace_controller *ctl, unsigned dir, const struct drv_dma_buffer *ring, uint32_t fragment_bytes, uint32_t fragments, uint16_t format, uint32_t first_fragment);
static void audio_unprepare(struct ace_controller *ctl, unsigned dir, unsigned ports);
static int audio_run(struct ace_controller *ctl, unsigned dir);
static int audio_halt(struct ace_controller *ctl, unsigned dir, unsigned floor, unsigned ports, unsigned amps);
static void audio_stuck(struct ace_controller *ctl, unsigned dir);
static void audio_forget(struct ace_controller *ctl, unsigned dir);
static int audio_restart(struct ace_controller *ctl, unsigned dir);
static void audio_report_errors(struct ace_controller *ctl, unsigned dir);
static unsigned audio_pdi(unsigned dir);
static unsigned audio_amp_count(const struct ace_controller *ctl);
static int audio_amp_level(const struct ace_controller *ctl, unsigned side);
static int audio_route_speaker(enum ace_out out);
static void audio_route_choose(const struct ace_controller *ctl, unsigned capture_on, enum ace_out *out, enum ace_in *in);
static int audio_route_sync(struct ace_controller *ctl, unsigned capture_on, const struct ace_cancel *cancel, unsigned *changed);
static void audio_amps_volume(struct ace_controller *ctl);
static void audio_amps_play(struct ace_controller *ctl);
static void audio_amps_pause(struct ace_controller *ctl, unsigned amps);

/*
 * The operations the framework calls.
 *
 * Playback and recording take the same one format.
 */
static const struct drv_audio_ops ace_audio_ops = {
	1U,
	1U,
	ace_audio_formats,
	1U,
	NULL,
	0U,
	audio_prepare,
	audio_start,
	audio_stop,
	audio_position,
	audio_get_volume,
	audio_set_volume
};

/*
 * Registers the device node with the audio framework.
 */
int
ace_audio_publish(
	struct ace_controller *ctl)
{
	struct drv_audio_device *device;
	unsigned long irq_flags;
	unsigned flags;
	int error;

	ACE_ASSERT_HELD(&ctl->ctl_mutex);

	/* A node that exists is not registered again. */
	if (ctl->published != 0U)
		return 0;

	/* Detach has started, so no node is created. */
	flags = ace_pci_flags(ctl);
	if ((flags & ACE_FLAG_DETACHING) != 0U)
		return ECANCELED;

	/* Registers the node with the device's own DMA owner. */
	device = NULL;
	error = drv_audio_register(&ace_audio_ops, ctl, drv_pci_device_dma(ctl->pci), &device);
	if (error != 0)
		return error;

	/* Records the node, then lets the interrupt handler use it. */
	ctl->audio = device;
	ctl->published = 1U;

	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->irq_audio = device;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Succeeded: the node exists. */
	return 0;
}

/*
 * Removes the device node once.
 */
int
ace_audio_withdraw(
	struct ace_controller *ctl)
{
	struct drv_audio_device *device;
	unsigned long irq_flags;
	int error;

	ACE_ASSERT_HELD(&ctl->ctl_mutex);

	/* A node that was never published, or is already gone, needs nothing. */
	if (ctl->published == 0U)
		return 0;

	/*
	 * The interrupt handler stops using the node before the framework is
	 * asked to remove it.
	 */
	device = ctl->audio;

	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->irq_audio = NULL;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Asks the framework to remove the node, once. */
	error = drv_audio_unregister(device);
	if (error != 0) {
		/* The node stays, so the handler may use it again. */
		irq_flags = spin_lock_irqsave(&ctl->irq_lock);

		ctl->irq_audio = device;

		spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

		return error;
	}

	/* The handle was consumed and is never used again. */
	ctl->audio = NULL;
	ctl->published = 0U;

	/* Succeeded: the node is gone. */
	return 0;
}

/*
 * Puts the streams aside before the hardware is reset.
 */
void
ace_audio_park(
	struct ace_controller *ctl,
	enum ace_park_reason why)
{
	const char *name;
	unsigned amps;
	unsigned dir;

	ACE_ASSERT_HELD_VOID(&ctl->ctl_mutex);

	/*
	 * The amplifiers are paused, waiting for their locks, except when the
	 * controller is being shut down or given up: then nobody may be made to
	 * wait for a transfer that another thread has in flight.
	 */
	amps = ACE_AUDIO_AMPS_PAUSE;
	if (why == ACE_PARK_BROKEN)
		amps = ACE_AUDIO_AMPS_QUICK;

	/* Names the reason for the log. */
	name = "suspend";
	if (why == ACE_PARK_LOST)
		name = "lost";
	else if (why == ACE_PARK_BUS_RESET)
		name = "bus reset";
	else if (why == ACE_PARK_BROKEN)
		name = "broken";

	/* Puts each direction's stream aside according to its state. */
	for (dir = 0; dir < ACE_DIRECTIONS; dir++) {
		if (ctl->dir[dir].hda == NULL)
			continue;

		/* A running stream stops and waits to be restarted. */
		if (ctl->dir[dir].state == ACE_STREAM_RUNNING) {
			(void)audio_halt(ctl, dir, 1U, 1U, amps);
			audio_unprepare(ctl, dir, 0U);
			ctl->dir[dir].state = ACE_STREAM_STALLED;
		} else if (ctl->dir[dir].state == ACE_STREAM_PREPARED) {
			/* A prepared stream is undone as if prepare never ran. */
			kern_logf("ace: stream %u voided by %s\n", ctl->dir[dir].hda->index, name);
			audio_unprepare(ctl, dir, 1U);
			audio_forget(ctl, dir);
			ctl->dir[dir].state = ACE_STREAM_IDLE;
		}
	}
}

/*
 * Restarts the streams that were stalled.
 */
int
ace_audio_unpark(
	struct ace_controller *ctl)
{
	unsigned dir;
	int error;

	ACE_ASSERT_HELD(&ctl->ctl_mutex);

	/* Restarts each stalled stream; an idle one was closed meanwhile. */
	for (dir = 0; dir < ACE_DIRECTIONS; dir++) {
		if (ctl->dir[dir].state != ACE_STREAM_STALLED)
			continue;

		error = audio_restart(ctl, dir);
		if (error != 0)
			return error;
	}

	/* Succeeded: every stalled stream runs again. */
	return 0;
}

/*
 * Chooses the output and the input again from the jack, the amplifier
 * readiness and the requests, and applies the change.
 *
 * A headphone or a headset in the jack takes the output alone; with
 * nothing in the jack the speaker plays when an amplifier is ready.  While
 * the jack is not known, the speaker and the headphone play together.  The
 * input is the headset's microphone for a headset and the built-in one
 * otherwise, and only while the recording stream runs.
 */
int
ace_audio_route_update(
	struct ace_controller *ctl,
	const struct ace_cancel *cancel)
{
	unsigned changed;
	unsigned capture_on;
	int usable;
	int error;

	changed = 0;
	error = 0;

	mutex_lock(&ctl->ctl_mutex);

	/* The hardware can take a route only while the controller serves audio. */
	usable = audio_usable(ctl);

	/* The microphone is on only while the recording stream runs. */
	capture_on = ctl->dir[1].state == ACE_STREAM_RUNNING ? 1U : 0U;

	/* Writes the route when it differs from the one the codec holds. */
	if (usable != 0)
		error = audio_route_sync(ctl, capture_on, cancel, &changed);

	/*
	 * A volume that was set while the hardware could not take it is
	 * written once it can.
	 */
	if (usable != 0 && error == 0 && ctl->volume_dirty[0] != 0U) {
		error = ctl->fn[0].ops->volume_set(ctl->fn[0].priv, &ctl->volume[0]);
		if (error == 0) {
			ctl->volume_dirty[0] = 0;
			if (audio_route_speaker(ctl->route_out) != 0)
				audio_amps_volume(ctl);
		}
	}

	/* An amplifier that became ready while the stream runs starts to play. */
	if (usable != 0 && error == 0 && ctl->dir[0].state == ACE_STREAM_RUNNING && audio_route_speaker(ctl->route_out) != 0)
		audio_amps_play(ctl);

	mutex_unlock(&ctl->ctl_mutex);

	/* A route that changed may change when the worker has to look again. */
	if (changed != 0U && error == 0)
		ace_setup_request(ctl, 0);

	/* Reports a failure for the log; the worker decides what it means. */
	if (error != 0)
		return error;

	/* Succeeded: the route matches the choice, or nothing could be done. */
	return 0;
}

/*
 * Works out the output and the input the route should have.
 *
 * The caller holds ctl_mutex.  capture_on is nonzero while the microphone
 * is wanted.
 */
static void
audio_route_choose(
	const struct ace_controller *ctl,
	unsigned capture_on,
	enum ace_out *out,
	enum ace_in *in)
{
	/* The headphone is the output with nothing better to choose. */
	*out = ACE_OUT_HEADPHONE;

	/* A plug in the jack takes the output alone. */
	if (ctl->jack == ACE_JACK_HEADPHONE || ctl->jack == ACE_JACK_HEADSET) {
		*out = ACE_OUT_HEADPHONE;
	} else if (ctl->jack == ACE_JACK_NONE) {
		/* An empty jack leaves the speaker, when an amplifier can play. */
		if (ctl->amp_ready != 0U)
			*out = ACE_OUT_SPEAKER;
	} else if (ctl->amp_ready != 0U) {
		/* A jack not read yet plays on both. */
		*out = ACE_OUT_BOTH;
	}

	/* Nothing is recorded unless the recording stream runs. */
	*in = ACE_IN_NONE;
	if (capture_on != 0U) {
		*in = ACE_IN_INTERNAL_MIC;
		if (ctl->jack == ACE_JACK_HEADSET)
			*in = ACE_IN_HEADSET_MIC;
		else if (ctl->pch_dmic != 0U) {
			/* The built-in microphone is on the PCH: record silence. */
			*in = ACE_IN_NONE;
		}
	}
}

/*
 * Writes the route the codec should have when it differs from the one it
 * holds, and brings the volume and the amplifiers along.
 *
 * The caller holds ctl_mutex and has seen to it that the hardware can take
 * the write.  *changed is set to 1 when the route was written.
 */
static int
audio_route_sync(
	struct ace_controller *ctl,
	unsigned capture_on,
	const struct ace_cancel *cancel,
	unsigned *changed)
{
	enum ace_out out;
	enum ace_in in;
	int was_speaker;
	int now_speaker;
	int error;

	/* Chooses the output and input for the current jack and stream state. */
	audio_route_choose(ctl, capture_on, &out, &in);

	/* The codec already holds the route. */
	if (ctl->route_out == out && ctl->route_in == in)
		return 0;

	*changed = 1;

	/* An amplifier stops before the data that feeds it goes away. */
	was_speaker = audio_route_speaker(ctl->route_out);
	now_speaker = audio_route_speaker(out);
	if (was_speaker != 0 && now_speaker == 0)
		audio_amps_pause(ctl, ACE_AUDIO_AMPS_PAUSE);

	/* Holds the codec's clock so amplifier transitions can complete without a stream. */
	error = ctl->fn[0].ops->clock_get(ctl->fn[0].priv, cancel);
	if (error != 0)
		return error;

	/* Writes the new route to the codec. */
	error = ctl->fn[0].ops->route_set(ctl->fn[0].priv, out, in, cancel);
	if (error != 0) {
		ctl->fn[0].ops->clock_put(ctl->fn[0].priv);

		return error;
	}

	/* Records the active route now that the codec holds it. */
	ctl->route_out = out;
	ctl->route_in = in;

	/* The codec comes up with the volume the mixer holds. */
	error = ctl->fn[0].ops->volume_set(ctl->fn[0].priv, &ctl->volume[0]);

	/* Drops the temporary clock reference once the codec writes finish. */
	ctl->fn[0].ops->clock_put(ctl->fn[0].priv);

	/* Reports a failed volume write after returning the clock reference. */
	if (error != 0)
		return error;

	/* Updates the speaker amplifiers' level when the speaker is routed. */
	if (now_speaker != 0)
		audio_amps_volume(ctl);

	/* Succeeded: the codec holds the route and the volume. */
	return 0;
}

/*
 * Prepares the stream for the framework.
 */
static int
audio_prepare(
	void *private_data,
	int capture,
	const struct audio_format *format,
	const struct drv_dma_buffer *buffer,
	uint32_t fragment_bytes,
	uint32_t fragment_count)
{
	struct ace_controller *ctl;
	struct ace_dir *dir;
	unsigned long irq_flags;
	unsigned side;
	uint16_t code;
	int error;

	ctl = private_data;
	side = capture != 0 ? 1U : 0U;

	/* Only the one format the hardware takes is accepted. */
	if (format == NULL || buffer == NULL)
		return EINVAL;
	if (format->format != KERN_AUDIO_FORMAT_S16_LE || format->channels != ACE_AUDIO_CHANNELS || format->rate != ACE_AUDIO_RATE)
		return EINVAL;

	error = ace_stream_format_code(ACE_AUDIO_RATE, ACE_AUDIO_BITS, ACE_AUDIO_CHANNELS, &code);
	if (error != 0)
		return error;

	mutex_lock(&ctl->ctl_mutex);

	dir = &ctl->dir[side];

	/* Waits until the controller serves audio and the stream may be prepared. */
	error = ace_setup_wait_ready(ctl, capture, ACE_READY_PREPARE, ACE_AUDIO_READY_MS);
	if (error != 0) {
		/*
		 * A stream left prepared by an earlier call would never be
		 * stopped, so it goes back to idle.
		 */
		if (error != EBUSY && dir->state == ACE_STREAM_PREPARED) {
			audio_unprepare(ctl, side, 1U);
			audio_forget(ctl, side);
			dir->state = ACE_STREAM_IDLE;
		}

		mutex_unlock(&ctl->ctl_mutex);

		return error;
	}

	/* A stream that was never taken cannot be prepared. */
	if (dir->hda == NULL) {
		mutex_unlock(&ctl->ctl_mutex);

		return EIO;
	}

	/* The interrupt handler counts fragments from the start of the ring. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->irq_frag_done[side] = 0;
	ctl->irq_fragments[side] = fragment_count;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Programs the hardware; a failure puts back what was done. */
	error = audio_prepare_hw(ctl, side, buffer, fragment_bytes, fragment_count, code, 0);
	if (error != 0) {
		audio_unprepare(ctl, side, 1U);
		audio_forget(ctl, side);
		dir->state = ACE_STREAM_IDLE;

		mutex_unlock(&ctl->ctl_mutex);

		return error;
	}

	/* Remembers what was prepared so a stalled stream can be restarted. */
	dir->ring = buffer;
	dir->fragment_bytes = fragment_bytes;
	dir->fragments = fragment_count;
	dir->format = code;
	dir->state = ACE_STREAM_PREPARED;

	mutex_unlock(&ctl->ctl_mutex);

	/* Succeeded: the stream is prepared. */
	return 0;
}

/*
 * Starts the stream the framework prepared.
 */
static int
audio_start(
	void *private_data,
	int capture)
{
	struct ace_controller *ctl;
	struct ace_dir *dir;
	unsigned side;
	int error;

	ctl = private_data;
	side = capture != 0 ? 1U : 0U;

	mutex_lock(&ctl->ctl_mutex);

	dir = &ctl->dir[side];

	/* Waits until the controller serves audio and the stream is prepared. */
	error = ace_setup_wait_ready(ctl, capture, ACE_READY_START, ACE_AUDIO_READY_MS);
	if (error == 0) {
		/* A new start gives an amplifier that a protection event paused another try. */
		if (side == 0U)
			ctl->amp_held = 0;

		error = audio_run(ctl, side);
		if (error != 0) {
			/* Puts back the start, then the prepare, before failing. */
			(void)audio_halt(ctl, side, 0U, 0U, ACE_AUDIO_AMPS_PAUSE);
		}
	}

	/*
	 * A start that returns an error leaves no prepared stream behind: the
	 * framework does not stop it and frees its ring.  A stream that is
	 * running or stalled is not touched.
	 */
	if (error != 0 && dir->state == ACE_STREAM_PREPARED) {
		audio_unprepare(ctl, side, 1U);
		audio_forget(ctl, side);
		dir->state = ACE_STREAM_IDLE;
	}

	if (error == 0)
		dir->state = ACE_STREAM_RUNNING;

	mutex_unlock(&ctl->ctl_mutex);

	/* The time the worker sleeps for may have changed. */
	ace_setup_request(ctl, 0);

	/* Reports a failure to the framework. */
	if (error != 0)
		return error;

	/* Succeeded: the stream runs. */
	return 0;
}

/*
 * Stops the stream the framework runs.
 */
static void
audio_stop(
	void *private_data,
	int capture)
{
	struct ace_controller *ctl;
	struct ace_dir *dir;
	unsigned side;

	ctl = private_data;
	side = capture != 0 ? 1U : 0U;

	mutex_lock(&ctl->ctl_mutex);

	dir = &ctl->dir[side];

	/*
	 * A stalled stream has nothing running: its hardware was stopped and
	 * its clock returned when it stalled.  It only forgets its ring.
	 */
	if (dir->state == ACE_STREAM_STALLED) {
		ace_stream_freeze(dir->hda, 0);
		audio_forget(ctl, side);
		dir->state = ACE_STREAM_IDLE;
	} else if (dir->state == ACE_STREAM_RUNNING) {
		/* Stops the data, then gives back what prepare took. */
		(void)audio_halt(ctl, side, 0U, 1U, ACE_AUDIO_AMPS_PAUSE);
		audio_unprepare(ctl, side, 0U);
		audio_report_errors(ctl, side);
		audio_forget(ctl, side);
		dir->state = ACE_STREAM_IDLE;
	}

	mutex_unlock(&ctl->ctl_mutex);

	/* The time the worker sleeps for may have changed. */
	ace_setup_request(ctl, 0);
}

/*
 * Reports the position of the hardware in the ring.
 */
static uint32_t
audio_position(
	void *private_data,
	int capture)
{
	struct ace_controller *ctl;

	ctl = private_data;

	/* Reads the position word, which needs no lock. */
	return ace_stream_position(ctl->dir[capture != 0 ? 1 : 0].hda);
}

/*
 * Reports the volume the mixer holds.
 */
static int
audio_get_volume(
	void *private_data,
	struct audio_volume *volume)
{
	struct ace_controller *ctl;

	ctl = private_data;

	mutex_lock(&ctl->ctl_mutex);

	*volume = ctl->volume[0];

	mutex_unlock(&ctl->ctl_mutex);

	/* Succeeded: volume holds the value. */
	return 0;
}

/*
 * Sets the volume, on the hardware when it can take it.
 */
static int
audio_set_volume(
	void *private_data,
	const struct audio_volume *volume)
{
	struct ace_controller *ctl;
	int usable;
	int error;

	ctl = private_data;

	/* Refuses a value out of range before anything is changed. */
	if (volume->muted > 1U)
		return EINVAL;

	error = 0;

	mutex_lock(&ctl->ctl_mutex);

	/* The hardware takes the value only while the controller serves audio. */
	usable = audio_usable(ctl);
	if (usable != 0)
		error = ctl->fn[0].ops->volume_set(ctl->fn[0].priv, volume);

	/*
	 * The value is kept either way; a failed write keeps the old one.  A
	 * value the hardware could not take is marked, so the worker writes it
	 * when the controller serves audio again.
	 */
	if (error == 0) {
		ctl->volume[0] = *volume;
		ctl->volume_dirty[0] = usable == 0 ? 1U : 0U;

		/* The amplifiers follow the level when the speaker is routed. */
		if (usable != 0 && audio_route_speaker(ctl->route_out) != 0)
			audio_amps_volume(ctl);
	}

	mutex_unlock(&ctl->ctl_mutex);

	/* Reports a failed write. */
	if (error != 0)
		return error;

	/* Succeeded: the value is held. */
	return 0;
}

/*
 * Tells whether the hardware can be written now.
 *
 * The caller holds ctl_mutex.  The controller serves audio in some states,
 * and the link must be powered.
 */
static int
audio_usable(
	struct ace_controller *ctl)
{
	unsigned flags;
	int verdict;

	/* The markers and the state together decide. */
	flags = ace_pci_flags(ctl);
	verdict = ace_setup_ready_rule(ctl->state, flags);
	if (verdict != (int)ACE_READY_NOW)
		return 0;
	if ((flags & ACE_FLAG_LINK_ON) == 0U)
		return 0;

	/* The hardware can be written. */
	return 1;
}

/*
 * Programs the hardware for a stream: the stream map, the link ownership,
 * the stream's descriptor and ring, the data ports and the clock.
 *
 * The caller holds ctl_mutex.  A failure leaves some steps done; the caller
 * calls audio_unprepare.
 */
static int
audio_prepare_hw(
	struct ace_controller *ctl,
	unsigned dir,
	const struct drv_dma_buffer *ring,
	uint32_t fragment_bytes,
	uint32_t fragments,
	uint16_t format,
	uint32_t first_fragment)
{
	struct ace_stream *hda;
	struct ace_link *link;
	unsigned pdi;
	int capture;
	int error;

	hda = ctl->dir[dir].hda;
	capture = (int)dir;
	pdi = audio_pdi(dir);

	/* The data flows through the link the codec is on. */
	link = &ctl->links[ctl->fn[0].link];

	/* Clears the stream map first, so the stream is not mapped while it changes. */
	error = ace_sdwshim_pdi_map(&ctl->io, &link->shim, pdi, 0, ACE_AUDIO_CHANNELS, capture);
	if (error != 0)
		return error;

	/* Gives the link the ownership of the playback stream's tag; recording needs none. */
	if (dir == 0U) {
		error = ace_ctrl_losidv_set(&ctl->io, ctl->sdw_link.link_offset, hda->tag, 1);
		if (error != 0)
			return error;
	}

	/* Programs the stream: its format, descriptor list and ring. */
	error = ace_stream_prepare(hda, ring, fragment_bytes, fragments, format, first_fragment);
	if (error != 0)
		return error;

	/* Maps the stream tag to the manager's data interface. */
	error = ace_sdwshim_pdi_map(&ctl->io, &link->shim, pdi, hda->tag, ACE_AUDIO_CHANNELS, capture);
	if (error != 0)
		return error;

	/* Prepares the data ports of both sides and configures the interface. */
	error = sdw_port_prepare(&link->ports, capture);
	if (error != 0)
		return error;

	error = sdw_bus_pdi_config(&link->bus, pdi, ACE_AUDIO_CHANNELS, capture);
	if (error != 0)
		return error;

	/* Takes a reference on the codec's clock unless the stream holds one. */
	if (ctl->dir[dir].pll_held == 0U) {
		error = ctl->fn[0].ops->clock_get(ctl->fn[0].priv, NULL);
		if (error != 0)
			return error;

		ctl->dir[dir].pll_held = 1U;
	}

	/* Succeeded: the stream is ready to start. */
	return 0;
}

/*
 * Puts back what audio_prepare_hw did, as far as the hardware allows.
 *
 * The caller holds ctl_mutex.  Steps that need the link or the controller
 * are skipped when the markers say it is down.  ports is nonzero to release
 * the data ports too.  The clock reference is always returned.
 */
static void
audio_unprepare(
	struct ace_controller *ctl,
	unsigned dir,
	unsigned ports)
{
	struct ace_stream *hda;
	struct ace_link *link;
	unsigned flags;
	int capture;
	int error;

	hda = ctl->dir[dir].hda;
	capture = (int)dir;
	flags = ace_pci_flags(ctl);

	/* The data flows through the link the codec is on. */
	link = &ctl->links[ctl->fn[0].link];

	/* The ports, the stream map and the link ownership need the link. */
	if ((flags & ACE_FLAG_LINK_ON) != 0U) {
		if (ports != 0U) {
			error = sdw_port_deprepare(&link->ports, capture);
			if (error != 0)
				kern_logf("ace: port deprepare failed: %d\n", error);
		}

		error = ace_sdwshim_pdi_map(&ctl->io, &link->shim, audio_pdi(dir), 0, ACE_AUDIO_CHANNELS, capture);
		if (error != 0)
			kern_logf("ace: stream map clear failed: %d\n", error);

		if (dir == 0U) {
			error = ace_ctrl_losidv_set(&ctl->io, ctl->sdw_link.link_offset, hda->tag, 0);
			if (error != 0)
				kern_logf("ace: link ownership clear failed: %d\n", error);
		}
	}

	/* The clock reference is returned whatever the hardware says. */
	if (ctl->dir[dir].pll_held != 0U) {
		ctl->fn[0].ops->clock_put(ctl->fn[0].priv);
		ctl->dir[dir].pll_held = 0;
	}
}

/*
 * Starts the data: the stream's interrupt, the DMA, the data ports and the
 * codec's output (playback) or microphone (recording).
 *
 * The caller holds ctl_mutex.  A failure leaves some steps done; the caller
 * calls audio_halt.
 */
static int
audio_run(
	struct ace_controller *ctl,
	unsigned dir)
{
	struct ace_stream *hda;
	struct ace_link *link;
	unsigned long irq_flags;
	unsigned changed;
	uint32_t bit;
	int error;

	hda = ctl->dir[dir].hda;
	bit = (uint32_t)1U << hda->index;
	changed = 0;

	/* The data flows through the link the codec is on. */
	link = &ctl->links[ctl->fn[0].link];

	/* Lets the stream raise its interrupt, then tells the handler it runs. */
	ctl->io.update_shared32(ctl->io.context, ACE_REG_INTCTL, bit, bit);

	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->irq_running[dir] = 1U;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* The DMA runs first so the stream's FIFO is full when the bus starts. */
	error = ace_stream_start(hda);
	if (error != 0)
		return error;

	/* Then the data ports carry the data out to the codec. */
	error = sdw_port_enable(&link->ports, (int)dir);
	if (error != 0)
		return error;

	/* Recording ends here: last the codec's microphone is routed to the port. */
	if (dir != 0U) {
		error = audio_route_sync(ctl, 1U, NULL, &changed);
		if (error != 0)
			return error;

		/* Succeeded: the data flows. */
		return 0;
	}

	/* Last the codec's output is let through. */
	error = ctl->fn[0].ops->mute(ctl->fn[0].priv, 0);
	if (error != 0)
		return error;

	/*
	 * The amplifiers play once the data reaches them.  One that cannot play
	 * is left out of the route; the headphone goes on and the start does
	 * not fail.
	 */
	if (audio_route_speaker(ctl->route_out) != 0)
		audio_amps_play(ctl);

	/* Succeeded: the data flows. */
	return 0;
}

/*
 * Stops the data, as far as the hardware allows: the codec's output, the
 * data ports, the handler's count, the DMA, the stream's interrupt.
 *
 * The caller holds ctl_mutex.  floor is nonzero to freeze the position at
 * the fragment the framework counted, 0 to freeze it at the start of the
 * ring.  ports is nonzero to release the data ports too.  amps says how the
 * amplifiers that play are paused before the data stops (ACE_AUDIO_AMPS_*).
 * Returns the error of stopping the DMA; a DMA that cannot be stopped holds
 * the whole controller in reset and moves the controller to BROKEN.
 */
static int
audio_halt(
	struct ace_controller *ctl,
	unsigned dir,
	unsigned floor,
	unsigned ports,
	unsigned amps)
{
	struct ace_stream *hda;
	struct ace_link *link;
	unsigned long irq_flags;
	unsigned changed;
	unsigned flags;
	unsigned base;
	uint32_t bit;
	int error;

	hda = ctl->dir[dir].hda;
	bit = (uint32_t)1U << hda->index;
	flags = ace_pci_flags(ctl);
	changed = 0;

	/* The data flows through the link the codec is on. */
	link = &ctl->links[ctl->fn[0].link];

	/* The codec, the amplifiers behind it and the data ports need the link. */
	if ((flags & ACE_FLAG_LINK_ON) != 0U) {
		/*
		 * The amplifiers stop first, so they do not play what the mute
		 * cuts off.  Only playback has them and a mute to cut off.
		 */
		if (dir == 0U) {
			if (amps != ACE_AUDIO_AMPS_KEEP)
				audio_amps_pause(ctl, amps);

			error = ctl->fn[0].ops->mute(ctl->fn[0].priv, 1);
			if (error != 0)
				kern_logf("ace: mute failed: %d\n", error);
		}

		error = sdw_port_disable(&link->ports, (int)dir);
		if (error != 0)
			kern_logf("ace: port disable failed: %d\n", error);

		if (ports != 0U) {
			error = sdw_port_deprepare(&link->ports, (int)dir);
			if (error != 0)
				kern_logf("ace: port deprepare failed: %d\n", error);
		}

		/* The microphone is switched off once its data has stopped. */
		if (dir != 0U) {
			error = audio_route_sync(ctl, 0U, NULL, &changed);
			if (error != 0)
				kern_logf("ace: microphone off failed: %d\n", error);
		}
	}

	/* The handler stops counting, and the count to freeze at is read. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->irq_running[dir] = 0;
	base = 0;
	if (floor != 0U)
		base = ctl->irq_frag_done[dir];

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* A controller that is in reset has no DMA to stop. */
	if ((flags & ACE_FLAG_CTRL_UP) == 0U) {
		ace_stream_freeze(hda, base);

		return 0;
	}

	/* Stops the DMA, clears its status and its interrupt. */
	error = ace_stream_stop(hda, base);
	ctl->io.write8(ctl->io.context, ACE_STREAM_REG(hda->index, ACE_SD_STS), (uint8_t)ACE_SD_STS_EVENTS);
	ctl->io.update_shared32(ctl->io.context, ACE_REG_INTCTL, bit, 0);

	/* A DMA that cannot be stopped is stopped by holding the controller in reset. */
	if (error != 0) {
		audio_stuck(ctl, dir);

		return error;
	}

	/* Succeeded: the data is stopped. */
	return 0;
}

/*
 * Deals with a stream whose DMA does not stop: the controller is held in
 * reset, which stops every DMA, and the controller is broken until the next
 * resume rebuilds it.
 *
 * The caller holds ctl_mutex.
 */
static void
audio_stuck(
	struct ace_controller *ctl,
	unsigned dir)
{
	/* Names the stream for the log. */
	kern_logf("ace: stream %u stuck, controller held in reset\n", ctl->dir[dir].hda->index);

	/* Powers the link down and holds the controller in reset. */
	ace_pci_hw_down(ctl);

	/* The state says that prepare fails until a rebuild. */
	ace_setup_set_state(ctl, ACE_STATE_BROKEN);

	/* The worker keeps the stalled streams moving while the controller is broken. */
	ace_setup_request(ctl, 0);
}

/*
 * Forgets the ring a stream remembered.
 *
 * The caller holds ctl_mutex.  The position is frozen at the start so a read
 * after the stream went idle answers 0.
 */
static void
audio_forget(
	struct ace_controller *ctl,
	unsigned dir)
{
	struct ace_dir *item;

	item = &ctl->dir[dir];

	/* The ring belongs to the framework and is freed after stop. */
	item->ring = NULL;
	item->fragment_bytes = 0;
	item->fragments = 0;
	item->format = 0;
	ace_stream_freeze(item->hda, 0);
}

/*
 * Starts a stalled stream again with the ring it remembered, from the
 * fragment the framework counted, in a descriptor list rotated to begin
 * there.
 *
 * The caller holds ctl_mutex.  On an error the stream is put back to
 * stalled and holds no clock reference.
 */
static int
audio_restart(
	struct ace_controller *ctl,
	unsigned dir)
{
	struct ace_dir *item;
	unsigned long irq_flags;
	unsigned base;
	uint32_t position;
	int error;

	item = &ctl->dir[dir];

	/* Reads the fragment the framework expects next. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	base = ctl->irq_frag_done[dir];

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Programs the hardware from that fragment. */
	error = audio_prepare_hw(ctl, dir, item->ring, item->fragment_bytes, item->fragments, item->format, base);
	if (error == 0) {
		/* Logs where the hardware begins after the stream's reset. */
		position = ctl->io.read32(ctl->io.context, ACE_STREAM_DPIB(item->hda->index));
		kern_logf_debug(KERN_LOG_CLASS_AUDIO, "ace: stream %u resume at frag %u dpib %u\n", item->hda->index, base, (unsigned)position);

		error = audio_run(ctl, dir);
	}

	/* Puts back the start and the prepare, and stays stalled. */
	if (error != 0) {
		(void)audio_halt(ctl, dir, 1U, 0U, ACE_AUDIO_AMPS_PAUSE);
		audio_unprepare(ctl, dir, 1U);

		return error;
	}

	item->state = ACE_STREAM_RUNNING;

	/* Succeeded: the stream runs again. */
	return 0;
}

/*
 * Logs the errors the stream counted when it ran, if there were any, and
 * clears the count.
 *
 * The caller holds ctl_mutex.
 */
static void
audio_report_errors(
	struct ace_controller *ctl,
	unsigned dir)
{
	unsigned long irq_flags;
	unsigned errors;

	/* Reads and clears the count under the lock the handler counts under. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	errors = ctl->counters.stream_errors[dir];
	ctl->counters.stream_errors[dir] = 0;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Says nothing when the stream ran cleanly. */
	if (errors != 0U)
		kern_logf("ace: stream %u errors %u\n", ctl->dir[dir].hda->index, errors);
}

/*
 * Tells which data interface of the manager a direction's stream uses.
 */
static unsigned
audio_pdi(
	unsigned dir)
{
	/* Recording uses the interface after playback's. */
	if (dir != 0U)
		return ACE_AUDIO_PDI_CAPTURE;

	/* Playback. */
	return ACE_AUDIO_PDI_PLAYBACK;
}

/*
 * Tells how many amplifiers the machine has: the ones its firmware lists,
 * at most the two the controller carries.
 */
static unsigned
audio_amp_count(
	const struct ace_controller *ctl)
{
	unsigned count;

	count = ctl->fn[0].child_count;
	if (count > ACE_AMPS_EMBEDDED)
		count = ACE_AMPS_EMBEDDED;

	/* The number of amplifiers. */
	return count;
}

/*
 * Tells whether an output reaches the speaker.
 */
static int
audio_route_speaker(
	enum ace_out out)
{
	/* The speaker alone and the speaker with the headphone both reach it. */
	if (out == ACE_OUT_SPEAKER || out == ACE_OUT_BOTH)
		return 1;

	/* The other outputs do not. */
	return 0;
}

/*
 * Works out the level of the amplifier on one side, in quarter decibels,
 * from the mixer's volume.
 *
 * The codec's driver turns a percentage into the level; one that cannot
 * gives 0 dB.
 *
 * The caller holds ctl_mutex.
 */
static int
audio_amp_level(
	const struct ace_controller *ctl,
	unsigned side)
{
	unsigned percent;
	int quarter_db;
	int error;

	/* The left amplifier follows the left channel, the right one the right. */
	percent = ctl->volume[0].left;
	if (side != 0U)
		percent = ctl->volume[0].right;

	error = ctl->fn[0].ops->speaker_level(percent, &quarter_db);
	if (error != 0)
		return 0;

	/* The level in quarter decibels. */
	return quarter_db;
}

/*
 * Gives the amplifiers that are ready the level of the mixer.
 *
 * The caller holds ctl_mutex.  A failure is logged; the amplifier keeps
 * the level it had.
 */
static void
audio_amps_volume(
	struct ace_controller *ctl)
{
	unsigned count;
	unsigned index;
	int error;

	count = audio_amp_count(ctl);
	for (index = 0; index < count; index++) {
		/* An amplifier that is not ready is not touched. */
		if ((ctl->amp_ready & (1U << index)) == 0U)
			continue;
		if (ctl->amps[index].ops == NULL)
			continue;

		mutex_lock(&ctl->amp_mutex);

		error = ctl->amps[index].ops->volume_set(ctl->amps[index].priv, audio_amp_level(ctl, index));

		mutex_unlock(&ctl->amp_mutex);

		if (error != 0)
			kern_logf("ace: amp %u volume failed: %d\n", index, error);
	}
}

/*
 * Starts the amplifiers that are ready and have not been paused by a
 * protection event since the start.
 *
 * The caller holds ctl_mutex.  An amplifier that cannot start is failed and
 * leaves the route; the worker is asked to look again so the route follows.
 */
static void
audio_amps_play(
	struct ace_controller *ctl)
{
	unsigned count;
	unsigned index;
	int error;

	count = audio_amp_count(ctl);
	for (index = 0; index < count; index++) {
		/* An amplifier that is not ready, or that a protection event paused, stays quiet. */
		if ((ctl->amp_ready & (1U << index)) == 0U)
			continue;
		if ((ctl->amp_held & (1U << index)) != 0U)
			continue;
		if (ctl->amps[index].ops == NULL)
			continue;

		mutex_lock(&ctl->amp_mutex);

		/* Only one that is ready to play and does not play yet starts. */
		error = ctl->amps[index].ops->play(ctl->amps[index].priv, audio_amp_level(ctl, index));
		if (error == EAGAIN) {
			mutex_unlock(&ctl->amp_mutex);

			continue;
		}

		/* One that does not play is given up. */
		if (error != 0) {
			kern_logf("ace: amp %u play failed: %d\n", index, error);

			ctl->amps[index].ops->give_up(ctl->amps[index].priv);
			ctl->amp_ready &= ~(1U << index);
		}

		mutex_unlock(&ctl->amp_mutex);

		if (error != 0)
			ace_setup_request(ctl, 0);
	}
}

/*
 * Pauses the amplifiers that play.
 *
 * The caller holds ctl_mutex.  amps is ACE_AUDIO_AMPS_PAUSE to wait for the
 * locks, ACE_AUDIO_AMPS_QUICK to do nothing for an amplifier whose locks are
 * not free.  A failure is logged; the amplifier is paused as far as the
 * hardware answers.
 */
static void
audio_amps_pause(
	struct ace_controller *ctl,
	unsigned amps)
{
	unsigned count;
	unsigned index;
	int error;

	count = audio_amp_count(ctl);
	for (index = 0; index < count; index++) {
		/* An amplifier that is not ready never played, and one being set up must not be waited for. */
		if ((ctl->amp_ready & (1U << index)) == 0U)
			continue;
		if (ctl->amps[index].ops == NULL)
			continue;

		/* A quick pause takes no lock it has to wait for. */
		if (amps == ACE_AUDIO_AMPS_QUICK) {
			if (mutex_trylock(&ctl->amp_mutex) == 0)
				continue;

			error = ctl->amps[index].ops->pause(ctl->amps[index].priv, 1);
		} else {
			mutex_lock(&ctl->amp_mutex);

			error = ctl->amps[index].ops->pause(ctl->amps[index].priv, 0);
		}

		mutex_unlock(&ctl->amp_mutex);

		if (error != 0)
			kern_logf("ace: amp %u pause failed: %d\n", index, error);
	}
}
