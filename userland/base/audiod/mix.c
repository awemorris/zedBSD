/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mixing and conversion.
 *
 * Samples are carried as 32-bit integers (S16 is shifted up 16 bits), so
 * one S16 stream at the device's rate and unity volume comes out exactly
 * as it went in.  A stream whose rate differs from the device's is
 * converted by the rate converter (asrc.c, a windowed-sinc filter), at
 * the nominal ratio; equal rates are never converted.  Should the
 * converter not be had (no memory), linear interpolation with a 32.32
 * fixed-point position stands in.
 */

#include "userland/base/audiod/audiod.h"
#include "userland/base/audiod/asrc.h"

#include <uapi/audio.h>

#include <stdlib.h>
#include <string.h>

/* The feedback sound: its pitch, its length and rise in milliseconds, and its peak (-12 dBFS of the mix's scale). */
#define FEEDBACK_HZ		880.0
#define FEEDBACK_MS		100U
#define FEEDBACK_RISE_MS	5U
#define FEEDBACK_PEAK		536870912.0

/* The frames a rate converter takes or gives at a time, and the mix's full scale. */
#define CONVERT_CHUNK_FRAMES	256U
#define CONVERT_SCALE		2147483648.0

/* The factor of full volume (1/65536), and the percents the device volume has (0..100). */
#define SOFT_UNITY		65536U
#define SOFT_PERCENTS		101U

/*
 * The device volume audiod applies itself, per percent, in 1/65536:
 * the curve dB(p) = 50 * log10(p / 100), so 25, 50 and 75 % are -30, -15
 * and -6 dB and the steps sound even; 0 is silent.  Read only, for the
 * process.
 */
static const uint32_t volume_factors[SOFT_PERCENTS] = {
	0U, 1U, 4U, 10U, 21U, 37U, 58U, 85U,
	119U, 159U, 207U, 263U, 327U, 399U, 481U, 571U,
	671U, 781U, 901U, 1031U, 1172U, 1324U, 1488U, 1663U,
	1849U, 2048U, 2259U, 2483U, 2719U, 2968U, 3231U, 3507U,
	3796U, 4100U, 4418U, 4750U, 5096U, 5457U, 5834U, 6225U,
	6632U, 7054U, 7492U, 7946U, 8416U, 8902U, 9405U, 9925U,
	10461U, 11015U, 11585U, 12173U, 12779U, 13402U, 14043U, 14702U,
	15380U, 16076U, 16790U, 17523U, 18275U, 19046U, 19836U, 20646U,
	21475U, 22324U, 23192U, 24081U, 24989U, 25918U, 26867U, 27837U,
	28828U, 29839U, 30872U, 31925U, 33000U, 34096U, 35214U, 36354U,
	37515U, 38698U, 39904U, 41132U, 42382U, 43654U, 44950U, 46268U,
	47609U, 48973U, 50360U, 51771U, 53205U, 54662U, 56144U, 57649U,
	59178U, 60731U, 62308U, 63910U, 65536U,
};

static uint64_t mix_converted(struct audiod_stream *stream, uint64_t read_position, uint64_t available, const uint32_t volume[2],
    int64_t *mix, uint32_t frames, int *missing);
static int capture_converted(struct audiod_stream *stream, const int32_t *frames, uint32_t count, uint64_t *write_position,
    uint64_t read_position);
static float convert_in(int64_t sample);
static int64_t convert_out(float sample);
static void fetch(const struct audiod_stream *stream, uint64_t position, int64_t sample[2]);
static void store(struct audiod_stream *stream, uint64_t position, const int64_t sample[2]);
static int32_t clamp32(int64_t value);
static int32_t sample_from_float(float value);
static void audiod_played_store(struct audiod_stream *stream, uint64_t position, int64_t time_ns);
static void played_pair_store(struct audiod_shm_header *shm, uint64_t position, int64_t time_ns);
static void record_stream(struct audiod_stream *stream, const int32_t *frames, uint32_t count, int64_t end_ns);
static void monitor_take(struct audiod_device *device, const int64_t *mix, uint32_t frames);
static int64_t monitor_end_ns(const struct audiod_device *device);
static void device_to_stereo(const struct audiod_device *device, const uint8_t *in, uint32_t frames, int32_t *out);
static void feedback_mix(struct audiod_device *device, int64_t *mix, uint32_t frames);
static void soft_volume(const struct audiod_device *device, int64_t *mix, uint32_t frames);
static uint32_t soft_gain(uint32_t percent);
static double series_cos(double x);
static double series_sin(double x);

/* Reports the bytes of one frame in a device's format (KERN_AUDIO_FORMAT_*). */
uint32_t
audiod_frame_bytes(
	uint32_t format,
	uint32_t channels)
{
	if (format == KERN_AUDIO_FORMAT_U8)
		return 1U * channels;
	if (format == KERN_AUDIO_FORMAT_S16_LE)
		return 2U * channels;
	if (format == KERN_AUDIO_FORMAT_S24_3LE)
		return 3U * channels;
	return 4U * channels;
}

/* Reports the bytes of one frame in a stream's format (AUDIOD_FORMAT_*, numbers apart from the devices'). */
uint32_t
audiod_stream_frame_bytes(
	uint32_t format,
	uint32_t channels)
{
	/* 16 bits a sample, or 32 (an integer or a float). */
	if (format == AUDIOD_FORMAT_S16_LE)
		return 2U * channels;
	return 4U * channels;
}

/* Sets how far a stream moves through its source per frame it produces. */
void
audiod_stream_rates(
	struct audiod_stream *stream,
	const struct audiod_device *device)
{
	uint64_t from;
	uint64_t to;

	/*
	 * Playback reads the stream at its rate for the device; capture the
	 * reverse, from the capture's rate, and a monitor from the mix's.
	 */
	from = stream->rate;
	to = device->rate;
	if (stream->direction == AUDIOD_CAPTURE) {
		from = device->capture_rate;
		to = stream->rate;
	}

	/* A monitor's frames come at the device's playback rate. */
	if (stream->direction == AUDIOD_MONITOR) {
		from = device->rate;
		to = stream->rate;
	}

	/* Source frames a device frame, in 32.32. */
	stream->step = (from << 32) / to;

	/* A recording starts at the first real frame; index 0 is the carry. */
	stream->phase = 0;
	if (stream->direction != AUDIOD_PLAYBACK)
		stream->phase = (uint64_t)1 << 32;
	stream->carry[0] = 0;
	stream->carry[1] = 0;

	/* Equal rates need no converter. */
	if (from == to) {
		audiod_stream_converter_free(stream);
		return;
	}

	/* The converter for these rates, from silence; one for others is made anew. */
	if (stream->converter != NULL && stream->converter->rate_in == from && stream->converter->rate_out == to) {
		asrc_reset(stream->converter);
		return;
	}
	audiod_stream_converter_free(stream);
	stream->converter = malloc(sizeof(*stream->converter));
	if (stream->converter == NULL)
		return;
	if (asrc_init(stream->converter, (uint32_t)from, (uint32_t)to, 2U) != 0) {
		free(stream->converter);
		stream->converter = NULL;
	}
}

/* Frees a stream's rate converter, when it has one. */
void
audiod_stream_converter_free(
	struct audiod_stream *stream)
{
	/* Nothing to free. */
	if (stream->converter == NULL)
		return;

	/* The table, then the converter. */
	asrc_free(stream->converter);
	free(stream->converter);
	stream->converter = NULL;
}

/*
 * Makes the feedback sound for the device's rate: FEEDBACK_MS
 * of a FEEDBACK_HZ sine that rises over FEEDBACK_RISE_MS and falls away to
 * nothing, the same on both channels, at FEEDBACK_PEAK.  The sine comes
 * from a two-term recurrence (no libm).  Returns 0, or -1 without memory
 * (then no feedback sound plays).
 */
int
audiod_feedback_make(
	struct audiod_device *device)
{
	int32_t *frames;
	double coefficient;
	double previous;
	double current;
	double next;
	double envelope;
	double left;
	uint32_t length;
	uint32_t rise;
	uint32_t index;

	/* Its length and rise in frames. */
	length = device->rate * FEEDBACK_MS / 1000U;
	rise = device->rate * FEEDBACK_RISE_MS / 1000U;
	if (length == 0U || rise == 0U || rise >= length)
		return -1;

	/* Room for it as stereo frames. */
	frames = malloc((size_t)length * 2U * sizeof(*frames));
	if (frames == NULL)
		return -1;

	/* The recurrence sin((n + 1) w) = 2 cos(w) sin(n w) - sin((n - 1) w), from sin(0) and sin(w). */
	coefficient = 2.0 * series_cos(2.0 * 3.14159265358979323846 * FEEDBACK_HZ / (double)device->rate);
	previous = 0.0;
	current = series_sin(2.0 * 3.14159265358979323846 * FEEDBACK_HZ / (double)device->rate);

	/* Each frame: the sine under its envelope, a straight rise and then a square fall to nothing. */
	for (index = 0U; index < length; index++) {
		if (index < rise) {
			envelope = (double)index / (double)rise;
		} else {
			left = 1.0 - (double)(index - rise) / (double)(length - rise);
			envelope = left * left;
		}

		/* The sample on both channels, and the next sine. */
		frames[index * 2U] = (int32_t)(previous * envelope * FEEDBACK_PEAK);
		frames[index * 2U + 1U] = frames[index * 2U];
		next = coefficient * current - previous;
		previous = current;
		current = next;
	}

	/* Succeeded: the sound is kept, not playing until asked for. */
	device->feedback = frames;
	device->feedback_length = length;
	device->feedback_next = length;
	return 0;
}

/*
 * Mixes one device period of every running playback stream into out, in
 * the device's format.  A stream that has less than the period plays what
 * it has and silence after it; a stream whose shared memory faults is
 * marked broken and left out.
 */
void
audiod_mix_period(
	struct audiod_device *device,
	uint8_t *out)
{
	struct audiod_client *client;
	struct audiod_stream *stream;
	struct audiod_shm_header *shm;
	int64_t *mix;
	int64_t a[2];
	int64_t b[2];
	int64_t value;
	uint64_t write_position;
	uint64_t read_position;
	uint64_t available;
	uint64_t index;
	uint64_t fraction;
	uint64_t consumed;
	uint32_t frames;
	uint32_t samples;
	uint32_t i;
	uint32_t channel;
	uint32_t volume[2];
	int16_t sample16;
	int32_t sample32;
	uint32_t gain;
	int missing;
	int plays;

	/* The period, started from silence. */
	frames = device->period_frames;
	mix = device->mix;
	memset(mix, 0, (size_t)frames * 2U * sizeof(*mix));

	/* Every running playback stream of every client. */
	for (client = audiod_clients; client != NULL; client = client->next) {
		for (stream = client->streams; stream != NULL; stream = stream->next) {
			if (stream->direction != AUDIOD_PLAYBACK ||
			    !stream->running || stream->broken)
				continue;

			/*
			 * Held since its output went away, its output not open yet,
			 * or media while a call is on the speaker: the
			 * stream waits.
			 */
			plays = audiod_route_stream_plays(stream);
			if (stream->held || !plays)
				continue;
			gain = audiod_route_stream_gain(stream);
			shm = stream->shm;

			/*
			 * A fault in the stream's memory ends this stream only.
			 * sigsetjmp stays in the condition: the C standard allows it
			 * only there or as a statement of its own, not in an
			 * assignment (an exception to the call-in-condition rule).
			 */
			if (sigsetjmp(audiod_bus_jump, 1) != 0) {
				audiod_bus_armed = 0;
				stream->broken = 1;
				continue;
			}

			/* From here a fault jumps back above. */
			audiod_bus_armed = 1;

			/* The client's position is checked, not trusted. */
			write_position = audiod_position_load(&shm->write_position,
			    &shm->write_sequence);
			read_position = audiod_position_load(&shm->read_position, &shm->read_sequence);
			available = write_position - read_position;
			if (write_position < read_position ||
			    available > stream->capacity_frames) {
				audiod_bus_armed = 0;
				stream->broken = 1;
				continue;
			}

			/* The stream's volume, under a call's gain; muted is silence. */
			volume[0] = (uint32_t)(((uint64_t)stream->volume_left * gain) >> 16);
			volume[1] = (uint32_t)(((uint64_t)stream->volume_right * gain) >> 16);
			if (stream->muted) {
				volume[0] = 0U;
				volume[1] = 0U;
			}

			/* Each frame of the period, while the stream has one, through the converter when the rates differ. */
			missing = 0;
			consumed = 0;
			if (stream->converter != NULL) {
				consumed = mix_converted(stream, read_position, available, volume, mix, frames, &missing);
			} else {
				for (i = 0; i < frames; i++) {
					index = stream->phase >> 32;
					fraction = stream->phase & 0xffffffffULL;
					if (index + (fraction != 0) >= available) {
						missing = 1;
						break;
					}

					/* The frame, and the next one's share of it. */
					fetch(stream, read_position + index, a);
					if (fraction != 0) {
						fetch(stream, read_position + index + 1, b);
						for (channel = 0; channel < 2; channel++) {
							a[channel] += ((b[channel] - a[channel]) *
							    (int64_t)(fraction >> 16)) >> 16;
						}
					}

					/* Added to the mix at the stream's volume. */
					for (channel = 0; channel < 2; channel++) {
						value = (a[channel] * (int64_t)volume[channel]) >> 16;
						mix[i * 2 + channel] += value;
					}

					/* On through the stream. */
					stream->phase += stream->step;
				}
			}

			/* The stream's memory is no longer touched. */
			audiod_bus_armed = 0;

			/* Gives the consumed frames back to the client (interpolation counts them by its position). */
			if (stream->converter == NULL) {
				consumed = stream->phase >> 32;
				if (consumed > available)
					consumed = available;
			}

			/*
			 * Draining, a last frame that waits for a next one to
			 * interpolate towards never gets it; it is dropped.
			 */
			if (missing && stream->draining)
				consumed = available;
			if (stream->converter == NULL)
				stream->phase -= consumed << 32;
			read_position += consumed;
			audiod_position_store(&shm->read_position, &shm->read_sequence,
			    read_position);
			audiod_played_store(stream, read_position, audiod_now_ns());

			/* A stream that ran dry while playing has underrun; a drain expects to. */
			if (missing && !stream->draining && read_position == write_position) {
				shm->underruns++;
				if (shm->underruns != stream->underruns_reported) {
					stream->underruns_reported = shm->underruns;
					audiod_send_event(stream, AUDIOD_UNDERRUN, shm->underruns);
				}
			}

			/* A drain completes once the device has played what is mixed now. */
			if (stream->draining && stream->drain_target == 0 &&
			    read_position == write_position)
				stream->drain_target = device->written +
				    (uint64_t)frames * device->frame_bytes +
				    device->lead_bytes + 2U * device->fragment_bytes;

			/* Asks for more once a period's room has opened since the last ask. */
			if (!stream->draining &&
			    stream->capacity_frames - (write_position - read_position) >=
			    stream->period_frames &&
			    read_position - stream->last_request >= stream->period_frames) {
				stream->last_request = read_position;
				audiod_send_event(stream, AUDIOD_REQUEST, 0);
			}
		}
	}

	/* What the streams play, before the feedback sound, the routes and the device volume, to the monitor streams. */
	monitor_take(device, mix, frames);

	/*
	 * The feedback sound over the streams, the period taken where the
	 * routes say (a daemon's sink, a call's legs), then the
	 * volume audiod applies itself to the device.
	 */
	feedback_mix(device, mix, frames);
	audiod_flow_playback(device, mix, frames);
	soft_volume(device, mix, frames);

	/*
	 * Writes the mix in the device's format and channels, saturating: a
	 * mono device gets the average of the two, one of more channels the
	 * left and right on its first two and silence on the rest.
	 */
	samples = frames * device->channels;
	for (i = 0; i < samples; i++) {
		channel = i % device->channels;
		value = 0;
		if (device->channels == 1U)
			value = (mix[i * 2U] + mix[i * 2U + 1U]) / 2;
		else if (channel < 2U)
			value = mix[(i / device->channels) * 2U + channel];
		if (device->format == KERN_AUDIO_FORMAT_U8) {
			value = (value >> 24) + 128;
			if (value > 255)
				value = 255;
			if (value < 0)
				value = 0;
			out[i] = (uint8_t)value;
		} else if (device->format == KERN_AUDIO_FORMAT_S16_LE) {
			/* S16: the top 16 bits, saturated. */
			value >>= 16;
			if (value > 32767)
				value = 32767;
			if (value < -32768)
				value = -32768;
			sample16 = (int16_t)value;
			memcpy(out + i * 2U, &sample16, 2);
		} else if (device->format == KERN_AUDIO_FORMAT_S24_3LE) {
			sample32 = clamp32(value);
			out[i * 3U + 0U] = (uint8_t)(((uint32_t)sample32 >> 8) & 0xffU);
			out[i * 3U + 1U] = (uint8_t)(((uint32_t)sample32 >> 16) & 0xffU);
			out[i * 3U + 2U] = (uint8_t)(((uint32_t)sample32 >> 24) & 0xffU);
		} else if (device->format == KERN_AUDIO_FORMAT_S24_LE) {
			sample32 = clamp32(value) >> 8;
			memcpy(out + i * 4U, &sample32, 4);
		} else {
			/* S32: saturated. */
			sample32 = clamp32(value);
			memcpy(out + i * 4U, &sample32, 4);
		}
	}
}

/*
 * Hands one captured device period to every running capture stream, in
 * its format and at its rate.  A stream whose reader has fallen a whole
 * ring behind loses the new frames and counts an overrun.
 */
void
audiod_capture_period(
	struct audiod_device *device,
	const uint8_t *in)
{
	struct audiod_client *client;
	struct audiod_stream *stream;
	const int32_t *frames;
	int64_t now_ns;
	uint32_t count;

	count = device->capture_period_frames;
	device_to_stereo(device, in, count, device->capture_frames);

	/*
	 * Over a call the device's period is the user's voice to the far side;
	 * the streams record the media input, a daemon's source in place of
	 * the device's when the route says.
	 */
	audiod_flow_capture(device, device->capture_frames, count);
	audiod_flow_input(device, device->capture_frames, count);
	frames = device->capture_frames;

	/* Every running capture stream of every client, the period having come in now. */
	now_ns = audiod_now_ns();
	for (client = audiod_clients; client != NULL; client = client->next) {
		for (stream = client->streams; stream != NULL; stream = stream->next) {
			if (stream->direction != AUDIOD_CAPTURE ||
			    !stream->running || stream->broken)
				continue;
			record_stream(stream, frames, count, now_ns);
		}
	}
}

/*
 * Records stereo frames at the device's rate into a stream that records,
 * in its format and at its rate, and publishes the position reached with
 * end_ns, the time of that position.  A reader that has fallen a whole
 * ring behind loses the new frames and counts an overrun; a fault in the
 * stream's memory, or positions that cannot be, end this stream only.
 */
static void
record_stream(
	struct audiod_stream *stream,
	const int32_t *frames,
	uint32_t count,
	int64_t end_ns)
{
	struct audiod_shm_header *shm;
	int64_t a[2];
	int64_t b[2];
	uint64_t write_position;
	uint64_t read_position;
	uint64_t index;
	uint64_t fraction;
	uint32_t channel;
	int overran;

	/*
	 * A fault comes back here; sigsetjmp stays in the condition, as the
	 * C standard allows it only there or as a statement of its own.
	 */
	shm = stream->shm;
	if (sigsetjmp(audiod_bus_jump, 1) != 0) {
		audiod_bus_armed = 0;
		stream->broken = 1;
		return;
	}

	/* A fault from here ends the stream. */
	audiod_bus_armed = 1;

	/* The reader's position is checked, not trusted. */
	write_position = audiod_position_load(&shm->write_position, &shm->write_sequence);
	read_position = audiod_position_load(&shm->read_position,
	    &shm->read_sequence);
	if (read_position > write_position ||
	    write_position - read_position > stream->capacity_frames) {
		audiod_bus_armed = 0;
		stream->broken = 1;
		return;
	}

	/* Through the converter when the rates differ; otherwise source frame 0 is the previous period's last frame. */
	overran = 0;
	if (stream->converter != NULL) {
		overran = capture_converted(stream, frames, count, &write_position, read_position);
	} else {
		for (;;) {
			index = stream->phase >> 32;
			fraction = stream->phase & 0xffffffffULL;
			if (index + (fraction != 0) > count)
				break;

			/* Each channel, between the two source frames. */
			for (channel = 0; channel < 2; channel++) {
				if (index == 0)
					a[channel] = stream->carry[channel];
				else
					a[channel] = frames[(index - 1) * 2 + channel];

				/* Between them, by the phase's fraction. */
				if (fraction != 0) {
					b[channel] = frames[index * 2 + channel];
					a[channel] += ((b[channel] - a[channel]) *
					    (int64_t)(fraction >> 16)) >> 16;
				}
			}

			/* Stored where there is room, else the reader is behind. */
			if (write_position - read_position < stream->capacity_frames) {
				store(stream, write_position, a);
				write_position++;
			} else {
				overran = 1;
			}

			/* The next output frame's place. */
			stream->phase += stream->step;
		}

		/* The phase counts from the next period, its last frame kept. */
		stream->phase -= (uint64_t)count << 32;
		stream->carry[0] = frames[(count - 1) * 2];
		stream->carry[1] = frames[(count - 1) * 2 + 1];
	}

	/* The pair before the position, so that a reader the position wakes sees it. */
	played_pair_store(shm, write_position, end_ns);
	audiod_position_store(&shm->write_position, &shm->write_sequence,
	    write_position);
	audiod_bus_armed = 0;

	/* An overrun is counted and told once. */
	if (overran) {
		shm->overruns++;
		if (shm->overruns != stream->overruns_reported) {
			stream->overruns_reported = shm->overruns;
			audiod_send_event(stream, AUDIOD_OVERRUN, shm->overruns);
		}
	}

	/* Tells the reader once a period has arrived since the last word. */
	if (write_position - stream->last_request >= stream->period_frames) {
		stream->last_request = write_position;
		audiod_send_event(stream, AUDIOD_REQUEST, 0);
	}
}

/*
 * Records the period's mix of the streams into every running monitor
 * stream.  Without one, nothing is done.
 */
static void
monitor_take(
	struct audiod_device *device,
	const int64_t *mix,
	uint32_t frames)
{
	struct audiod_client *client;
	struct audiod_stream *stream;
	int64_t end_ns;
	uint32_t index;
	unsigned wanted;

	/* Whether any monitor stream runs. */
	wanted = 0U;
	for (client = audiod_clients; client != NULL; client = client->next) {
		for (stream = client->streams; stream != NULL; stream = stream->next) {
			if (stream->direction == AUDIOD_MONITOR &&
			    stream->running &&
			    !stream->broken)
				wanted = 1U;
		}
	}

	/* Nobody records the mix. */
	if (wanted == 0U)
		return;

	/* The mix, saturated to 32 bits. */
	for (index = 0U; index < frames * 2U; index++)
		device->monitor[index] = clamp32(mix[index]);

	/* To each of them, with the time its last sample is heard. */
	end_ns = monitor_end_ns(device);
	for (client = audiod_clients; client != NULL; client = client->next) {
		for (stream = client->streams; stream != NULL; stream = stream->next) {
			if (stream->direction != AUDIOD_MONITOR ||
			    !stream->running ||
			    stream->broken)
				continue;

			/* The period into its ring. */
			record_stream(stream, device->monitor, frames, end_ns);
		}
	}
}

/*
 * Gives the time the last sample of the period being mixed is heard where
 * the streams play: after a daemon's sink's delay, with a device or not;
 * after what waits in the device's ring; or on audiod's clock without
 * either.
 */
static int64_t
monitor_end_ns(
	const struct audiod_device *device)
{
	uint64_t ahead;
	double period;
	double seconds;
	int64_t now_ns;
	int to_sink;

	/* Into a daemon's sink, after the sink's delay (the period in it). */
	to_sink = audiod_route_streams_to_sink();
	if (to_sink) {
		seconds = audiod_route_output_delay();
	} else if (device->dsp < 0) {
		/* Without a device the period due at timer_next_ns is heard one period later. */
		period = (double)device->period_frames / (double)device->rate;
		return device->timer_next_ns + (int64_t)(period * 1000000000.0);
	} else {
		/* Into the device, after what it has not taken yet, this period and its lead. */
		ahead = device->written + device->fragment_bytes - device->consumed + device->lead_bytes;
		seconds = (double)(ahead / device->frame_bytes) / (double)device->rate;
	}

	/* Succeeded: from now. */
	now_ns = audiod_now_ns();
	return now_ns + (int64_t)(seconds * 1000000000.0);
}

/*
 * Publishes where playback has got to and when, as one pair: a reader
 * retries while the sequence is odd or changed.  The position is what is
 * heard now: what was read, the period being mixed included, less the
 * output's delay, never going back (an output that changed holds it until
 * it catches up).
 */
static void
audiod_played_store(
	struct audiod_stream *stream,
	uint64_t position,
	int64_t time_ns)
{
	struct audiod_shm_header *shm;
	uint64_t delay;

	/* Heard now, monotonic. */
	shm = stream->shm;
	delay = (uint64_t)(audiod_route_output_delay() * (double)audiod_device.rate * (double)stream->step / 4294967296.0);
	if (position > delay)
		position -= delay;
	else
		position = 0U;
	if (position < stream->played_last)
		position = stream->played_last;
	stream->played_last = position;

	/* The pair. */
	played_pair_store(shm, position, time_ns);
}

/* Publishes a position and its time as one pair: the sequence is odd while they change. */
static void
played_pair_store(
	struct audiod_shm_header *shm,
	uint64_t position,
	int64_t time_ns)
{
	uint32_t current;

	/* The two values between an odd sequence and the next even one. */
	current = shm->played_sequence;
	__atomic_store_n(&shm->played_sequence, current + 1U, __ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	shm->played_position = position;
	shm->played_time_ns = time_ns;
	__atomic_store_n(&shm->played_sequence, current + 2U, __ATOMIC_RELEASE);
}

/*
 * Mixes one period of a playback stream through its rate converter: the
 * stream's frames from read_position, of which available are there, are
 * offered a chunk at a time, and what the converter makes is added to the
 * mix at the stream's volume.  Returns the frames the converter took;
 * *missing is set when the period could not be filled.  The stream's
 * memory is guarded by the caller.
 */
static uint64_t
mix_converted(
	struct audiod_stream *stream,
	uint64_t read_position,
	uint64_t available,
	const uint32_t volume[2],
	int64_t *mix,
	uint32_t frames,
	int *missing)
{
	static float input[CONVERT_CHUNK_FRAMES * 2U];
	static float output[CONVERT_CHUNK_FRAMES * 2U];
	int64_t sample[2];
	uint64_t consumed;
	uint64_t offer;
	size_t room;
	size_t made;
	size_t used;
	size_t index;
	uint32_t filled;
	uint32_t channel;

	/* Until the period is full, or the stream and the converter have nothing more. */
	consumed = 0U;
	filled = 0U;
	while (filled < frames) {
		/* The next chunk of the stream, as floats of the mix's scale. */
		offer = available - consumed;
		if (offer > CONVERT_CHUNK_FRAMES)
			offer = CONVERT_CHUNK_FRAMES;
		for (index = 0U; index < offer; index++) {
			fetch(stream, read_position + consumed + index, sample);
			input[index * 2U] = convert_in(sample[0]);
			input[index * 2U + 1U] = convert_in(sample[1]);
		}

		/* Converted into what is left of the period. */
		room = frames - filled;
		if (room > CONVERT_CHUNK_FRAMES)
			room = CONVERT_CHUNK_FRAMES;
		made = asrc_process(stream->converter, input, (size_t)offer, output, room, &used);

		/* Added at the stream's volume. */
		for (index = 0U; index < made; index++) {
			for (channel = 0U; channel < 2U; channel++)
				mix[(filled + index) * 2U + channel] += (convert_out(output[index * 2U + channel]) * (int64_t)volume[channel]) >> 16;
		}
		consumed += used;
		filled += (uint32_t)made;

		/* Neither taken nor made: the stream ran dry. */
		if (made == 0U && used == 0U)
			break;
	}

	/* Succeeded: what was taken, and whether the period is short. */
	*missing = filled < frames;
	return consumed;
}

/*
 * Records one device period into a capture stream through its rate
 * converter, a chunk at a time, from write_position while the ring has
 * room.  Returns 1 when frames were lost for want of room (an overrun).
 */
static int
capture_converted(
	struct audiod_stream *stream,
	const int32_t *frames,
	uint32_t count,
	uint64_t *write_position,
	uint64_t read_position)
{
	static float input[CONVERT_CHUNK_FRAMES * 2U];
	static float output[CONVERT_CHUNK_FRAMES * 2U];
	int64_t sample[2];
	uint32_t offered;
	uint32_t chunk;
	size_t taken;
	size_t made;
	size_t used;
	size_t index;
	int overran;

	/* Each chunk of the period, as floats of the mix's scale. */
	overran = 0;
	for (offered = 0U; offered < count; offered += chunk) {
		chunk = count - offered;
		if (chunk > CONVERT_CHUNK_FRAMES)
			chunk = CONVERT_CHUNK_FRAMES;
		for (index = 0U; index < chunk * 2U; index++)
			input[index] = convert_in(frames[offered * 2U + index]);

		/* All of it through the converter, its output stored while the ring has room. */
		taken = 0U;
		while (taken < chunk) {
			made = asrc_process(stream->converter, input + taken * 2U, chunk - taken, output, CONVERT_CHUNK_FRAMES, &used);
			for (index = 0U; index < made; index++) {
				if (*write_position - read_position >= stream->capacity_frames) {
					overran = 1;
					continue;
				}
				sample[0] = convert_out(output[index * 2U]);
				sample[1] = convert_out(output[index * 2U + 1U]);
				store(stream, *write_position, sample);
				(*write_position)++;
			}
			taken += used;
			if (made == 0U && used == 0U)
				break;
		}
	}

	/* Succeeded: whether frames were lost. */
	return overran;
}

/* Gives a sample of the mix's scale as a float of full scale 1. */
static float
convert_in(
	int64_t sample)
{
	/* Scaled. */
	return (float)((double)sample / CONVERT_SCALE);
}

/* Gives a converter's float sample at the mix's scale, saturated to 32 bits. */
static int64_t
convert_out(
	float sample)
{
	double value;

	/* Scaled and saturated. */
	value = (double)sample * CONVERT_SCALE;
	if (value > 2147483647.0)
		value = 2147483647.0;
	if (value < -2147483648.0)
		value = -2147483648.0;
	return (int64_t)value;
}

/* Reads one frame of a stream as two 32-bit samples. */
static void
fetch(
	const struct audiod_stream *stream,
	uint64_t position,
	int64_t sample[2])
{
	const uint8_t *frame;
	uint32_t channel;
	int16_t s16;
	int32_t s32;
	float f32;

	frame = stream->ring + (size_t)(position % stream->capacity_frames) * stream->frame_bytes;
	for (channel = 0; channel < stream->channels && channel < 2U; channel++) {
		if (stream->format == AUDIOD_FORMAT_S16_LE) {
			memcpy(&s16, frame + channel * 2U, 2);
			sample[channel] = (int64_t)s16 * 65536;
		} else if (stream->format == AUDIOD_FORMAT_S32_LE) {
			memcpy(&s32, frame + channel * 4U, 4);
			sample[channel] = s32;
		} else {
			memcpy(&f32, frame + channel * 4U, 4);
			sample[channel] = sample_from_float(f32);
		}
	}

	/* A mono stream plays on both channels. */
	if (stream->channels == 1U)
		sample[1] = sample[0];
}

/* Writes one frame of two 32-bit samples in the stream's format. */
static void
store(
	struct audiod_stream *stream,
	uint64_t position,
	const int64_t sample[2])
{
	uint8_t *frame;
	int64_t value[2];
	uint32_t channel;
	int16_t s16;
	int32_t s32;
	float f32;

	frame = stream->ring + (size_t)(position % stream->capacity_frames) * stream->frame_bytes;
	value[0] = sample[0];
	value[1] = sample[1];

	/* A mono stream records the average of the two channels. */
	if (stream->channels == 1U)
		value[0] = (sample[0] + sample[1]) / 2;
	for (channel = 0; channel < stream->channels && channel < 2U; channel++) {
		if (stream->format == AUDIOD_FORMAT_S16_LE) {
			s16 = (int16_t)(clamp32(value[channel]) >> 16);
			memcpy(frame + channel * 2U, &s16, 2);
		} else if (stream->format == AUDIOD_FORMAT_S32_LE) {
			s32 = clamp32(value[channel]);
			memcpy(frame + channel * 4U, &s32, 4);
		} else {
			f32 = (float)clamp32(value[channel]) / 2147483648.0f;
			memcpy(frame + channel * 4U, &f32, 4);
		}
	}
}

/* Saturates to 32 bits. */
static int32_t
clamp32(
	int64_t value)
{
	if (value > INT32_MAX)
		return INT32_MAX;
	if (value < INT32_MIN)
		return INT32_MIN;
	return (int32_t)value;
}

/* Gives a float sample (full scale 1) as 32 bits: saturated at full scale, silence for what is not a number. */
static int32_t
sample_from_float(
	float value)
{
	/* Full scale and past it. */
	if (value >= 1.0f)
		return INT32_MAX;
	if (value <= -1.0f)
		return INT32_MIN;

	/* Not a number. */
	if (value != value)
		return 0;

	/* Succeeded: scaled. */
	return (int32_t)(value * 2147483648.0f);
}

/*
 * Converts captured frames, in the capture's format and channels, to
 * stereo 32-bit samples: a mono capture on both channels, one of more
 * channels by its first two.
 */
static void
device_to_stereo(
	const struct audiod_device *device,
	const uint8_t *in,
	uint32_t frames,
	int32_t *out)
{
	const uint8_t *p;
	uint32_t channels;
	uint32_t source;
	uint32_t format;
	uint32_t i;
	uint32_t channel;
	uint32_t u;
	int16_t s16;
	int32_t s32;

	channels = device->capture_channels;
	format = device->capture_format;
	for (i = 0; i < frames; i++) {
		for (channel = 0; channel < 2U; channel++) {
			source = i * channels + (channel < channels ? channel : 0U);
			if (format == KERN_AUDIO_FORMAT_U8) {
				out[i * 2 + channel] = ((int32_t)in[source] - 128) * 16777216;
			} else if (format == KERN_AUDIO_FORMAT_S16_LE) {
				memcpy(&s16, in + source * 2U, 2);
				out[i * 2 + channel] = (int32_t)s16 * 65536;
			} else if (format == KERN_AUDIO_FORMAT_S24_3LE) {
				p = in + source * 3U;
				u = ((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24);
				out[i * 2 + channel] = (int32_t)u;
			} else if (format == KERN_AUDIO_FORMAT_S24_LE) {
				memcpy(&s32, in + source * 4U, 4);
				out[i * 2 + channel] = (int32_t)((uint32_t)s32 << 8);
			} else {
				memcpy(&s32, in + source * 4U, 4);
				out[i * 2 + channel] = s32;
			}
		}
	}
}

/* Adds the playing part of the feedback sound to one period of the mix, and moves on. */
static void
feedback_mix(
	struct audiod_device *device,
	int64_t *mix,
	uint32_t frames)
{
	uint32_t index;

	/* Only while it plays. */
	if (device->feedback == NULL)
		return;

	/* The period that starts it (its device byte is noted once the period is placed, device.c). */
	if (device->feedback_step == 1U && device->feedback_next == 0U)
		device->feedback_step = 2U;

	/* Each frame of the period, while the sound lasts. */
	for (index = 0U; index < frames && device->feedback_next < device->feedback_length; index++) {
		mix[index * 2U] += device->feedback[device->feedback_next * 2U];
		mix[index * 2U + 1U] += device->feedback[device->feedback_next * 2U + 1U];
		device->feedback_next++;
	}
}

/* Applies the device volume audiod keeps itself (when the device has none) to one period of the mix. */
static void
soft_volume(
	const struct audiod_device *device,
	int64_t *mix,
	uint32_t frames)
{
	uint32_t gain[2];
	uint32_t index;

	/* Only when the device does not take the volume. */
	if (!device->soft)
		return;

	/* Each channel's factor; muted is silence. */
	gain[0] = soft_gain(device->soft_left);
	gain[1] = soft_gain(device->soft_right);
	if (device->soft_muted) {
		gain[0] = 0U;
		gain[1] = 0U;
	}

	/* Every sample of the period. */
	for (index = 0U; index < frames; index++) {
		mix[index * 2U] = (mix[index * 2U] * (int64_t)gain[0]) >> 16;
		mix[index * 2U + 1U] = (mix[index * 2U + 1U] * (int64_t)gain[1]) >> 16;
	}
}

/* Gives the factor (in 1/65536) of a volume in percent on audiod's curve, for an endpoint's soft volume. */
uint32_t
audiod_soft_factor(
	uint32_t percent)
{
	uint32_t factor;

	/* The device's curve. */
	factor = soft_gain(percent);

	/* Succeeded. */
	return factor;
}

/* Gives the factor (in 1/65536) of a volume in percent from the curve's table, full from 100 up. */
static uint32_t
soft_gain(
	uint32_t percent)
{
	/* Full at 100 and above. */
	if (percent >= 100U)
		return SOFT_UNITY;

	/* Succeeded: the curve's factor, 0 at 0. */
	return volume_factors[percent];
}

/* Gives cos(x) for a small x (under 1) by its series, to x^14. */
static double
series_cos(
	double x)
{
	double term;
	double sum;
	unsigned n;

	/* Each term from the one before: -x^2 / ((2n - 1) 2n). */
	term = 1.0;
	sum = 1.0;
	for (n = 1U; n <= 7U; n++) {
		term = -term * x * x / (double)((2U * n - 1U) * 2U * n);
		sum += term;
	}

	/* Succeeded: the sum. */
	return sum;
}

/* Gives sin(x) for a small x (under 1) by its series, to x^15. */
static double
series_sin(
	double x)
{
	double term;
	double sum;
	unsigned n;

	/* Each term from the one before: -x^2 / (2n (2n + 1)). */
	term = x;
	sum = x;
	for (n = 1U; n <= 7U; n++) {
		term = -term * x * x / (double)(2U * n * (2U * n + 1U));
		sum += term;
	}

	/* Succeeded: the sum. */
	return sum;
}
