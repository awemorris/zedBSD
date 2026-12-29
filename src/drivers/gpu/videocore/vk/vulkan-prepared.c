/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* CPU draw snapshots retain exact inputs and freeze ordinary recorded sets before any queue can own native DMA. */
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

#include "drivers/gpu/videocore/vk/vulkan-prepared.h"

/* Finite CPU snapshots are bounded independently of the primary's one-MiB recording storage and future GPU backing. */
#define VULKAN_PREPARED_BYTES (8U * 1024U * 1024U)

/*
 * Events one chunk of a prepared graph holds.  A chunk is one physically
 * contiguous run, kept under 64 KiB so that fragmented memory still has it.
 */
#define PREPARED_EVENT_CHUNK 16U

/* One chunk of a prepared graph's events, in preparation order, the first used of them. */
struct bcm2711_vulkan_prepared_chunk {
	struct bcm2711_vulkan_prepared_chunk *next;
	uint32_t used;
	struct bcm2711_vulkan_prepared_event events[PREPARED_EVENT_CHUNK];
};

_Static_assert(sizeof(struct bcm2711_vulkan_prepared_chunk) <= 64U * 1024U, "an event chunk is a run that fragmented memory still has");

static int prepare_event(void *payload, const struct bcm2711_vulkan_draw_state *state, const struct bcm2711_vulkan_record *record);
static int build_prepared(struct bcm2711_vulkan_prepared *prepared);
static int snapshot_descriptors(struct bcm2711_vulkan_prepared_event *event, const struct bcm2711_vulkan_draw_state *state);
static bool draw_reads_cleared(const struct bcm2711_vulkan_prepared_event *event, const struct bcm2711_vulkan_draw_state *state);
static int release_event(struct bcm2711_vulkan_prepared_event *event);
static struct bcm2711_vulkan_prepared_event *event_take(struct bcm2711_vulkan_prepared *prepared);
static int prepare_sets(struct bcm2711_vulkan_prepared *prepared);
static int charge_pending(struct bcm2711_vulkan_prepared *prepared);

/*
 * Creates complete independently retained CPU draw snapshots and atomically freezes their ordinary primary and descriptor graph.
 */
int
bcm2711_vulkan_prepared_create(
	struct bcm2711_vulkan_object *command_object,
	struct bcm2711_vulkan_prepared **prepared)
{
	struct bcm2711_vulkan_prepared *created;
	int error;
	int released;

	/* Only a current exact primary can acquire a new pending preparation owner. */
	*prepared = NULL;
	if (command_object == NULL ||
	    command_object->kind != I915_VK_OBJ_COMMAND_BUFFER ||
	    !command_object->published ||
	    command_object->session->closing)
		return EINVAL;

	/* One zeroed root owns every partial snapshot until complete construction transfers it to the caller. */
	created = kern_calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	error = bcm2711_vulkan_object_retain(command_object);
	if (error != 0) {
		kern_free(created);
		return error;
	}

	/* The independently retained primary keeps all immutable record inputs alive even if their public identities later retire. */
	created->command = command_object;
	error = build_prepared(created);
	if (error != 0) {
		released = bcm2711_vulkan_prepared_release(created, true);
		if (released != 0)
			return released;
		return error;
	}

	/* Publication follows complete snapshots and pending charges; no actual native job has launched. */
	*prepared = created;

	/* Succeeded: the caller owns a frozen primary and exact consumed descriptors for later native lowering. */
	return 0;
}

/*
 * Releases a complete prepared graph only when no native DMA can still read any of its independent inputs.
 */
int
bcm2711_vulkan_prepared_release(
	struct bcm2711_vulkan_prepared *prepared,
	bool retired)
{
	struct bcm2711_vulkan_prepared_event *event;
	struct bcm2711_vulkan_prepared_event *next;
	struct bcm2711_vulkan_prepared_set *use;
	struct bcm2711_vulkan_prepared_set *next_use;
	struct bcm2711_vulkan_prepared_chunk *chunk;
	struct bcm2711_vulkan_prepared_chunk *next_chunk;
	struct bcm2711_vulkan_command_buffer *command;
	int error;
	int released;

	/* Uncertain native execution retains the entire graph and all mutation prohibitions for completion or confirmed reset. */
	if (prepared == NULL)
		return 0;
	if (!retired)
		return EBUSY;

	/* Restore every distinct ordinary set charge while the primary still owns each borrowed set. */
	command = prepared->command->payload;
	use = prepared->sets;
	while (use != NULL) {
		next_use = use->next;
		if (prepared->pending) {
			if (use->set->pending == 0)
				__builtin_trap();
			use->set->pending--;
		}

		/* Set bookkeeping owns no additional graph edge; the retained primary supplies its lifetime. */
		kern_free(use);
		use = next_use;
	}

	/* Pending means the primary's nodes cannot be reset through a public pool or buffer identity. */
	if (prepared->pending) {
		if (command->pending == 0)
			__builtin_trap();
		command->pending--;
		prepared->pending = false;
	}

	/* Retire every independent descriptor snapshot even when an earlier native backing requires quarantine recovery. */
	error = 0;
	event = prepared->first;
	while (event != NULL) {
		next = event->next;
		released = release_event(event);
		if (released != 0 && error == 0)
			error = released;
		event = next;
	}

	/* The released events' storage goes with their chunks. */
	for (chunk = prepared->chunks; chunk != NULL; chunk = next_chunk) {
		next_chunk = chunk->next;
		kern_free(chunk);
	}

	/* The primary graph retires last, after all borrowed snapshot pointers have ceased to be used. */
	released = bcm2711_vulkan_object_release(prepared->command);
	if (released != 0 && error == 0)
		error = released;
	kern_free(prepared);
	if (error != 0)
		return error;

	/* Succeeded: pending charges, descriptor copies and the independent primary graph owner retired exactly once. */
	return 0;
}

/* Completes all CPU snapshots and distinct-set bookkeeping before charging any pending mutation prohibition. */
static int
build_prepared(
	struct bcm2711_vulkan_prepared *prepared)
{
	struct bcm2711_vulkan_command_buffer *command;
	int error;

	/* Validate all recorded draws before acquiring exact consumed descriptor copies at each preparation point. */
	command = prepared->command->payload;
	error = bcm2711_vulkan_draw_walk(command, prepare_event, prepared);
	if (error != 0)
		return error;

	/* Every recorded ordinary set receives one distinct pending charge even when its bindings are not consumed. */
	error = prepare_sets(prepared);
	if (error != 0)
		return error;

	/* Complete counter validation prevents publication of a partial mutation prohibition. */
	error = charge_pending(prepared);
	if (error != 0)
		return error;

	/* Succeeded: all snapshots and pending charges belong to one complete primary owner. */
	return 0;
}

/* Copies one complete pass/draw preparation point and acquires descriptor snapshots before appending it to the owned prefix. */
static int
prepare_event(
	void *payload,
	const struct bcm2711_vulkan_draw_state *state,
	const struct bcm2711_vulkan_record *record)
{
	struct bcm2711_vulkan_prepared *prepared;
	const struct bcm2711_vulkan_framebuffer *framebuffer;
	struct bcm2711_vulkan_prepared_event *event;
	struct bcm2711_vulkan_prepared_event *split;
	int error;
	int released;

	/* Each finite native preparation point is charged before allocation; failure leaves the existing prefix untouched. */
	prepared = payload;
	if (sizeof(*event) > VULKAN_PREPARED_BYTES - prepared->bytes)
		return ENOSPC;

	/* Takes one zeroed event from the graph's chunks; its partial descriptor clones can be retired individually. */
	event = event_take(prepared);
	if (event == NULL)
		return ENOMEM;

	/* The primary reference keeps the exact immutable pass record and compiled pipeline graph independent of public identities. */
	event->opcode = record->opcode;
	event->record = record;
	event->pass = state->pass;
	if (record->opcode == GPU_OP_CMD_DRAW || record->opcode == GPU_OP_CMD_DRAW_INDEXED) {
		framebuffer = state->pass->objects[1]->payload;
		event->width = framebuffer->width;
		event->height = framebuffer->height;
		event->area = state->pass->area;
		event->pipeline = state->pipeline;
		kern_memcpy(event->vertices, state->vertices, sizeof(event->vertices));
		kern_memcpy(event->offsets, state->offsets, sizeof(event->offsets));
		kern_memcpy(event->push, state->push, sizeof(event->push));
		if (state->pipeline->static_viewport)
			kern_memcpy(event->viewport, state->pipeline->viewport, sizeof(event->viewport));
		else
			kern_memcpy(event->viewport, state->viewport->words, sizeof(event->viewport));
		if (state->pipeline->static_scissor)
			event->scissor = state->pipeline->scissor;
		else
			event->scissor = state->scissor->area;
		event->dynamic = state->dynamic;
		event->occlusion = state->occlusion;
		event->occlusion_query = state->occlusion_query;
		kern_memcpy(event->draw, record->words, sizeof(event->draw));
		if (record->indirect && record->count != 0) {
			event->indirect = record->objects[0]->payload;
			event->indirect_offset = record->offsets[0];
		}
		if (record->opcode == GPU_OP_CMD_DRAW_INDEXED) {
			event->indices = state->indices;
			event->index_offset = state->index_offset;
			event->index_type = state->index_type;
		}

		error = snapshot_descriptors(event, state);
		if (error != 0) {
			released = release_event(event);
			if (released != 0)
				return released;
			return error;
		}
	} else if (record->opcode == GPU_OP_CMD_DISPATCH || record->opcode == GPU_OP_CMD_DISPATCH_INDIRECT) {
		/*
		 * A dispatch, seen through the compute bind point's view: its
		 * pipeline, its pushed words, its workgroup counts (or the
		 * buffer that holds them, which the record retains) and its
		 * descriptors.
		 */
		event->pipeline = state->pipeline;
		kern_memcpy(event->push[0], state->push[0], sizeof(event->push[0]));
		if (record->opcode == GPU_OP_CMD_DISPATCH) {
			kern_memcpy(event->draw, record->words, 3U * sizeof(event->draw[0]));
			kern_memcpy(event->base, &record->words[3], sizeof(event->base));
		} else {
			event->vertices[0] = record->objects[0]->payload;
			event->offsets[0] = record->offsets[0];
		}

		error = snapshot_descriptors(event, state);
		if (error != 0) {
			released = release_event(event);
			if (released != 0)
				return released;
			return error;
		}
	}

	/* A render pass's first native pass begins unsplit; a clear of its attachments or a barrier inside it splits it. */
	if (record->opcode == GPU_OP_CMD_BEGIN_RENDER_PASS)
		prepared->split_seen = false;
	else if (record->opcode == GPU_OP_CMD_CLEAR_ATTACHMENTS || (record->opcode == GPU_OP_CMD_PIPELINE_BARRIER && state->pass != NULL))
		prepared->split_seen = true;

	/*
	 * A draw that reads, as an input attachment, an attachment its render
	 * pass clears at load draws after a native pass that clears and
	 * stores it: the load happens before the subpass's first use (Vulkan
	 * 1.0, 7.4), which the image the draw reads must show.
	 */
	if ((record->opcode == GPU_OP_CMD_DRAW || record->opcode == GPU_OP_CMD_DRAW_INDEXED) &&
	    !prepared->split_seen &&
	    draw_reads_cleared(event, state)) {
		if (sizeof(*split) > VULKAN_PREPARED_BYTES - prepared->bytes - sizeof(*event)) {
			released = release_event(event);
			if (released != 0)
				return released;
			return ENOSPC;
		}
		split = event_take(prepared);
		if (split == NULL) {
			released = release_event(event);
			if (released != 0)
				return released;
			return ENOMEM;
		}

		/* The record is the begin record; a barrier inside a pass reads no record of its own. */
		split->opcode = GPU_OP_CMD_PIPELINE_BARRIER;
		split->record = state->pass;
		split->pass = state->pass;
		if (prepared->last == NULL)
			prepared->first = split;
		else
			prepared->last->next = split;
		prepared->last = split;
		prepared->bytes += sizeof(*split);
		prepared->split_seen = true;
	}

	/* Only a fully constructed event enters the owned prefix; pending CPU bytes never count an unowned node. */
	if (prepared->last == NULL) {
		prepared->first = event;
	} else {
		prepared->last->next = event;
	}

	/* The tail and CPU-storage charge become visible together only after complete ownership publication. */
	prepared->last = event;
	prepared->bytes += sizeof(*event);

	/* Succeeded: the caller owns one complete immutable CPU preparation point without any native DMA launch. */
	return 0;
}

/*
 * Reports whether a draw reads, as an input attachment, an image that a
 * colour attachment its render pass clears at load draws into.
 */
static bool
draw_reads_cleared(
	const struct bcm2711_vulkan_prepared_event *event,
	const struct bcm2711_vulkan_draw_state *state)
{
	const struct bcm2711_vulkan_pass *description;
	const struct bcm2711_vulkan_framebuffer *framebuffer;
	const struct bcm2711_vulkan_descriptor *descriptor;
	const struct bcm2711_vulkan_image_view *view;
	const struct bcm2711_vulkan_image_view *target;
	uint32_t set;
	uint32_t slot;
	uint32_t colour;

	/* The render pass and framebuffer the draw is in. */
	description = state->pass->objects[0]->payload;
	framebuffer = state->pass->objects[1]->payload;

	/* Each consumed input attachment descriptor. */
	for (set = 0; set < BCM2711_VULKAN_PIPELINE_SETS; set++) {
		for (slot = 0; slot < BCM2711_VULKAN_LAYOUT_BINDINGS; slot++) {
			if ((event->used[set] & (1U << slot)) == 0)
				continue;
			descriptor = &event->descriptors[set][slot];
			if (!descriptor->input || descriptor->view == NULL)
				continue;
			view = descriptor->view->payload;

			/* A colour slot cleared at load that draws into the same image. */
			for (colour = 0; colour < description->colour_count; colour++) {
				if (!description->colour_used[colour] ||
				    description->colours[colour].loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR ||
				    framebuffer->colours[colour] == NULL)
					continue;
				target = framebuffer->colours[colour]->payload;
				if (target->owner.parent->payload == view->owner.parent->payload)
					return true;
			}
		}
	}

	/* Succeeded: no input of the draw is an attachment the pass cleared at load. */
	return false;
}

/* Clones each statically consumed descriptor once across all native stage uniform streams. */
static int
snapshot_descriptors(
	struct bcm2711_vulkan_prepared_event *event,
	const struct bcm2711_vulkan_draw_state *state)
{
	const struct bcm2711_shader_binary *program;
	const struct bcm2711_shader_uniform *uniform;
	const struct bcm2711_vulkan_descriptor *descriptor;
	VkDescriptorType type;
	uint32_t stage;
	uint32_t index;
	uint32_t slot;
	int error;

	/* Constants, dynamic viewport and pushed scalars already have exact copied values and require no descriptor owner. */
	for (stage = 0; stage < 3; stage++) {
		/* A compute pipeline has its one program first. */
		program = state->pipeline->programs[stage];
		if (program == NULL)
			continue;
		for (index = 0; index < program->uniform_count; index++) {
			uniform = &program->uniforms[index];
			type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			if (uniform->kind == BCM2711_SHADER_BLOCK ||
			    uniform->kind == BCM2711_SHADER_BLOCK_BASE ||
			    uniform->kind == BCM2711_SHADER_BLOCK_LIMIT) {
				type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
			} else if (uniform->kind == BCM2711_SHADER_STORAGE_BASE ||
				   uniform->kind == BCM2711_SHADER_STORAGE_LIMIT ||
				   uniform->kind == BCM2711_SHADER_STORAGE_SIZE) {
				type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			} else if (uniform->kind >= BCM2711_SHADER_IMAGE_BASE && uniform->kind <= BCM2711_SHADER_IMAGE_SIZE) {
				type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			} else if (uniform->kind != BCM2711_SHADER_TEXTURE &&
				   uniform->kind != BCM2711_SHADER_SAMPLER &&
				   uniform->kind != BCM2711_SHADER_TEXTURE_SIZE) {
				continue;
			}

			/* Resolve the exact current canonical slot through already validated descriptor prefix compatibility. */
			error = bcm2711_vulkan_draw_descriptor(state, uniform, type, &descriptor);
			if (error != 0)
				return error;
			slot = (uint32_t)(descriptor - state->sets[uniform->set].set->bindings);
			if (slot >= BCM2711_VULKAN_LAYOUT_BINDINGS)
				return EINVAL;
			if ((event->used[uniform->set] & (1U << slot)) != 0)
				continue;

			/* Each successful clone owns its exact view/sampler or buffer interval independently of mutable descriptor storage. */
			error = bcm2711_vulkan_descriptor_clone(descriptor, &event->descriptors[uniform->set][slot]);
			if (error != 0)
				return error;
			event->used[uniform->set] |= 1U << slot;

			/* A uniform buffer's copy starts where this draw reads it, after a dynamic buffer's offset. */
			if (uniform->kind == BCM2711_SHADER_BLOCK ||
			    uniform->kind == BCM2711_SHADER_BLOCK_BASE ||
			    uniform->kind == BCM2711_SHADER_BLOCK_LIMIT) {
				error = bcm2711_vulkan_draw_dynamic_offset(state, uniform, descriptor, &event->descriptors[uniform->set][slot].offset);
				if (error != 0)
					return error;
			}
		}
	}

	/* Succeeded: every shader-consumed descriptor appears once in the independent snapshot owner graph. */
	return 0;
}

/* Retires all successful descriptor clones from one complete or partially constructed preparation event. */
static int
release_event(
	struct bcm2711_vulkan_prepared_event *event)
{
	uint32_t set;
	uint32_t slot;
	int error;
	int released;

	/* A used bit exists only after clone ownership succeeded; all such edges retire even after the first native error. */
	error = 0;
	for (set = 0; set < BCM2711_VULKAN_PIPELINE_SETS; set++) {
		for (slot = 0; slot < BCM2711_VULKAN_LAYOUT_BINDINGS; slot++) {
			if ((event->used[set] & (1U << slot)) == 0)
				continue;
			released = bcm2711_vulkan_descriptor_release(&event->descriptors[set][slot]);
			if (released != 0 && error == 0)
				error = released;
		}
	}

	/* Immutable pipeline, pass and vertex pointers are borrowed from the primary root; the event's storage is its graph's chunk. */
	if (error != 0)
		return error;

	/* Succeeded: this preparation event no longer owns any independent descriptor resource. */
	return 0;
}

/* Collects each distinct recorded ordinary set before applying pending mutation prohibitions. */
static int
prepare_sets(
	struct bcm2711_vulkan_prepared *prepared)
{
	struct bcm2711_vulkan_command_buffer *command;
	struct bcm2711_vulkan_command_node *node;
	struct bcm2711_vulkan_record *record;
	struct bcm2711_vulkan_descriptor_set *set;
	struct bcm2711_vulkan_prepared_set *use;
	uint32_t index;
	bool found;

	/* Ordinary bindings cannot be updated while pending even when the current shader does not consume every binding. */
	command = prepared->command->payload;
	for (node = command->first; node != NULL; node = node->next) {
		record = (struct bcm2711_vulkan_record *)node;
		if (record->opcode != GPU_OP_CMD_BIND_DESCRIPTOR_SETS)
			continue;
		for (index = 0; index < record->count; index++) {
			set = record->objects[index + 1U]->payload;
			found = false;
			for (use = prepared->sets; use != NULL; use = use->next) {
				if (use->set == set) {
					found = true;
					break;
				}
			}

			/* Repeated bindings acquire one pending charge per prepared primary rather than one per draw or record. */
			if (found)
				continue;
			if (sizeof(*use) > VULKAN_PREPARED_BYTES - prepared->bytes)
				return ENOSPC;
			use = kern_calloc(1, sizeof(*use));
			if (use == NULL)
				return ENOMEM;

			/* The retained primary supplies this borrowed set's lifetime; no pool/primary ownership cycle is introduced. */
			use->set = set;
			use->next = prepared->sets;
			prepared->sets = use;
			prepared->bytes += sizeof(*use);
		}
	}

	/* Succeeded: complete distinct-set bookkeeping can now be validated and charged atomically. */
	return 0;
}

/* Validates every counter before making the primary and all recorded ordinary sets immutable for native preparation ownership. */
static int
charge_pending(
	struct bcm2711_vulkan_prepared *prepared)
{
	struct bcm2711_vulkan_command_buffer *command;
	struct bcm2711_vulkan_prepared_set *use;

	/* No counter can wrap into the zero value that permits reset, update or native graph retirement. */
	command = prepared->command->payload;
	if (command->pending == 0xffffffffU)
		return EOVERFLOW;
	for (use = prepared->sets; use != NULL; use = use->next) {
		if (use->set->pending == 0xffffffffU)
			return EOVERFLOW;
	}

	/* Every distinct set remains immutable throughout queue wait, execution and any uncertain native retirement. */
	for (use = prepared->sets; use != NULL; use = use->next)
		use->set->pending++;

	/* The retained primary's nodes cannot be reset while this prepared native owner exists. */
	command->pending++;
	prepared->pending = true;

	/* Succeeded: all pending mutations are prohibited without a partial counter transaction. */
	return 0;
}

/* Takes the next zeroed event from the prepared graph's newest chunk, adding a chunk when it is full. */
static struct bcm2711_vulkan_prepared_event *
event_take(
	struct bcm2711_vulkan_prepared *prepared)
{
	struct bcm2711_vulkan_prepared_chunk *chunk;

	/* A new chunk goes to the head of the graph's list; its events are zeroed. */
	chunk = prepared->chunks;
	if (chunk == NULL || chunk->used == PREPARED_EVENT_CHUNK) {
		chunk = kern_calloc(1, sizeof(*chunk));
		if (chunk == NULL)
			return NULL;
		chunk->next = prepared->chunks;
		prepared->chunks = chunk;
	}

	/* Reports the next unused event of the newest chunk. */
	chunk->used++;
	return &chunk->events[chunk->used - 1U];
}
