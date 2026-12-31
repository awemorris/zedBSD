/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recording side of WebGPU: command encoders, the lists of commands they
 * record, the command buffers finish makes of them, and the queue's submit.
 *
 * A command encoder, a pass and a bundle encoder have the same life, which is
 * a recorder: it is open, locked while a pass of it is open, or ended.  A
 * command that breaks a rule invalidates the recorder, which keeps the first
 * sentence of what was wrong and reports it once, at finish.
 *
 * A list of commands (steps) holds every object its commands name, so that
 * they stay while the list does.  A command that names a view or a bind group
 * also puts the textures and buffers they are made of in the list, so that a
 * submit can tell whether each may still be used.
 *
 * Only the thread that runs the device timeline touches any of them.
 */

#ifndef KEILAND_BROWSER_WEBGPU_ENCODER_H
#define KEILAND_BROWSER_WEBGPU_ENCODER_H

#include "base/base.h"
#include "webgpu/buffer.h"
#include "webgpu/copy.h"
#include "webgpu/device.h"
#include "webgpu/layout-object.h"
#include "webgpu/object.h"

#include <stdint.h>

struct webgpu_compute_pipeline;
struct webgpu_group;
struct webgpu_pass_record;

/* Where an encoder, a pass or a bundle encoder is in its life. */
enum webgpu_recorder_state {
	WEBGPU_RECORDER_OPEN,
	WEBGPU_RECORDER_LOCKED,		/* a pass of it is open */
	WEBGPU_RECORDER_ENDED
};

/*
 * What an encoder, a pass and a bundle encoder have in common.  It is the first
 * member of each of them, and lives as long as the object.  A recorder that a
 * command has broken is invalid from then on (object.invalid).
 */
struct webgpu_recorder {
	struct webgpu_object object;
	enum webgpu_recorder_state state;
	uint32_t groups;		/* the debug groups that are open */
	char *mistake;			/* the first one, owned; NULL without one, or without memory for it */
};

/* What one step of a list of commands does. */
enum webgpu_step_kind {
	WEBGPU_STEP_COPY_BUFFER,
	WEBGPU_STEP_CLEAR_BUFFER,
	WEBGPU_STEP_COPY_BUFFER_TEXTURE,
	WEBGPU_STEP_COPY_TEXTURE_BUFFER,
	WEBGPU_STEP_COPY_TEXTURE,
	WEBGPU_STEP_RESOLVE_QUERIES,
	WEBGPU_STEP_DISPATCH,
	WEBGPU_STEP_BEGIN_RENDER,
	WEBGPU_STEP_END_RENDER,
	WEBGPU_STEP_SET_VIEWPORT,
	WEBGPU_STEP_SET_SCISSOR,
	WEBGPU_STEP_SET_BLEND_CONSTANT,
	WEBGPU_STEP_SET_STENCIL_REFERENCE,
	WEBGPU_STEP_BEGIN_OCCLUSION,
	WEBGPU_STEP_END_OCCLUSION,
	WEBGPU_STEP_SET_PIPELINE,
	WEBGPU_STEP_SET_GROUP,
	WEBGPU_STEP_SET_VERTEX,
	WEBGPU_STEP_SET_INDEX,
	WEBGPU_STEP_DRAW,
	WEBGPU_STEP_DRAW_INDEXED,
	WEBGPU_STEP_DRAW_INDIRECT,
	WEBGPU_STEP_DRAW_INDEXED_INDIRECT,
	WEBGPU_STEP_EXECUTE_BUNDLE
};

/*
 * One command of a list, as it was checked when recorded.  The objects it names
 * are held by the list, not by the step.
 */
struct webgpu_step {
	uint16_t kind;			/* enum webgpu_step_kind */
	uint16_t flags;			/* by kind */
	union {
		struct {
			struct webgpu_buffer *source, *target;
			uint64_t source_offset, target_offset, size;
		} copy;
		struct {
			struct webgpu_buffer *target;
			uint64_t offset, size;
		} clear;
		struct {
			struct webgpu_buffer_place buffer;
			struct webgpu_texture_place texture;
			struct webgpu_extent size;
		} texel;			/* between a buffer and a texture, either way */
		struct {
			struct webgpu_texture_place source, target;
			struct webgpu_extent size;
		} textures;
		struct {
			struct webgpu_query_set *query_set;
			struct webgpu_buffer *target;
			uint64_t offset;
			uint32_t first, count;
		} resolve;
		struct {
			struct webgpu_compute_pipeline *pipeline;
			struct webgpu_group *groups[WEBGPU_BIND_GROUPS_MOST];	/* NULL where the layout has none */
			uint32_t offsets[WEBGPU_BIND_GROUPS_MOST];		/* where each group's dynamic offsets begin in the words */
			uint32_t count[3];		/* of workgroups, when indirect is NULL */
			struct webgpu_buffer *indirect;
			uint64_t offset;		/* of the counts in indirect */
		} dispatch;
		struct {
			struct webgpu_pass_record *record;	/* of render-pass.h; the list frees it and its scope */
		} begin_render;
		struct {
			float x, y, width, height, min_depth, max_depth;
		} viewport;
		struct {
			uint32_t x, y, width, height;
		} scissor;
		struct {
			double color[4];
		} blend;
		uint32_t reference;		/* of the stencil */
		uint32_t query;			/* the occlusion query that begins or ends */
		struct webgpu_render_pipeline *pipeline;	/* of SET_PIPELINE */
		struct {
			struct webgpu_group *group;	/* NULL clears the slot */
			uint32_t index;
			uint32_t offsets, count;	/* the dynamic offsets in the words */
		} group;
		struct {
			struct webgpu_buffer *buffer;	/* NULL clears a vertex slot */
			uint64_t offset, size;		/* the part that is read */
			uint32_t slot;			/* of SET_VERTEX */
			uint8_t wide;			/* of SET_INDEX: the indices are 32 bits */
		} part;
		struct {
			uint32_t count, instances;	/* vertices or indices, and instances */
			uint32_t first, first_instance;
			int32_t base_vertex;		/* of DRAW_INDEXED */
		} draw;
		struct {
			struct webgpu_buffer *buffer;
			uint64_t offset;		/* of the values the GPU reads */
		} indirect;
		struct webgpu_bundle *bundle;	/* of draw.h; its list sets all it draws with */
	} u;
};

/*
 * A list of commands and what it holds.  The encoder records into one, and
 * finish gives it to the command buffer with its holds; it lives until
 * webgpu_steps_release.
 */
struct webgpu_steps {
	uint64_t id;			/* the number of the object whose list it is, never 0 */
	struct wb_vector steps;		/* struct webgpu_step */
	struct wb_vector used;		/* struct webgpu_object *: each held once for each time it was added */
	struct wb_vector words;		/* uint32_t: the dynamic offsets */
};

/* A command encoder; it lives as long as the page's handle. */
struct webgpu_encoder {
	struct webgpu_recorder recorder;
	struct webgpu_steps steps;
};

/*
 * A command buffer: the list finish took from its encoder.  A submit uses it up,
 * which makes it invalid.
 */
struct webgpu_commands {
	struct webgpu_object object;
	struct webgpu_steps steps;
	uint64_t listed;		/* the number of the last submit that listed it */
};

/* The life of a recorder, and the debug groups (encoder.c). */
int webgpu_recorder_open(struct webgpu_recorder *recorder);
void webgpu_recorder_fail(struct webgpu_recorder *recorder, const char *format, ...) PORTABLE_PRINTF(2, 3);
void webgpu_recorder_push_group(struct webgpu_recorder *recorder);
void webgpu_recorder_pop_group(struct webgpu_recorder *recorder);
void webgpu_recorder_marker(struct webgpu_recorder *recorder);

/* A list of commands (encoder.c). */
void webgpu_steps_init(struct webgpu_steps *steps, uint64_t id);
void webgpu_pass_record_free(struct webgpu_pass_record *record);
void webgpu_steps_release(struct webgpu_steps *steps);
int webgpu_steps_use(struct webgpu_steps *steps, struct webgpu_object *object);
int webgpu_steps_add(struct webgpu_steps *steps, const struct webgpu_step *step);

/* Command encoders and command buffers (encoder.c). */
void webgpu_encoder_create(struct webgpu_device *device, struct webgpu_encoder *encoder, const char *label);
void webgpu_encoder_finish(struct webgpu_encoder *encoder, struct webgpu_commands *commands, const char *label);
void webgpu_encoder_free(struct webgpu_object *object);
void webgpu_commands_free(struct webgpu_object *object);

/* The copies between buffers (copy-buffer.c). */
void webgpu_encoder_copy_buffer(struct webgpu_encoder *encoder, struct webgpu_buffer *source, uint64_t source_offset, struct webgpu_buffer *target, uint64_t target_offset, uint64_t size, int has_size);
void webgpu_encoder_clear_buffer(struct webgpu_encoder *encoder, struct webgpu_buffer *target, uint64_t offset, uint64_t size, int has_size);

/* The queue's submit (submit.c). */
void webgpu_queue_submit(struct webgpu_device *device, struct webgpu_commands *const *commands, uint32_t count);

#endif
