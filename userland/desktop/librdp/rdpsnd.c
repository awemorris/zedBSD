/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sound output of MS-RDPEA, carried on the dynamic channel
 * AUDIO_PLAYBACK_DVC: the server's formats, one of which is taken, the blocks
 * of PCM it plays, and the confirmations of the blocks.
 *
 * Only 16 bit PCM of one or two channels is taken, and the server is offered
 * one format alone, so that the format of the sound cannot change under the
 * caller.  A message that is short or does not add up is dropped; it is never
 * a reason to end the connection.
 */

#include "rdpsnd.h"

#include <string.h>

/* Message types of the RDPSND PDU header. */
#define SND_MSG_CLOSE			0x01U
#define SND_MSG_WAVE_INFO		0x02U
#define SND_MSG_WAVE_CONFIRM		0x05U
#define SND_MSG_TRAINING		0x06U
#define SND_MSG_FORMATS			0x07U
#define SND_MSG_QUALITY_MODE		0x0CU
#define SND_MSG_WAVE2			0x0DU

/* The header of every message but a Wave: type, pad, size of the body. */
#define SND_HEADER_SIZE			4U

/* The fixed part of the formats message, and of one format in it. */
#define SND_FORMATS_FIXED		20U
#define SND_FORMAT_FIXED		18U
#define SND_FORMAT_COPIED		16U

/* A WaveInfo's body, the pad before a Wave's data, and a Wave2's fixed part. */
#define SND_WAVE_INFO_BODY		12U
#define SND_WAVE_PAD			4U
#define SND_WAVE2_FIXED			12U

/* The least bytes of a wave's body that name its block: stamp, format, block. */
#define SND_BLOCK_NAMED			5U

/* The client's capabilities: it plays sound, and the version that brings Wave2. */
#define SND_CAPS_ALIVE			0x00000001U
#define SND_CLIENT_VERSION		8U

/* The version from which a Quality Mode is sent, and the mode asked for. */
#define SND_QUALITY_VERSION		6U
#define SND_QUALITY_DYNAMIC		0U

/* The formats taken: the tag of PCM, the depth, and the bounds of the rate. */
#define SND_FORMAT_PCM			1U
#define SND_PCM_BITS			16U
#define SND_PCM_BYTES			2U
#define SND_RATE_MIN			8000U
#define SND_RATE_MAX			192000U

/* The two rates preferred over all others. */
#define SND_RATE_FIRST			48000U
#define SND_RATE_SECOND			44100U

/* How much a format is wanted; 0 means it cannot be played. */
#define SND_RANK_NONE			0U
#define SND_RANK_MONO			1U
#define SND_RANK_STEREO			2U
#define SND_RANK_STEREO_SECOND		3U
#define SND_RANK_STEREO_FIRST		4U

static int take_formats(struct rdp_snd *snd, const uint8_t *body, size_t len);
static const uint8_t *choose_format(const uint8_t *list, size_t len, uint32_t count);
static unsigned rank_format(const uint8_t *entry);
static int send_formats(struct rdp_snd *snd, const uint8_t *chosen);
static int send_quality_mode(struct rdp_snd *snd);
static int take_training(struct rdp_snd *snd, const uint8_t *body, size_t len);
static int take_wave_info(struct rdp_snd *snd, const uint8_t *body, size_t len, size_t size);
static int take_wave(struct rdp_snd *snd, const uint8_t *msg, size_t len);
static int take_wave2(struct rdp_snd *snd, const uint8_t *body, size_t len, size_t size);
static int deliver(struct rdp_snd *snd, const uint8_t *pcm, size_t len, uint16_t stamp, uint8_t block);
static void end_sound(struct rdp_snd *snd);
static uint32_t get_u16(const uint8_t *data);
static uint32_t get_u32(const uint8_t *data);
static void put_u16(uint8_t *out, uint32_t value);

/*
 * Sets up one channel's sound with the operations of its owner.
 */
void
rdp_snd_init(
	struct rdp_snd *snd,
	const struct rdp_snd_ops *ops,
	void *ctx)
{
	/* Starts with no formats answered and no block on the way. */
	memset(snd, 0, sizeof(*snd));
	snd->ops = ops;
	snd->ctx = ctx;
	rdp_buf_init(&snd->wave);
}

/*
 * Takes one whole message of the channel.
 *
 * A message that does not add up is dropped, and a wave among them is
 * confirmed at once when its block can be read.  Only a failure to send is
 * returned.
 */
int
rdp_snd_feed(
	struct rdp_snd *snd,
	const uint8_t *msg,
	size_t len)
{
	const uint8_t *body;
	size_t body_len;
	size_t size;
	int whole;
	int error;

	/* The message after a WaveInfo is its Wave, which has no header to read. */
	if (snd->wave_next != 0) {
		error = take_wave(snd, msg, len);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the block is taken or confirmed. */
		return RDP_OK;
	}

	/* A message without a whole header says nothing. */
	if (len < SND_HEADER_SIZE)
		return RDP_OK;

	/* Reads the header's size of the body, and finds what follows the header. */
	size = get_u16(msg + 2U);
	body = msg + SND_HEADER_SIZE;
	body_len = len - SND_HEADER_SIZE;

	/* Every kind but the two waves is dropped when its body is cut short. */
	whole = 0;
	if (size <= body_len)
		whole = 1;

	/* Takes the message by its type; the waves judge their own length. */
	error = RDP_OK;
	switch (msg[0]) {
	case SND_MSG_WAVE_INFO:
		/* Keeps the start of a block; its Wave follows. */
		error = take_wave_info(snd, body, body_len, size);
		break;
	case SND_MSG_WAVE2:
		/* Takes a whole block. */
		error = take_wave2(snd, body, body_len, size);
		break;
	case SND_MSG_CLOSE:
		/* The server stops: a block half gathered is not played. */
		if (whole != 0) {
			snd->wave_next = 0;
			end_sound(snd);
		}

		break;
	case SND_MSG_TRAINING:
		/* Confirms a training. */
		if (whole != 0)
			error = take_training(snd, body, size);

		break;
	case SND_MSG_FORMATS:
		/* Answers the server's formats. */
		if (whole != 0)
			error = take_formats(snd, body, size);

		break;
	default:
		/* Another type is not of this side's use. */
		break;
	}

	/* Propagates a failure to send. */
	if (error != RDP_OK)
		return error;

	/* Succeeded: the message is taken. */
	return RDP_OK;
}

/*
 * Sends the Wave Confirm of a block, with the stamp the caller gives.
 */
int
rdp_snd_confirm(
	struct rdp_snd *snd,
	uint16_t stamp,
	uint8_t block)
{
	uint8_t msg[SND_HEADER_SIZE + 4U];
	int error;

	/* Writes the header, the stamp, the block and a zero pad. */
	msg[0] = SND_MSG_WAVE_CONFIRM;
	msg[1] = 0U;
	put_u16(msg + 2U, 4U);
	put_u16(msg + 4U, stamp);
	msg[6] = block;
	msg[7] = 0U;

	/* Sends it on the channel. */
	error = snd->ops->send(snd->ctx, msg, sizeof(msg));
	if (error != RDP_OK)
		return error;

	/* Succeeded: the server knows the block was played. */
	return RDP_OK;
}

/*
 * Ends the channel: tells close when sound had started, and frees the block
 * being gathered.  Formats are needed again before anything is played.
 */
void
rdp_snd_close(
	struct rdp_snd *snd)
{
	/* Forgets the channel's formats and frees the gathered block. */
	snd->answered = 0;
	snd->wave_next = 0;
	rdp_buf_free(&snd->wave);

	/* Tells the owner the sound is over. */
	end_sound(snd);
}

/*
 * Takes the Server Audio Formats and Version: answers with the one format
 * taken, or with none, then asks for the quality and reports the format.
 */
static int
take_formats(
	struct rdp_snd *snd,
	const uint8_t *body,
	size_t len)
{
	const uint8_t *chosen;
	uint32_t count;
	uint32_t version;
	uint32_t rate;
	uint32_t channels;
	int error;

	/* A message without its fixed part cannot be answered. */
	if (len < SND_FORMATS_FIXED)
		return RDP_OK;

	/* Reads the number of formats and the server's version. */
	count = get_u16(body + 14U);
	version = get_u16(body + 17U);

	/* Picks the format to play among those the message holds. */
	chosen = choose_format(body + SND_FORMATS_FIXED, len - SND_FORMATS_FIXED, count);

	/* A second list starts over: the sound that was on ends first. */
	snd->wave_next = 0;
	end_sound(snd);

	/* Answers with the format taken, or with none. */
	error = send_formats(snd, chosen);
	if (error != RDP_OK)
		return error;

	/* A server that knows the Quality Mode is sent one right after. */
	if (version >= SND_QUALITY_VERSION) {
		error = send_quality_mode(snd);
		if (error != RDP_OK)
			return error;
	}

	/* From now on the server's trainings and blocks are answered. */
	snd->answered = 1;
	if (chosen == NULL)
		return RDP_OK;

	/* Records the format before the caller hears of it. */
	rate = get_u32(chosen + 4U);
	channels = get_u16(chosen + 2U);
	snd->channels = channels;
	snd->started = 1;
	snd->ops->format(snd->ctx, rate, channels);

	/* Succeeded: the sound has started. */
	return RDP_OK;
}

/*
 * Picks the best playable format of a list: 48 kHz stereo, 44.1 kHz stereo,
 * the fastest stereo, then the fastest mono.  A format that does not fit the
 * message ends the list.  Returns NULL when none can be played.
 */
static const uint8_t *
choose_format(
	const uint8_t *list,
	size_t len,
	uint32_t count)
{
	const uint8_t *chosen;
	const uint8_t *entry;
	size_t at;
	size_t rest;
	size_t extra;
	uint32_t index;
	uint32_t rate;
	uint32_t best_rate;
	unsigned rank;
	unsigned best_rank;

	/* Walks the list, keeping the best format seen. */
	chosen = NULL;
	best_rank = SND_RANK_NONE;
	best_rate = 0U;
	at = 0U;
	for (index = 0U; index < count; index++) {
		/* Stops at an entry the message does not hold whole. */
		rest = len - at;
		if (rest < SND_FORMAT_FIXED)
			break;

		/* Reads the entry's extra size, which must fit what is left. */
		entry = list + at;
		extra = get_u16(entry + SND_FORMAT_COPIED);
		if (extra > rest - SND_FORMAT_FIXED)
			break;

		/* Moves past the entry. */
		at += SND_FORMAT_FIXED + extra;

		/* Skips a format that cannot be played, or that is no better. */
		rank = rank_format(entry);
		rate = get_u32(entry + 4U);
		if (rank == SND_RANK_NONE || rank < best_rank)
			continue;

		/* Among equal ranks the faster rate wins. */
		if (rank == best_rank && rate <= best_rate)
			continue;

		/* Keeps it as the best so far. */
		chosen = entry;
		best_rank = rank;
		best_rate = rate;
	}

	/* Succeeded: the format to play, or none. */
	return chosen;
}

/* Returns how much a format is wanted, 0 when it cannot be played. */
static unsigned
rank_format(
	const uint8_t *entry)
{
	uint32_t tag;
	uint32_t channels;
	uint32_t rate;
	uint32_t align;
	uint32_t bits;

	/* Reads the fields that decide. */
	tag = get_u16(entry);
	channels = get_u16(entry + 2U);
	rate = get_u32(entry + 4U);
	align = get_u16(entry + 12U);
	bits = get_u16(entry + 14U);

	/* Only 16 bit PCM of one or two channels, whose frames add up, is played. */
	if (tag != SND_FORMAT_PCM || bits != SND_PCM_BITS)
		return SND_RANK_NONE;

	/* Refuses more than two channels. */
	if (channels != 1U && channels != 2U)
		return SND_RANK_NONE;

	/* Refuses a rate outside the bounds. */
	if (rate < SND_RATE_MIN || rate > SND_RATE_MAX)
		return SND_RANK_NONE;

	/* Refuses a frame size that does not add up. */
	if (align != channels * SND_PCM_BYTES)
		return SND_RANK_NONE;

	/* Ranks stereo above mono, and the two common rates above the rest. */
	if (channels == 1U)
		return SND_RANK_MONO;

	/* Prefers 48 kHz. */
	if (rate == SND_RATE_FIRST)
		return SND_RANK_STEREO_FIRST;

	/* Then 44.1 kHz. */
	if (rate == SND_RATE_SECOND)
		return SND_RANK_STEREO_SECOND;

	/* Succeeded: stereo at another rate. */
	return SND_RANK_STEREO;
}

/*
 * Sends the Client Audio Formats and Version: the chosen format as the server
 * gave it, without its extra data, or no format at all.
 */
static int
send_formats(
	struct rdp_snd *snd,
	const uint8_t *chosen)
{
	uint8_t msg[SND_HEADER_SIZE + SND_FORMATS_FIXED + SND_FORMAT_FIXED];
	size_t len;
	int error;

	/* Starts with every unused field zero: volume, pitch, port, block and pad. */
	memset(msg, 0, sizeof(msg));
	msg[0] = SND_MSG_FORMATS;
	msg[4] = SND_CAPS_ALIVE;
	put_u16(msg + 21U, SND_CLIENT_VERSION);
	len = SND_HEADER_SIZE + SND_FORMATS_FIXED;

	/* Names the one format taken, with no extra data. */
	if (chosen != NULL) {
		put_u16(msg + 18U, 1U);
		memcpy(msg + len, chosen, SND_FORMAT_COPIED);
		len += SND_FORMAT_FIXED;
	}

	/* Sends it with the size of its body. */
	put_u16(msg + 2U, (uint32_t)(len - SND_HEADER_SIZE));
	error = snd->ops->send(snd->ctx, msg, len);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the answer is out. */
	return RDP_OK;
}

/* Sends the Quality Mode, which lets the server adjust the quality. */
static int
send_quality_mode(
	struct rdp_snd *snd)
{
	uint8_t msg[SND_HEADER_SIZE + 4U];
	int error;

	/* Writes the header, the mode and the reserved field. */
	memset(msg, 0, sizeof(msg));
	msg[0] = SND_MSG_QUALITY_MODE;
	put_u16(msg + 2U, 4U);
	put_u16(msg + 4U, SND_QUALITY_DYNAMIC);

	/* Sends it on the channel. */
	error = snd->ops->send(snd->ctx, msg, sizeof(msg));
	if (error != RDP_OK)
		return error;

	/* Succeeded: the mode is out. */
	return RDP_OK;
}

/* Answers a Training with its stamp and pack size. */
static int
take_training(
	struct rdp_snd *snd,
	const uint8_t *body,
	size_t len)
{
	uint8_t msg[SND_HEADER_SIZE + 4U];
	int error;

	/* A training before the formats, or a short one, is ignored. */
	if (snd->answered == 0 || len < 4U)
		return RDP_OK;

	/* Writes the header and returns the two fields as they came. */
	msg[0] = SND_MSG_TRAINING;
	msg[1] = 0U;
	put_u16(msg + 2U, 4U);
	memcpy(msg + SND_HEADER_SIZE, body, 4U);

	/* Sends it on the channel. */
	error = snd->ops->send(snd->ctx, msg, sizeof(msg));
	if (error != RDP_OK)
		return error;

	/* Succeeded: the training is confirmed. */
	return RDP_OK;
}

/*
 * Takes a WaveInfo: its first four bytes of data are kept for the Wave that
 * follows it.  size is the header's BodySize, which counts both.
 */
static int
take_wave_info(
	struct rdp_snd *snd,
	const uint8_t *body,
	size_t len,
	size_t size)
{
	uint16_t stamp;
	uint8_t block;
	int error;

	/* A wave before the formats is ignored, and so is one without a block. */
	if (snd->answered == 0 || len < SND_BLOCK_NAMED)
		return RDP_OK;

	/* Reads the block's stamp and number. */
	stamp = (uint16_t)get_u16(body);
	block = body[4];

	/* A WaveInfo of the wrong size announces no Wave: the block is given up. */
	if (len != SND_WAVE_INFO_BODY || size < SND_WAVE_INFO_BODY) {
		error = rdp_snd_confirm(snd, stamp, block);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the block is confirmed. */
		return RDP_OK;
	}

	/* Keeps what the Wave needs to complete the block. */
	snd->wave_next = 1;
	snd->wave_format = (uint16_t)get_u16(body + 2U);
	snd->wave_stamp = stamp;
	snd->wave_block = block;
	memcpy(snd->wave_head, body + 8U, sizeof(snd->wave_head));
	snd->wave_rest = size - SND_WAVE_INFO_BODY;

	/* Succeeded: the Wave is awaited. */
	return RDP_OK;
}

/* Takes the Wave of a WaveInfo: a pad, then the rest of the block's data. */
static int
take_wave(
	struct rdp_snd *snd,
	const uint8_t *msg,
	size_t len)
{
	int error;
	int gathered;

	/* The message after a Wave is read by its header again. */
	snd->wave_next = 0;

	/* A Wave of the wrong size or format is given up. */
	gathered = 0;
	if (len == SND_WAVE_PAD + snd->wave_rest && snd->wave_format == 0U)
		gathered = 1;

	/* Puts the four bytes of the WaveInfo before those of the Wave. */
	if (gathered != 0) {
		rdp_buf_clear(&snd->wave);
		error = rdp_buf_append(&snd->wave, snd->wave_head, sizeof(snd->wave_head));
		if (error == RDP_OK)
			error = rdp_buf_append(&snd->wave, msg + SND_WAVE_PAD, snd->wave_rest);

		/* Gives the block up when it could not be gathered. */
		if (error != RDP_OK)
			gathered = 0;
	}

	/* A block that could not be gathered is confirmed at once. */
	if (gathered == 0) {
		error = rdp_snd_confirm(snd, snd->wave_stamp, snd->wave_block);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the block is confirmed. */
		return RDP_OK;
	}

	/* Plays the gathered block. */
	error = deliver(snd, snd->wave.data, snd->wave.len, snd->wave_stamp, snd->wave_block);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the block is taken. */
	return RDP_OK;
}

/* Takes a Wave2: the whole block in one message. */
static int
take_wave2(
	struct rdp_snd *snd,
	const uint8_t *body,
	size_t len,
	size_t size)
{
	uint16_t stamp;
	uint8_t block;
	uint32_t format;
	int error;

	/* A wave before the formats is ignored, and so is one without a block. */
	if (snd->answered == 0 || len < SND_BLOCK_NAMED)
		return RDP_OK;

	/* Reads the block's stamp, format and number. */
	stamp = (uint16_t)get_u16(body);
	format = get_u16(body + 2U);
	block = body[4];

	/* A Wave2 whose size or format is wrong is confirmed and not played. */
	if (size < SND_WAVE2_FIXED || size > len || format != 0U) {
		error = rdp_snd_confirm(snd, stamp, block);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the block is confirmed. */
		return RDP_OK;
	}

	/* Plays the data after the fixed part. */
	error = deliver(snd, body + SND_WAVE2_FIXED, size - SND_WAVE2_FIXED, stamp, block);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the block is taken. */
	return RDP_OK;
}

/*
 * Hands the caller the whole frames of a block.  A block with none, or one
 * that came while no sound is on, is confirmed at once.
 */
static int
deliver(
	struct rdp_snd *snd,
	const uint8_t *pcm,
	size_t len,
	uint16_t stamp,
	uint8_t block)
{
	size_t whole;
	int error;

	/* Cuts the block to whole frames of the format taken. */
	whole = 0U;
	if (snd->started != 0)
		whole = len - len % (snd->channels * SND_PCM_BYTES);

	/* The server waits for a confirmation even of a block not played. */
	if (whole == 0U) {
		error = rdp_snd_confirm(snd, stamp, block);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the block is confirmed. */
		return RDP_OK;
	}

	/* The caller may confirm from inside, so nothing is left to do after. */
	snd->ops->data(snd->ctx, pcm, whole, stamp, block);

	/* Succeeded: the block is the caller's. */
	return RDP_OK;
}

/* Tells the owner the sound is over, once, when it had started. */
static void
end_sound(
	struct rdp_snd *snd)
{
	/* Nothing was told when no sound is on. */
	if (snd->started == 0)
		return;

	/* Tells it once. */
	snd->started = 0;
	snd->ops->close(snd->ctx);
}

/* Reads a little-endian 16 bit number. */
static uint32_t
get_u16(
	const uint8_t *data)
{
	uint32_t value;

	/* Joins the bytes, the low one first. */
	value = (uint32_t)data[0];
	value |= (uint32_t)data[1] << 8;

	/* Succeeded: the number. */
	return value;
}

/* Reads a little-endian 32 bit number. */
static uint32_t
get_u32(
	const uint8_t *data)
{
	uint32_t value;

	/* Joins the bytes, the low one first. */
	value = (uint32_t)data[0];
	value |= (uint32_t)data[1] << 8;
	value |= (uint32_t)data[2] << 16;
	value |= (uint32_t)data[3] << 24;

	/* Succeeded: the number. */
	return value;
}

/* Writes a little-endian 16 bit number. */
static void
put_u16(
	uint8_t *out,
	uint32_t value)
{
	/* Writes the low byte first. */
	out[0] = (uint8_t)(value & 0xFFU);
	out[1] = (uint8_t)((value >> 8) & 0xFFU);
}
