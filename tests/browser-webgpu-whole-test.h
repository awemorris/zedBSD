/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CPU model the long random pages of WebGPU are compared against
 * (browser-webgpu-whole-model.c): the buffers and textures a page has, what
 * the commands of an encoder do to them when they are submitted, and how many
 * errors the page is to hear of.
 */

#ifndef BROWSER_WEBGPU_WHOLE_TEST_H
#define BROWSER_WEBGPU_WHOLE_TEST_H

#include <stdint.h>

/* The resources of a random page and their largest shapes. */
#define WHOLE_BUFFERS		6U
#define WHOLE_TEXTURES		4U
#define WHOLE_WORDS		1024U
#define WHOLE_SIDE		16U
#define WHOLE_LEVELS		3U
#define WHOLE_LAYERS		2U

/* The most commands of one encoder. */
#define WHOLE_OPS		256U

/* The number the add shader adds, and the invocations of a workgroup of the buffer shaders and of the store shader's side. */
#define WHOLE_ADDED		7U
#define WHOLE_GROUP		8U
#define WHOLE_GROUP_SIDE	4U

/* A buffer of the model: its words, when it has not been destroyed. */
struct whole_buffer {
	int alive;
	uint32_t words;
	uint32_t data[WHOLE_WORDS];
};

/* A two-dimensional r32uint texture of the model: each level and layer row after row, WHOLE_SIDE texels a row. */
struct whole_texture {
	int alive;
	uint32_t width, height, levels, layers;
	uint32_t texels[WHOLE_LEVELS][WHOLE_LAYERS][WHOLE_SIDE * WHOLE_SIDE];
};

/* A place in a texture of the model. */
struct whole_spot {
	unsigned texture;
	uint32_t level, layer, x, y;
};

/* What a command of an encoder does. */
enum whole_kind {
	WHOLE_COPY_BUFFER,
	WHOLE_CLEAR,
	WHOLE_BUFFER_TEXTURE,
	WHOLE_TEXTURE_BUFFER,
	WHOLE_TEXTURE_TEXTURE,
	WHOLE_ADD,
	WHOLE_COPY,
	WHOLE_STORE,
	WHOLE_LOAD
};

/*
 * A command of an encoder: offsets and sizes of buffers are in words; a copy
 * between a buffer and a texture has its rows row_words apart; a dispatch has
 * its workgroup counts.
 */
struct whole_op {
	enum whole_kind kind;
	unsigned source, target;
	uint32_t source_offset, target_offset, words;
	struct whole_spot from, to;
	uint32_t width, height, row_words;
	uint32_t groups_x, groups_y;
};

/*
 * The model of a page: its resources, the commands of the open encoder, the
 * mistakes recorded on it (poisoned: it cannot finish; refused: its submit is
 * refused) and the errors the page is to hear of.
 */
struct whole_model {
	struct whole_buffer buffers[WHOLE_BUFFERS];
	struct whole_texture textures[WHOLE_TEXTURES];
	struct whole_op ops[WHOLE_OPS];
	unsigned op_count;
	int poisoned;
	int refused;
	unsigned long errors;
};

/* Making and writing (browser-webgpu-whole-model.c). */
uint32_t whole_random(uint64_t *state, uint32_t limit);
void whole_model_buffer(struct whole_model *model, unsigned slot, uint32_t words);
void whole_model_texture(struct whole_model *model, unsigned slot, uint32_t width, uint32_t height, uint32_t levels, uint32_t layers);
void whole_model_write(struct whole_model *model, unsigned slot, uint32_t offset, const uint32_t *words, uint32_t count);
void whole_model_write_texture(struct whole_model *model, const struct whole_spot *spot, uint32_t width, uint32_t height, const uint32_t *words, uint32_t row_words);
uint32_t whole_level_side(uint32_t side, uint32_t level);

/* The encoder: recording a command, and submitting or dropping them. */
void whole_model_record(struct whole_model *model, const struct whole_op *op);
void whole_model_submit(struct whole_model *model);
void whole_model_drop(struct whole_model *model);

#endif
