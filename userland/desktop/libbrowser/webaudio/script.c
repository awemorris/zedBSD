/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The script processor of Web Audio (script.h): the computing thread's side
 * of a node whose sound a script makes block by block.
 *
 * The input is gathered into blocks of size frames.  A full block waits in a
 * ring of slots for the script to take it, and its answer is played delay
 * frames after the block's first frame.  The computing thread never waits: a
 * block whose answer has not come when it is due is silence, a late answer is
 * dropped, and when the ring is full the oldest block not yet taken is given
 * up.  An offline context's processor instead counts itself among those that
 * hold up the graph while the next quantum needs an answer, and the computing
 * stops there until it has come (offline.c).  Every slot is made when the
 * node is, so computing allocates nothing.
 *
 * The node runs while a connection enters or leaves it; when neither is left
 * it ends as a source does, and webaudio_script_start runs it again.
 */

#include "webaudio/script.h"

#include "webaudio/node.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The smallest and the largest block. */
#define SCRIPT_SIZE_LEAST	256U
#define SCRIPT_SIZE_MOST	16384U

/* How much time, at least, a script has beyond one block to answer in a context computed in real time. */
#define SCRIPT_AHEAD_SECONDS	0.06

/* A rate past this is refused, so that the ring stays of a sensible size. */
#define SCRIPT_RATE_MOST	1.0e7

/* What a slot of the ring holds. */
enum script_state {
	SCRIPT_EMPTY,		/* nothing */
	SCRIPT_FILLING,		/* the input of the block being gathered */
	SCRIPT_WAITING,		/* a full block the script has not taken */
	SCRIPT_TAKEN,		/* a block the script has and has not answered */
	SCRIPT_ANSWERED		/* an answer not played to its end */
};

/*
 * One block of the ring: its input until the script takes it, then the answer
 * until it is played.  The number names it to the script and is never used
 * again, so that an answer for a block given up is told from a new one.
 */
struct script_slot {
	enum script_state state;
	uint64_t number;
	uint64_t due;		/* the frame its answer is first played at */
	float *input;		/* the input channels of size frames, one after another */
	float *output;		/* the output channels likewise */
};

/*
 * A script processor node.  Every field is read and written with the graph's
 * lock held.
 */
struct script_node {
	struct webaudio_node node;
	struct script_slot *slots;
	float *samples;			/* the input and output of every slot, one block */
	struct script_slot *filling;	/* the slot of the block being gathered, or NULL when it is given up */
	uint32_t slot_count;
	uint32_t size;
	uint32_t inputs;
	uint32_t outputs;
	uint32_t filled;		/* the frames of the block gathered so far */
	uint64_t delay;			/* from a block's first frame to the first frame of its answer */
	uint64_t number;		/* of the next block to begin */
	int waits;			/* an offline one, which holds up the graph */
	int holds;			/* counted among the processors that hold up the next quantum */
};

/* What a search for the block due first has found: its frame and the tag of its node. */
struct script_search {
	uint64_t due;
	uint32_t tag;
};

static int script_open(struct webaudio_node *node);
static void script_close(struct webaudio_node *node);
static void script_process(struct webaudio_node *node, const struct webaudio_quantum *quantum);
static uint64_t script_delay(double rate, uint32_t size, int waits);
static void script_reset(struct script_node *script);
static void script_begin(struct script_node *script, uint64_t frame);
static void script_gather(struct script_node *script, const struct webaudio_bus *input);
static void script_play(struct script_node *script, struct webaudio_bus *output, uint64_t frame);
static void script_hold(struct script_node *script, uint64_t frame);
static struct script_slot *script_empty(struct script_node *script);
static struct script_slot *script_oldest(struct script_node *script, enum script_state state);
static struct script_slot *script_covering(struct script_node *script, uint64_t frame);
static void script_look(struct webaudio_node *node, void *context);

const struct webaudio_kind webaudio_kind_script = {
	"script", 1, 1, sizeof(struct script_node), 0, script_open, script_close, script_process, NULL, 0, 1
};

/*
 * Runs a processor that was just made, or that ended and is connected again,
 * from an empty ring.  A running one goes on as it is.
 */
void
webaudio_script_start(
	struct webaudio_node *node)
{
	struct script_node *script;

	/* Only a script processor runs this way. */
	if (node->kind != &webaudio_kind_script)
		return;
	script = (struct script_node *)node;

	webaudio_graph_lock(node->graph);

	/* A stopped one starts with an empty ring. */
	if (!node->running) {
		script_reset(script);
		webaudio_graph_start(node);
	}

	webaudio_graph_unlock(node->graph);
}

/*
 * Takes the oldest block waiting and copies its input channels, each of size
 * frames, to the caller's (NULL not to).  0, ENOENT when none waits, or
 * EINVAL for another kind of node.
 */
int
webaudio_script_take(
	struct webaudio_node *node,
	struct webaudio_script_block *block,
	float *const *input)
{
	struct script_node *script;
	struct script_slot *slot;
	uint32_t channel;
	double rate;

	/* Only a script processor has blocks. */
	if (node->kind != &webaudio_kind_script)
		return EINVAL;
	script = (struct script_node *)node;

	webaudio_graph_lock(node->graph);

	/* The oldest one is taken first. */
	slot = script_oldest(script, SCRIPT_WAITING);
	if (slot == NULL) {
		webaudio_graph_unlock(node->graph);
		return ENOENT;
	}

	/* Its number, and the time its answer is played at. */
	rate = webaudio_graph_rate(node->graph);
	block->number = slot->number;
	block->time = (double)slot->due / rate;

	/* Its input. */
	if (input != NULL) {
		for (channel = 0; channel < script->inputs; channel++)
			memcpy(input[channel], slot->input + (size_t)channel * script->size, (size_t)script->size * sizeof(float));
	}
	slot->state = SCRIPT_TAKEN;

	webaudio_graph_unlock(node->graph);

	/* Succeeded: the script has the block. */
	return 0;
}

/*
 * Keeps a block's answer, of the output channels of size frames each, or
 * silence for NULL.  An answer of a block not taken, given up, or whose first
 * frame is computed already is dropped.
 */
void
webaudio_script_answer(
	struct webaudio_node *node,
	uint64_t number,
	const float *const *output)
{
	struct script_node *script;
	struct script_slot *slot;
	uint64_t position;
	uint32_t index;
	uint32_t channel;
	float *to;

	/* Only a script processor has blocks. */
	if (node->kind != &webaudio_kind_script)
		return;
	script = (struct script_node *)node;

	webaudio_graph_lock(node->graph);

	/* The block of that number the script has. */
	slot = NULL;
	for (index = 0; index < script->slot_count; index++) {
		if (script->slots[index].state == SCRIPT_TAKEN && script->slots[index].number == number) {
			slot = &script->slots[index];
			break;
		}
	}

	/* A block given up has no slot any more. */
	if (slot == NULL) {
		webaudio_graph_unlock(node->graph);
		return;
	}

	/* Once its first frame is computed it is too late, and the slot goes. */
	position = webaudio_graph_position(node->graph);
	if (position > slot->due) {
		slot->state = SCRIPT_EMPTY;
	} else {
		for (channel = 0; channel < script->outputs; channel++) {
			to = slot->output + (size_t)channel * script->size;
			if (output != NULL) {
				memcpy(to, output[channel], (size_t)script->size * sizeof(float));
			} else {
				memset(to, 0, (size_t)script->size * sizeof(float));
			}
		}
		slot->state = SCRIPT_ANSWERED;
	}

	/* The next quantum may no longer wait for this node. */
	script_hold(script, position);

	webaudio_graph_unlock(node->graph);
}

/*
 * Gives the tag of the node of a graph whose waiting block is due first, or 0
 * when no block waits.
 */
uint32_t
webaudio_script_waiting(
	struct webaudio_graph *graph)
{
	struct script_search search;

	/* Nothing found yet: any waiting block is due before the last frame. */
	search.due = UINT64_MAX;
	search.tag = 0;

	/* Looks at every node with the graph held still. */
	webaudio_graph_lock(graph);

	webaudio_graph_each(graph, script_look, &search);

	webaudio_graph_unlock(graph);

	/* Reports the node's tag. */
	return search.tag;
}

/*
 * Takes the input channels and makes the ring of the node, all at once, so
 * that computing allocates nothing.
 */
static int
script_open(
	struct webaudio_node *node)
{
	const struct webaudio_script_setting *setting;
	struct script_node *script;
	struct script_slot *slot;
	uint32_t channels;
	uint32_t given;
	uint32_t index;
	size_t block;
	double rate;
	int error;

	/* A node is made with a setting. */
	setting = node->setting;
	if (setting == NULL)
		return EINVAL;

	/* The block is a power of two within the limits. */
	if (setting->size < SCRIPT_SIZE_LEAST ||
	    setting->size > SCRIPT_SIZE_MOST ||
	    (setting->size & (setting->size - 1U)) != 0)
		return ERANGE;

	/* Some channels come in or go out, and no more than a signal may have. */
	if (setting->inputs > WEBAUDIO_CHANNELS_MAX || setting->outputs > WEBAUDIO_CHANNELS_MAX)
		return ERANGE;
	if (setting->inputs == 0 && setting->outputs == 0)
		return EINVAL;

	/* The graph's rate is within what a ring is made for. */
	rate = webaudio_graph_rate(node->graph);
	if (rate > SCRIPT_RATE_MOST)
		return ERANGE;

	/* Takes the setting and the delay it gives. */
	script = (struct script_node *)node;
	script->size = setting->size;
	script->inputs = setting->inputs;
	script->outputs = setting->outputs;
	script->waits = setting->waits;
	script->delay = script_delay(rate, setting->size, setting->waits);

	/* The input is mixed to exactly the channels asked for, one where none is. */
	channels = setting->inputs;
	if (channels == 0)
		channels = 1;
	node->channel_count = channels;
	node->count_mode = WEBAUDIO_COUNT_EXPLICIT;
	node->interpretation = WEBAUDIO_SPEAKERS;

	/* Room in the buses now, so that computing allocates nothing. */
	error = webaudio_bus_set(&node->inputs[0].bus, channels);
	if (error != 0)
		return error;
	webaudio_bus_silence(&node->inputs[0].bus);
	given = setting->outputs;
	if (given == 0)
		given = 1;
	error = webaudio_bus_set(&node->outputs[0].bus, given);
	if (error != 0)
		return error;
	webaudio_bus_silence(&node->outputs[0].bus);

	/* A slot for each block in flight: one for each block of the delay, the one filling and a spare. */
	script->slot_count = (uint32_t)(script->delay / script->size) + 2U;
	script->slots = calloc(script->slot_count, sizeof(*script->slots));
	if (script->slots == NULL)
		return ENOMEM;

	/* The samples of every slot, its input channels before its output channels. */
	block = (size_t)(script->inputs + script->outputs) * script->size;
	script->samples = calloc((size_t)script->slot_count * block, sizeof(*script->samples));
	if (script->samples == NULL) {
		free(script->slots);
		script->slots = NULL;
		return ENOMEM;
	}
	for (index = 0; index < script->slot_count; index++) {
		slot = &script->slots[index];
		slot->input = script->samples + (size_t)index * block;
		slot->output = slot->input + (size_t)script->inputs * script->size;
	}

	/* Succeeded: the ring is empty. */
	return 0;
}

/* Frees the ring, and no longer holds up the graph. */
static void
script_close(
	struct webaudio_node *node)
{
	struct script_node *script;

	script = (struct script_node *)node;

	/* A node that goes holds up nothing. */
	if (script->holds)
		webaudio_graph_script_holds(node->graph, 0);
	free(script->samples);
	free(script->slots);
}

/* Gathers the input into the block, gives the answer due, and ends a node with no connection left. */
static void
script_process(
	struct webaudio_node *node,
	const struct webaudio_quantum *quantum)
{
	struct script_node *script;
	struct webaudio_bus *output;

	script = (struct script_node *)node;
	output = &node->outputs[0].bus;

	/* A node not running yet, or ended, does nothing until it is started. */
	if (!node->running) {
		webaudio_bus_silence(output);
		return;
	}

	/* With nothing into it and nothing out of it the node ends, as a source does, and its blocks go. */
	if (node->incoming == 0 && node->outputs[0].first == NULL) {
		webaudio_graph_finish(node);
		script_reset(script);
		webaudio_bus_silence(output);
		return;
	}

	/* A new block begins with the quantum: a slot for it and the frame its answer is due. */
	if (script->filled == 0)
		script_begin(script, quantum->frame);

	script_gather(script, &node->inputs[0].bus);
	script_play(script, output, quantum->frame);
	script_hold(script, quantum->frame + WEBAUDIO_QUANTUM);
}

/*
 * The frames from a block's first to its answer's first: two blocks offline,
 * where the computing waits; else one block and the fewest more that give the
 * script its time, at least one.
 */
static uint64_t
script_delay(
	double rate,
	uint32_t size,
	int waits)
{
	uint64_t frames;
	uint64_t blocks;
	double ahead;

	/* The answer is waited for, so the script's time does not matter. */
	if (waits)
		return (uint64_t)size * 2U;

	/* Blocks enough to hold the time, computed a little ahead of being heard. */
	ahead = ceil(SCRIPT_AHEAD_SECONDS * rate);
	frames = (uint64_t)ahead;
	blocks = (frames + size - 1U) / size;
	if (blocks == 0)
		blocks = 1;

	/* Reports the delay. */
	return (uint64_t)size * (blocks + 1U);
}

/* Empties every slot and begins a block anew; the lock is held. */
static void
script_reset(
	struct script_node *script)
{
	uint32_t index;

	/* The blocks of an earlier run are given up. */
	for (index = 0; index < script->slot_count; index++)
		script->slots[index].state = SCRIPT_EMPTY;
	script->filling = NULL;
	script->filled = 0;

	/* With no block, the node holds up nothing. */
	script_hold(script, 0);
}

/* Chooses the slot of the block that begins at a frame, giving up the oldest block not taken for want of one. */
static void
script_begin(
	struct script_node *script,
	uint64_t frame)
{
	struct script_slot *slot;
	uint64_t number;

	/* A slot that is free, else the oldest one the script has not taken. */
	slot = script_empty(script);
	if (slot == NULL)
		slot = script_oldest(script, SCRIPT_WAITING);

	/* Every block has a number, one given up too. */
	number = script->number;
	script->number++;
	script->filling = slot;

	/* With every slot the script's, this block's input is given up. */
	if (slot == NULL)
		return;

	slot->state = SCRIPT_FILLING;
	slot->number = number;
	slot->due = frame + script->delay;
}

/* Copies a quantum of the input into the block, which waits for the script once full. */
static void
script_gather(
	struct script_node *script,
	const struct webaudio_bus *input)
{
	struct script_slot *slot;
	float *to;
	uint32_t channel;

	/* Each channel of the block, silence where the input has none. */
	slot = script->filling;
	if (slot != NULL) {
		for (channel = 0; channel < script->inputs; channel++) {
			to = slot->input + (size_t)channel * script->size + script->filled;
			if (channel < input->channels && !input->silent) {
				memcpy(to, input->samples + (size_t)channel * WEBAUDIO_QUANTUM, WEBAUDIO_QUANTUM * sizeof(float));
			} else {
				memset(to, 0, WEBAUDIO_QUANTUM * sizeof(float));
			}
		}
	}

	/* A block not full yet goes on with the next quantum. */
	script->filled += WEBAUDIO_QUANTUM;
	if (script->filled < script->size)
		return;
	script->filled = 0;
	if (slot == NULL)
		return;

	/* The script is told of the block. */
	slot->state = SCRIPT_WAITING;
	script->filling = NULL;
	webaudio_graph_script_filled(script->node.graph);
}

/* Gives the quantum of the answer due at a frame, silence where there is none, and lets played answers go. */
static void
script_play(
	struct script_node *script,
	struct webaudio_bus *output,
	uint64_t frame)
{
	struct script_slot *slot;
	uint32_t channels;
	uint32_t channel;
	uint32_t index;
	int error;

	/* The output has the channels asked for, one of silence where none is. */
	channels = script->outputs;
	if (channels == 0)
		channels = 1;
	error = webaudio_bus_set(output, channels);
	if (error != 0)
		return;

	/* Only an answer that has come is heard. */
	slot = script_covering(script, frame);
	if (slot == NULL ||
	    slot->state != SCRIPT_ANSWERED ||
	    script->outputs == 0) {
		webaudio_bus_silence(output);
	} else {
		for (channel = 0; channel < script->outputs; channel++) {
			memcpy(output->samples + (size_t)channel * WEBAUDIO_QUANTUM,
			       slot->output + (size_t)channel * script->size + (frame - slot->due),
			       WEBAUDIO_QUANTUM * sizeof(float));
		}
		output->silent = 0;
	}

	/* An answer played to its end leaves its slot. */
	for (index = 0; index < script->slot_count; index++) {
		slot = &script->slots[index];
		if (slot->state == SCRIPT_ANSWERED && slot->due + script->size <= frame + WEBAUDIO_QUANTUM)
			slot->state = SCRIPT_EMPTY;
	}
}

/* Counts the node among those that hold up the graph when the quantum at a frame needs an answer not come yet. */
static void
script_hold(
	struct script_node *script,
	uint64_t frame)
{
	struct script_slot *slot;
	int holds;

	/* Only a running offline one waits. */
	holds = 0;
	if (script->waits &&
	    script->node.running &&
	    !script->node.finished) {
		/* The answer due at the frame is missing while the block waits or is with the script. */
		slot = script_covering(script, frame);
		if (slot != NULL &&
		    (slot->state == SCRIPT_WAITING ||
		     slot->state == SCRIPT_TAKEN))
			holds = 1;
	}

	/* The graph counts each node once. */
	if (holds == script->holds)
		return;
	script->holds = holds;
	webaudio_graph_script_holds(script->node.graph, holds);
}

/* Finds a slot that holds nothing, or NULL. */
static struct script_slot *
script_empty(
	struct script_node *script)
{
	uint32_t index;

	/* The first one there is. */
	for (index = 0; index < script->slot_count; index++) {
		if (script->slots[index].state == SCRIPT_EMPTY)
			return &script->slots[index];
	}

	/* Every slot holds a block. */
	return NULL;
}

/* Finds the slot of a state whose block is the oldest, or NULL. */
static struct script_slot *
script_oldest(
	struct script_node *script,
	enum script_state state)
{
	struct script_slot *oldest;
	uint32_t index;

	/* The least number of those in the state. */
	oldest = NULL;
	for (index = 0; index < script->slot_count; index++) {
		if (script->slots[index].state != state)
			continue;
		if (oldest == NULL || script->slots[index].number < oldest->number)
			oldest = &script->slots[index];
	}

	/* Reports it. */
	return oldest;
}

/* Finds the block whose answer is played at a frame, or NULL; a block being gathered is not due yet. */
static struct script_slot *
script_covering(
	struct script_node *script,
	uint64_t frame)
{
	struct script_slot *slot;
	uint32_t index;

	/* No two blocks are due at one frame. */
	for (index = 0; index < script->slot_count; index++) {
		slot = &script->slots[index];
		if (slot->state == SCRIPT_EMPTY || slot->state == SCRIPT_FILLING)
			continue;
		if (slot->due <= frame && frame < slot->due + script->size)
			return slot;
	}

	/* None is due. */
	return NULL;
}

/* Keeps the node whose waiting block is due first, for webaudio_script_waiting. */
static void
script_look(
	struct webaudio_node *node,
	void *context)
{
	struct script_search *search;
	struct script_slot *slot;

	/* Only script processors have blocks. */
	if (node->kind != &webaudio_kind_script)
		return;

	/* The node's oldest waiting block, when it is due before what was found. */
	search = context;
	slot = script_oldest((struct script_node *)node, SCRIPT_WAITING);
	if (slot == NULL || slot->due >= search->due)
		return;
	search->due = slot->due;
	search->tag = node->tag;
}
