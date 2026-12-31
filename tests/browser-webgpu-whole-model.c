/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CPU model of a random page of WebGPU.  It is written from the rules of
 * WebGPU alone: a new buffer or texture holds zeros, the queue's writes happen
 * when they are called, the commands of an encoder happen in order when it is
 * submitted, and a dispatch of one of the four shaders of the test does to the
 * model what the shader's text says.  An encoder with a mistake, or whose
 * submit is refused, changes nothing.
 */

#include "browser-webgpu-whole-test.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void model_apply(struct whole_model *model, const struct whole_op *op);
static uint32_t *model_texel(struct whole_model *model, const struct whole_spot *spot, uint32_t x, uint32_t y);
static uint32_t model_least(uint32_t first, uint32_t second);

/*
 * A number below limit from a generator that is the same on every machine
 * (xorshift64*); the state is never zero.
 */
uint32_t
whole_random(
	uint64_t *state,
	uint32_t limit)
{
	uint64_t value;

	value = *state;
	value ^= value >> 12;
	value ^= value << 25;
	value ^= value >> 27;
	*state = value;
	value *= 0x2545F4914F6CDD1DULL;

	return (uint32_t)((value >> 32) % limit);
}

/*
 * A new buffer in a slot, of zeros.
 */
void
whole_model_buffer(
	struct whole_model *model,
	unsigned slot,
	uint32_t words)
{
	struct whole_buffer *buffer;

	assert(words <= WHOLE_WORDS);
	buffer = &model->buffers[slot];
	memset(buffer, 0, sizeof(*buffer));
	buffer->alive = 1;
	buffer->words = words;
}

/*
 * A new texture in a slot, of zeros.
 */
void
whole_model_texture(
	struct whole_model *model,
	unsigned slot,
	uint32_t width,
	uint32_t height,
	uint32_t levels,
	uint32_t layers)
{
	struct whole_texture *texture;

	texture = &model->textures[slot];
	memset(texture, 0, sizeof(*texture));
	texture->alive = 1;
	texture->width = width;
	texture->height = height;
	texture->levels = levels;
	texture->layers = layers;
}

/*
 * The queue's writeBuffer: it happens at once, before the commands of an
 * encoder not yet submitted.
 */
void
whole_model_write(
	struct whole_model *model,
	unsigned slot,
	uint32_t offset,
	const uint32_t *words,
	uint32_t count)
{
	assert(offset + count <= model->buffers[slot].words);
	memcpy(&model->buffers[slot].data[offset], words, (size_t)count * sizeof(*words));
}

/*
 * The queue's writeTexture of one layer's rectangle, its rows row_words apart.
 */
void
whole_model_write_texture(
	struct whole_model *model,
	const struct whole_spot *spot,
	uint32_t width,
	uint32_t height,
	const uint32_t *words,
	uint32_t row_words)
{
	uint32_t x;
	uint32_t y;

	/* Texel by texel. */
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++)
			*model_texel(model, spot, x, y) = words[y * row_words + x];
	}
}

/*
 * The side of a level, at least 1.
 */
uint32_t
whole_level_side(
	uint32_t side,
	uint32_t level)
{
	uint32_t shrunk;

	shrunk = side >> level;
	if (shrunk == 0U)
		return 1U;

	return shrunk;
}

/*
 * Records a command on the open encoder; an encoder with a mistake records
 * nothing more.
 */
void
whole_model_record(
	struct whole_model *model,
	const struct whole_op *op)
{
	if (model->poisoned != 0)
		return;
	if (model->op_count == WHOLE_OPS)
		abort();
	model->ops[model->op_count] = *op;
	model->op_count++;
}

/*
 * Finishes the encoder and submits its commands: a poisoned one raises the
 * error of finish and of the submit of an invalid command buffer, a refused
 * submit one error, and otherwise the commands happen in order.
 */
void
whole_model_submit(
	struct whole_model *model)
{
	unsigned index;

	if (model->poisoned != 0) {
		model->errors += 2U;
		whole_model_drop(model);
		return;
	}

	if (model->refused != 0) {
		model->errors += 1U;
		whole_model_drop(model);
		return;
	}

	for (index = 0U; index < model->op_count; index++)
		model_apply(model, &model->ops[index]);
	whole_model_drop(model);
}

/*
 * Forgets the commands of the encoder.
 */
void
whole_model_drop(
	struct whole_model *model)
{
	model->op_count = 0U;
	model->poisoned = 0;
	model->refused = 0;
}

/* Does one command to the resources. */
static void
model_apply(
	struct whole_model *model,
	const struct whole_op *op)
{
	struct whole_buffer *source;
	struct whole_buffer *target;
	struct whole_texture *texture;
	uint32_t width;
	uint32_t height;
	uint32_t count;
	uint32_t index;
	uint32_t x;
	uint32_t y;
	uint32_t held[WHOLE_SIDE * WHOLE_SIDE];

	source = &model->buffers[op->source % WHOLE_BUFFERS];
	target = &model->buffers[op->target % WHOLE_BUFFERS];
	switch (op->kind) {
	case WHOLE_COPY_BUFFER:
		memmove(&target->data[op->target_offset], &source->data[op->source_offset], (size_t)op->words * sizeof(uint32_t));
		break;
	case WHOLE_CLEAR:
		memset(&target->data[op->target_offset], 0, (size_t)op->words * sizeof(uint32_t));
		break;
	case WHOLE_BUFFER_TEXTURE:
		for (y = 0U; y < op->height; y++) {
			for (x = 0U; x < op->width; x++)
				*model_texel(model, &op->to, x, y) = source->data[op->source_offset + y * op->row_words + x];
		}
		break;
	case WHOLE_TEXTURE_BUFFER:
		for (y = 0U; y < op->height; y++) {
			for (x = 0U; x < op->width; x++)
				target->data[op->target_offset + y * op->row_words + x] = *model_texel(model, &op->from, x, y);
		}
		break;
	case WHOLE_TEXTURE_TEXTURE:
		/* The source is read whole first, as the two never overlap. */
		for (y = 0U; y < op->height; y++) {
			for (x = 0U; x < op->width; x++)
				held[y * op->width + x] = *model_texel(model, &op->from, x, y);
		}
		for (y = 0U; y < op->height; y++) {
			for (x = 0U; x < op->width; x++)
				*model_texel(model, &op->to, x, y) = held[y * op->width + x];
		}
		break;
	case WHOLE_ADD:
		count = model_least(target->words, WHOLE_GROUP * op->groups_x);
		for (index = 0U; index < count; index++)
			target->data[index] += WHOLE_ADDED;
		break;
	case WHOLE_COPY:
		count = model_least(source->words, target->words);
		count = model_least(count, WHOLE_GROUP * op->groups_x);
		for (index = 0U; index < count; index++)
			target->data[index] = source->data[index];
		break;
	case WHOLE_STORE:
		texture = &model->textures[op->to.texture];
		width = whole_level_side(texture->width, op->to.level);
		height = whole_level_side(texture->height, op->to.level);
		for (y = 0U; y < model_least(height, WHOLE_GROUP_SIDE * op->groups_y); y++) {
			for (x = 0U; x < model_least(width, WHOLE_GROUP_SIDE * op->groups_x); x++)
				*model_texel(model, &op->to, x, y) = source->data[(y * width + x) % source->words];
		}
		break;
	case WHOLE_LOAD:
		texture = &model->textures[op->from.texture];
		width = whole_level_side(texture->width, op->from.level);
		height = whole_level_side(texture->height, op->from.level);
		count = model_least(width * height, target->words);
		count = model_least(count, WHOLE_GROUP * op->groups_x);
		for (index = 0U; index < count; index++)
			target->data[index] = *model_texel(model, &op->from, index % width, index / width);
		break;
	default:
		abort();
	}
}

/* The texel x, y away from a spot. */
static uint32_t *
model_texel(
	struct whole_model *model,
	const struct whole_spot *spot,
	uint32_t x,
	uint32_t y)
{
	struct whole_texture *texture;

	texture = &model->textures[spot->texture];
	assert(spot->x + x < WHOLE_SIDE);
	assert(spot->y + y < WHOLE_SIDE);

	return &texture->texels[spot->level][spot->layer][(spot->y + y) * WHOLE_SIDE + spot->x + x];
}

/* The smaller of two numbers. */
static uint32_t
model_least(
	uint32_t first,
	uint32_t second)
{
	if (second < first)
		return second;

	return first;
}
