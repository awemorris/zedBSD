/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A filter program (svg-filter-program.h): its block, running its steps
 * with the pixel operations of svg-filter.c, and scaling it.
 */

#include "svg/svg-filter-program.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The furthest a step's box reaches from the origin; a box past it is cut there, so that it stays a count of pixels. */
#define PROGRAM_PIXELS_MAX	1.0e7f

/* The start and the factor of the hash of a program's bytes (FNV-1a, 64 bits). */
#define PROGRAM_HASH_START	0xcbf29ce484222325ULL
#define PROGRAM_HASH_PRIME	0x100000001b3ULL

/* How far a scaled edge may stand past a whole pixel and still be on it. */
#define PROGRAM_EDGE_SLACK	0.001f

/* The last step that reads each result and source (svg_filter_program_last_reads), and the step being run. */
struct program_reads {
	int *last_read;
	int source_read;
	int alpha_read;
	int index;
};

static int program_pixel(float value);
static uint32_t program_converted(const struct svg_filter_step *steps, int input, int linear);
static const float *program_values(const struct svg_filter_program *program);
static int program_step(const struct svg_filter_program *program, const struct svg_filter_step *step, const struct program_reads *reads, struct svg_filter_image *made, struct svg_filter_image *source, struct svg_filter_image *out);
static int program_takes(const struct svg_filter_step *step, const struct program_reads *reads, int input);
static int program_input(const struct svg_filter_program *program, int input, int linear, int take, struct svg_filter_image *made, struct svg_filter_image *source, struct svg_filter_image *copy);
static int program_over(const struct svg_filter_program *program, const struct svg_filter_step *step, const struct program_reads *reads, struct svg_filter_image *made, struct svg_filter_image *source, struct svg_filter_image *out);
static int program_two(const struct svg_filter_program *program, const struct svg_filter_step *step, const struct program_reads *reads, struct svg_filter_image *made, struct svg_filter_image *source, struct svg_filter_image *out);
static int program_change(const struct svg_filter_program *program, const struct svg_filter_step *step, struct svg_filter_image *image);
static int program_transfer(const struct svg_filter_program *program, const struct svg_filter_step *step, struct svg_filter_image *image);

/* Makes a program's block of its header, steps and table values. */
struct svg_filter_program *
svg_filter_program_make(
	const struct svg_filter_program *header,
	const struct svg_filter_step *steps,
	const float *values)
{
	struct svg_filter_program *program;
	size_t step_bytes;
	size_t value_bytes;
	size_t bytes;
	unsigned char *block;

	/* One block for the three, zeroed so that equal programs have equal bytes. */
	step_bytes = (size_t)header->step_count * sizeof(*steps);
	value_bytes = (size_t)header->value_count * sizeof(*values);
	bytes = sizeof(*program) + step_bytes + value_bytes;
	block = calloc(1U, bytes);
	if (block == NULL)
		return NULL;

	/* The header, its size the block's. */
	program = (struct svg_filter_program *)block;
	memcpy(program, header, sizeof(*program));
	program->bytes = bytes;

	/* The steps and the values after it. */
	if (step_bytes != 0U)
		memcpy(block + sizeof(*program), steps, step_bytes);
	if (value_bytes != 0U)
		memcpy(block + sizeof(*program) + step_bytes, values, value_bytes);
	svg_filter_program_seal(program);

	/* Succeeded: the program. */
	return program;
}

/* Takes a program's hash again. */
void
svg_filter_program_seal(
	struct svg_filter_program *program)
{
	const unsigned char *bytes;
	uint64_t hash;
	size_t index;

	/* Every byte, the hash's own field as 0, so that equal programs hash alike. */
	program->hash = 0U;
	bytes = (const unsigned char *)program;
	hash = PROGRAM_HASH_START;
	for (index = 0U; index < program->bytes; index++) {
		hash ^= (uint64_t)bytes[index];
		hash *= PROGRAM_HASH_PRIME;
	}
	program->hash = hash;
}

/* The steps follow the header. */
const struct svg_filter_step *
svg_filter_program_steps(
	const struct svg_filter_program *program)
{
	return (const struct svg_filter_step *)(program + 1);
}

/* Runs a program's steps one after another, the last one's result becoming the picture. */
int
svg_filter_program_run(
	const struct svg_filter_program *program,
	struct svg_filter_image *picture,
	int origin_x,
	int origin_y)
{
	const struct svg_filter_step *steps;
	struct svg_filter_image *made;
	struct svg_filter_image *result;
	struct program_reads reads;
	float *pixels;
	size_t size;
	int box[4];
	int index;
	int other;
	int error;

	/* A program that is not applied leaves the picture. */
	if (program->refused)
		return 0;

	/* A filter with no primitive makes a transparent picture. */
	size = (size_t)picture->width * (size_t)picture->height;
	if (program->step_count == 0) {
		memset(picture->pixels, 0, size * 4U * sizeof(float));
		return 0;
	}

	/* Each step's result is kept until the last step that reads it has run. */
	steps = svg_filter_program_steps(program);
	made = calloc((size_t)program->step_count, sizeof(*made));
	reads.last_read = calloc((size_t)program->step_count, sizeof(*reads.last_read));
	if (made == NULL || reads.last_read == NULL) {
		free(made);
		free(reads.last_read);
		return ENOMEM;
	}
	svg_filter_program_last_reads(program, reads.last_read, &reads.source_read, &reads.alpha_read);

	/* The steps in turn, each cut to its box. */
	error = 0;
	for (index = 0; index < program->step_count && error == 0; index++) {
		reads.index = index;
		error = program_step(program, &steps[index], &reads, made, picture, &made[index]);
		if (error == 0 && steps[index].cropped) {
			box[0] = steps[index].box[0] + origin_x;
			box[1] = steps[index].box[1] + origin_y;
			box[2] = steps[index].box[2] + origin_x;
			box[3] = steps[index].box[3] + origin_y;
			svg_filter_crop(&made[index], box);
		}

		/* The results no later step reads go (the last one is the filter's). */
		for (other = 0; other <= index; other++) {
			if (other != program->step_count - 1 && reads.last_read[other] <= index)
				svg_filter_image_free(&made[other]);
		}
	}

	/* The last result, back in sRGB, is the picture: the two, of one size, exchange their pixels. */
	if (error == 0) {
		result = &made[program->step_count - 1];
		if (steps[program->step_count - 1].linear)
			svg_filter_to_srgb(result);
		pixels = picture->pixels;
		picture->pixels = result->pixels;
		result->pixels = pixels;
	}

	/* The results go. */
	for (index = 0; index < program->step_count; index++)
		svg_filter_image_free(&made[index]);
	free(made);
	free(reads.last_read);

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the picture is filtered. */
	return 0;
}

/* The last step that reads each result and source. */
void
svg_filter_program_last_reads(
	const struct svg_filter_program *program,
	int *last_read,
	int *source_read,
	int *alpha_read)
{
	const struct svg_filter_step *steps;
	const struct svg_filter_step *step;
	int reads_two;
	int index;

	/* Nothing is read yet. */
	*source_read = -1;
	*alpha_read = -1;
	for (index = 0; index < program->step_count; index++)
		last_read[index] = -1;

	/* Each step's inputs: a clear and a flood read none, a merge and the two-input steps two. */
	steps = svg_filter_program_steps(program);
	for (index = 0; index < program->step_count; index++) {
		step = &steps[index];
		if (step->kind == SVG_FILTER_STEP_CLEAR || step->kind == SVG_FILTER_STEP_FLOOD)
			continue;
		if (step->in >= 0)
			last_read[step->in] = index;
		else if (step->in == SVG_FILTER_SOURCE_GRAPHIC)
			*source_read = index;
		else
			*alpha_read = index;
		reads_two = step->kind == SVG_FILTER_STEP_OVER || step->kind == SVG_FILTER_STEP_COMPOSITE || step->kind == SVG_FILTER_STEP_BLEND;
		if (!reads_two)
			continue;
		if (step->in2 >= 0)
			last_read[step->in2] = index;
		else if (step->in2 == SVG_FILTER_SOURCE_GRAPHIC)
			*source_read = index;
		else
			*alpha_read = index;
	}
}

/* What the CPU pays to run a program, a unit about ten nanoseconds a pixel as measured. */
uint32_t
svg_filter_program_weight(
	const struct svg_filter_program *program)
{
	const struct svg_filter_step *steps;
	const struct svg_filter_step *step;
	uint32_t weight;
	int index;
	int channel;
	int gamma;

	/* A refused program is not run; one of no step only clears the picture. */
	if (program->refused)
		return 0U;
	if (program->step_count == 0)
		return 1U;

	/* Each step by its kind. */
	steps = svg_filter_program_steps(program);
	weight = 0U;
	for (index = 0; index < program->step_count; index++) {
		step = &steps[index];
		switch (step->kind) {
		case SVG_FILTER_STEP_CLEAR:
		case SVG_FILTER_STEP_OVER:
		case SVG_FILTER_STEP_COPY:
			weight += 1U;
			break;
		case SVG_FILTER_STEP_FLOOD:
		case SVG_FILTER_STEP_COMPOSITE:
		case SVG_FILTER_STEP_BLEND:
		case SVG_FILTER_STEP_MATRIX:
		case SVG_FILTER_STEP_FUNCTION:
			weight += 2U;
			break;
		case SVG_FILTER_STEP_OFFSET:
			weight += 3U;
			break;
		case SVG_FILTER_STEP_BLUR:
			weight += 4U;
			break;
		case SVG_FILTER_STEP_SHADOW:
			weight += 9U;
			break;
		default:
			/* A transfer: a gamma channel's power costs far more than a table or a line. */
			gamma = 0;
			for (channel = 0; channel < 4; channel++) {
				if (step->transfer[channel].kind == SVG_FILTER_GAMMA)
					gamma = 1;
			}
			weight += gamma ? 10U : 3U;
			break;
		}

		/* A copy of an input moved to or from linearRGB. */
		if (step->kind == SVG_FILTER_STEP_CLEAR || step->kind == SVG_FILTER_STEP_FLOOD)
			continue;
		if (step->kind != SVG_FILTER_STEP_OVER)
			weight += program_converted(steps, step->in, step->linear);
		if (step->kind == SVG_FILTER_STEP_OVER || step->kind == SVG_FILTER_STEP_COMPOSITE || step->kind == SVG_FILTER_STEP_BLEND)
			weight += program_converted(steps, step->in2, step->linear);
	}

	/* The result moved back to sRGB. */
	if (steps[program->step_count - 1].linear)
		weight += 2U;

	/* Succeeded: the weight. */
	return weight;
}

/* What a program's input costs to move between sRGB and linearRGB for a step that works in the other (SourceAlpha's black is the same in both). */
static uint32_t
program_converted(
	const struct svg_filter_step *steps,
	int input,
	int linear)
{
	int from;

	if (input == SVG_FILTER_SOURCE_ALPHA)
		return 0U;
	from = 0;
	if (input >= 0)
		from = steps[input].linear;
	return from != linear ? 2U : 0U;
}

/* A copy of a program with every length scaled. */
struct svg_filter_program *
svg_filter_program_scaled(
	const struct svg_filter_program *program,
	float sx,
	float sy)
{
	struct svg_filter_program *copy;
	struct svg_filter_step *steps;
	struct svg_filter_step *step;
	int index;
	int side;

	/* The whole block, then its lengths scaled in place. */
	copy = malloc(program->bytes);
	if (copy == NULL)
		return NULL;
	memcpy(copy, program, program->bytes);

	/* The region (x, y, width, height), and the sides (left, top, right, bottom). */
	for (side = 0; side < 4; side++) {
		copy->region[side] *= (side & 1) != 0 ? sy : sx;
		copy->reach[side] *= (side & 1) != 0 ? sy : sx;
		copy->grow[side] *= (side & 1) != 0 ? sy : sx;

		/* The spread keeps within its limit, however large the scale (one that is not a number spreads nothing). */
		if (!(copy->grow[side] > 0.0f))
			copy->grow[side] = 0.0f;
		if (copy->grow[side] > SVG_FILTER_GROW_MAX)
			copy->grow[side] = SVG_FILTER_GROW_MAX;
	}
	copy->scale[0] *= sx;
	copy->scale[1] *= sy;

	/* Each step's box, outward to whole pixels, its deviations and its offset. */
	steps = (struct svg_filter_step *)(copy + 1);
	for (index = 0; index < copy->step_count; index++) {
		step = &steps[index];
		step->box[0] = program_pixel(floorf((float)step->box[0] * sx + PROGRAM_EDGE_SLACK));
		step->box[1] = program_pixel(floorf((float)step->box[1] * sy + PROGRAM_EDGE_SLACK));
		step->box[2] = program_pixel(ceilf((float)step->box[2] * sx - PROGRAM_EDGE_SLACK));
		step->box[3] = program_pixel(ceilf((float)step->box[3] * sy - PROGRAM_EDGE_SLACK));
		step->sigma[0] *= sx;
		step->sigma[1] *= sy;
		step->shift[0] *= sx;
		step->shift[1] *= sy;
	}
	svg_filter_program_seal(copy);

	/* Succeeded: the scaled copy. */
	return copy;
}

/* The whole pixels the filter region spans from the origin. */
void
svg_filter_program_region_box(
	const struct svg_filter_program *program,
	int box[4])
{
	const float *region;

	/* An empty region (or one that is not a number) spans nothing. */
	region = program->region;
	box[0] = 0;
	box[1] = 0;
	box[2] = 0;
	box[3] = 0;
	if (!(region[2] > 0.0f) || !(region[3] > 0.0f))
		return;

	/* The pixels its edges touch. */
	box[0] = program_pixel(floorf(region[0] + PROGRAM_EDGE_SLACK));
	box[1] = program_pixel(floorf(region[1] + PROGRAM_EDGE_SLACK));
	box[2] = program_pixel(ceilf(region[0] + region[2] - PROGRAM_EDGE_SLACK));
	box[3] = program_pixel(ceilf(region[1] + region[3] - PROGRAM_EDGE_SLACK));
}

/* Cuts every step's result to the filter region. */
void
svg_filter_program_cut_region(
	struct svg_filter_program *program)
{
	struct svg_filter_step *steps;
	struct svg_filter_step *step;
	int region[4];
	int index;

	/* The region's pixels. */
	svg_filter_program_region_box(program, region);

	/* Each step keeps the part of its box inside them, or the whole of them. */
	steps = (struct svg_filter_step *)(program + 1);
	for (index = 0; index < program->step_count; index++) {
		step = &steps[index];
		if (!step->cropped) {
			step->cropped = 1;
			memcpy(step->box, region, sizeof(region));
			continue;
		}
		if (step->box[0] < region[0])
			step->box[0] = region[0];
		if (step->box[1] < region[1])
			step->box[1] = region[1];
		if (step->box[2] > region[2])
			step->box[2] = region[2];
		if (step->box[3] > region[3])
			step->box[3] = region[3];
	}
	svg_filter_program_seal(program);
}

/* A coordinate in pixels as a count: the furthest one for a coordinate past it, 0 for one that is not a number. */
static int
program_pixel(float value)
{
	/* A coordinate that is not a number is no place at all. */
	if (value != value)
		return 0;

	/* The furthest either way. */
	if (value > PROGRAM_PIXELS_MAX)
		return (int)PROGRAM_PIXELS_MAX;
	if (value < -PROGRAM_PIXELS_MAX)
		return -(int)PROGRAM_PIXELS_MAX;

	/* Succeeded: the coordinate. */
	return (int)value;
}

/* The table values follow the steps. */
static const float *
program_values(
	const struct svg_filter_program *program)
{
	const struct svg_filter_step *steps;

	steps = svg_filter_program_steps(program);
	return (const float *)(steps + program->step_count);
}

/* Makes one step's result (the whole picture's size) into out. */
static int
program_step(
	const struct svg_filter_program *program,
	const struct svg_filter_step *step,
	const struct program_reads *reads,
	struct svg_filter_image *made,
	struct svg_filter_image *source,
	struct svg_filter_image *out)
{
	struct svg_filter_image input;
	int whole[4];
	int take;
	int error;

	/* A transparent picture, and a flood over it. */
	if (step->kind == SVG_FILTER_STEP_CLEAR || step->kind == SVG_FILTER_STEP_FLOOD) {
		error = svg_filter_image_make(out, source->width, source->height);
		if (error == 0 && step->kind == SVG_FILTER_STEP_FLOOD) {
			whole[0] = 0;
			whole[1] = 0;
			whole[2] = out->width;
			whole[3] = out->height;
			svg_filter_flood(out, step->color, whole);
		}
		return error;
	}

	/* A merge's next layer, and the steps of two inputs. */
	if (step->kind == SVG_FILTER_STEP_OVER) {
		error = program_over(program, step, reads, made, source, out);
		return error;
	}
	if (step->kind == SVG_FILTER_STEP_COMPOSITE || step->kind == SVG_FILTER_STEP_BLEND) {
		error = program_two(program, step, reads, made, source, out);
		return error;
	}

	/* The rest change their one input, which becomes the result. */
	take = program_takes(step, reads, step->in);
	error = program_input(program, step->in, step->linear, take, made, source, &input);
	if (error != 0)
		return error;

	/* A move goes onto a picture of its own. */
	if (step->kind == SVG_FILTER_STEP_OFFSET) {
		error = svg_filter_image_make(out, input.width, input.height);
		if (error == 0)
			svg_filter_offset(&input, step->shift[0], step->shift[1], out);
		svg_filter_image_free(&input);
		return error;
	}

	/* The others work in place. */
	error = program_change(program, step, &input);
	if (error != 0) {
		svg_filter_image_free(&input);
		return error;
	}

	/* Succeeded: the changed input is the result. */
	*out = input;
	return 0;
}

/*
 * Nonzero when an input of the step being run may be taken from its owner
 * rather than copied: no later step reads it, and a step of two inputs does
 * not read one picture as both (the two sources are one, SourceAlpha being
 * made of the SourceGraphic's pixels).
 */
static int
program_takes(
	const struct svg_filter_step *step,
	const struct program_reads *reads,
	int input)
{
	int reads_two;

	/* A step that reads one picture twice keeps it. */
	reads_two = step->kind == SVG_FILTER_STEP_OVER || step->kind == SVG_FILTER_STEP_COMPOSITE || step->kind == SVG_FILTER_STEP_BLEND;
	if (reads_two && (step->in == step->in2 || (step->in < 0 && step->in2 < 0)))
		return 0;

	/* An earlier step's result, last read here. */
	if (input >= 0)
		return reads->last_read[input] <= reads->index;

	/* The source, read after this step neither itself nor as its alpha. */
	return reads->source_read <= reads->index && reads->alpha_read <= reads->index;
}

/*
 * An input in the space wanted (linear): the source, its alpha or an earlier
 * step's result, taken from its owner (which is left with no pixels) when
 * take is nonzero, and a copy otherwise.
 */
static int
program_input(
	const struct svg_filter_program *program,
	int input,
	int linear,
	int take,
	struct svg_filter_image *made,
	struct svg_filter_image *source,
	struct svg_filter_image *copy)
{
	struct svg_filter_image *from;
	size_t size;
	size_t index;
	int from_linear;
	int error;

	/* The source is in sRGB; a step's result is in the step's space. */
	from = source;
	from_linear = 0;
	if (input >= 0) {
		from = &made[input];
		from_linear = svg_filter_program_steps(program)[input].linear;
	}

	/* The owner's pixels where nothing else reads them, a copy of every one otherwise. */
	size = (size_t)source->width * (size_t)source->height;
	if (take) {
		*copy = *from;
		from->pixels = NULL;
	} else {
		error = svg_filter_image_make(copy, source->width, source->height);
		if (error != 0)
			return error;
		memcpy(copy->pixels, from->pixels, size * 4U * sizeof(float));
	}

	/* SourceAlpha is the source's coverage alone, its colors black, which no space changes. */
	if (input == SVG_FILTER_SOURCE_ALPHA) {
		for (index = 0U; index < size; index++) {
			copy->pixels[index * 4U] = 0.0f;
			copy->pixels[index * 4U + 1U] = 0.0f;
			copy->pixels[index * 4U + 2U] = 0.0f;
		}
		return 0;
	}

	/* The colors into the space wanted. */
	if (linear && !from_linear) {
		svg_filter_to_linear(copy);
	} else if (!linear && from_linear) {
		svg_filter_to_srgb(copy);
	}

	/* Succeeded: the input. */
	return 0;
}

/* One layer of a feMerge over the ones before, whose picture it takes over. */
static int
program_over(
	const struct svg_filter_program *program,
	const struct svg_filter_step *step,
	const struct program_reads *reads,
	struct svg_filter_image *made,
	struct svg_filter_image *source,
	struct svg_filter_image *out)
{
	struct svg_filter_image input;
	int take;
	int error;

	/* The layer. */
	take = program_takes(step, reads, step->in2);
	error = program_input(program, step->in2, step->linear, take, made, source, &input);
	if (error != 0)
		return error;

	/* The ones before, taken over, with the layer over them. */
	*out = made[step->in];
	made[step->in].pixels = NULL;
	svg_filter_over(out, &input);
	svg_filter_image_free(&input);

	/* Succeeded: the merge so far. */
	return 0;
}

/* feComposite and feBlend: in put together with in2. */
static int
program_two(
	const struct svg_filter_program *program,
	const struct svg_filter_step *step,
	const struct program_reads *reads,
	struct svg_filter_image *made,
	struct svg_filter_image *source,
	struct svg_filter_image *out)
{
	struct svg_filter_image first;
	struct svg_filter_image second;
	int take;
	int error;

	/* The two inputs. */
	take = program_takes(step, reads, step->in);
	error = program_input(program, step->in, step->linear, take, made, source, &first);
	if (error != 0)
		return error;
	take = program_takes(step, reads, step->in2);
	error = program_input(program, step->in2, step->linear, take, made, source, &second);
	if (error != 0) {
		svg_filter_image_free(&first);
		return error;
	}

	/* The picture they make. */
	error = svg_filter_image_make(out, first.width, first.height);
	if (error == 0 && step->kind == SVG_FILTER_STEP_COMPOSITE) {
		svg_filter_composite(&first, &second, (enum svg_filter_composite_kind)step->operation, step->k, out);
	} else if (error == 0) {
		svg_filter_blend(&first, &second, (enum svg_filter_blend_kind)step->operation, out);
	}

	/* The inputs go. */
	svg_filter_image_free(&first);
	svg_filter_image_free(&second);

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the two together. */
	return 0;
}

/* Changes a step's one input in place; a copy leaves it as it is. */
static int
program_change(
	const struct svg_filter_program *program,
	const struct svg_filter_step *step,
	struct svg_filter_image *image)
{
	struct css_filter function;
	int error;

	/* What each step does. */
	error = 0;
	switch (step->kind) {
	case SVG_FILTER_STEP_BLUR:
		error = svg_filter_blur(image, step->sigma[0], step->sigma[1]);
		break;
	case SVG_FILTER_STEP_SHADOW:
		error = svg_filter_shadow(image, step->color, step->sigma[0], step->sigma[1], step->shift[0], step->shift[1]);
		break;
	case SVG_FILTER_STEP_MATRIX:
		svg_filter_matrix(image, step->matrix);
		break;
	case SVG_FILTER_STEP_FUNCTION:
		memset(&function, 0, sizeof(function));
		function.kind = step->operation;
		function.amount = step->amount;
		svg_filter_function(image, &function);
		break;
	case SVG_FILTER_STEP_TRANSFER:
		error = program_transfer(program, step, image);
		break;
	default:
		break;
	}

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the input is changed. */
	return 0;
}

/* Passes the four channels through a step's transfer functions, their tables from the program's values. */
static int
program_transfer(
	const struct svg_filter_program *program,
	const struct svg_filter_step *step,
	struct svg_filter_image *image)
{
	struct svg_filter_transfer *functions;
	const struct svg_filter_step_transfer *kept;
	const float *values;
	int channel;

	/* The four functions as svg-filter.c takes them. */
	functions = calloc(4U, sizeof(*functions));
	if (functions == NULL)
		return ENOMEM;

	/* Each channel's kind, numbers and table. */
	values = program_values(program);
	for (channel = 0; channel < 4; channel++) {
		kept = &step->transfer[channel];
		functions[channel].kind = (enum svg_filter_transfer_kind)kept->kind;
		functions[channel].count = kept->count;
		functions[channel].slope = kept->slope;
		functions[channel].intercept = kept->intercept;
		functions[channel].amplitude = kept->amplitude;
		functions[channel].exponent = kept->exponent;
		functions[channel].offset = kept->offset;
		if (kept->count > 0)
			memcpy(functions[channel].values, &values[kept->first], (size_t)kept->count * sizeof(float));
	}

	/* Every pixel through them. */
	svg_filter_transfer_channels(image, functions);
	free(functions);

	/* Succeeded: the channels are mapped. */
	return 0;
}
