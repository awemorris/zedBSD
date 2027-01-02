/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The functions a document's colours go through that are held in streams,
 * PostScript calculator programs and tables of samples: each function's
 * stream is decoded and read once and what it holds kept, and the computing
 * one page may take is counted.
 *
 * The document is not trusted: a content stream can ask for any number of
 * colours, so the evaluations, the steps they run and the bytes decoded for
 * them are all taken from one allowance that each page starts anew.
 */

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <pdf.h>

#include "internal.h"

/* How many functions' streams a document keeps read at once. */
#define FUNCTION_CACHE_ENTRIES 8

/* The most inputs a table of samples is read with; an evaluation visits 2 to that power corners. */
#define FUNCTION_INPUTS_MAX 8

/* The most outputs of a table that are read (as many as a colour's), and the most its samples may hold. */
#define FUNCTION_OUTPUTS_MAX 4
#define FUNCTION_WIDTH_MAX 32

/* The most positions of a table (the product of /Size), and the most bytes of samples kept for one. */
#define FUNCTION_POSITIONS_MAX ((size_t)1 << 20)
#define FUNCTION_SAMPLES_MAX ((size_t)4 * 1024 * 1024)

/* What an entry keeps of a function's stream: a program (type 4) or a table of samples (type 0). */
enum function_kind {
	FUNCTION_PROGRAM,
	FUNCTION_SAMPLES
};

/*
 * One table of samples, read from its function: the shape of the table, how
 * its inputs and outputs are mapped, and the samples' bytes.
 *
 * The first input moves fastest.  outputs is how many numbers each position
 * holds; range and decode are kept for the first four of them.  data holds
 * only the data_size bytes the shape needs.
 */
struct function_samples {
	int inputs;
	int outputs;
	int bits;
	size_t size[FUNCTION_INPUTS_MAX];
	double domain[2 * FUNCTION_INPUTS_MAX];
	double encode[2 * FUNCTION_INPUTS_MAX];
	double range[2 * FUNCTION_OUTPUTS_MAX];
	double decode[2 * FUNCTION_OUTPUTS_MAX];
	unsigned char *data;
	size_t data_size;
};

/*
 * One function's stream, read: its program or its table, by kind, or the
 * errno that reading it reported.  object is the stream's object, which
 * lives until the document is closed; NULL for an entry not yet used.
 */
struct function_entry {
	const struct pdf_object *object;
	enum function_kind kind;
	int error;
	struct pdf_calculator *calculator;
	struct function_samples *samples;
};

/*
 * The functions of a document: the streams read, the entry the next one
 * takes, and the computing the current page has left.
 */
struct pdf_function_cache {
	struct function_entry entries[FUNCTION_CACHE_ENTRIES];
	size_t next;
	size_t work;
};

static int get_cache(struct pdf_document *document, struct pdf_function_cache **cache);
static int get_entry(struct pdf_document *document, struct pdf_object *function, enum function_kind kind, const struct function_entry **entry);
static int read_program(struct pdf_document *document, struct pdf_object *function, struct pdf_calculator **calculator);
static int read_samples(struct pdf_document *document, struct pdf_object *function, struct function_samples **samples);
static int fill_samples(struct pdf_document *document, struct pdf_object *function, struct function_samples *table);
static int read_shape(struct pdf_document *document, struct pdf_object *function, struct function_samples *table);
static int read_mappings(struct pdf_document *document, struct pdf_object *function, struct function_samples *table);
static int load_samples(struct pdf_document *document, struct pdf_object *function, struct function_samples *table);
static int decode_stream(struct pdf_document *document, struct pdf_object *function, const unsigned char **data, size_t *size, unsigned char **owned);
static unsigned long read_sample_bits(const unsigned char *data, size_t bit, int bits);
static void free_samples(struct function_samples *table);
static void release_cache(struct pdf_function_cache *cache);

/*
 * Runs a calculator function's program at its inputs, taking its steps from
 * the page's allowance.
 *
 * Reports ENOTSUP when the allowance is spent, and what reading or running
 * the program reports otherwise.
 */
int
pdf_function_program(
	struct pdf_document *document,
	struct pdf_object *function,
	const double *inputs,
	int input_count,
	double *output,
	int outputs)
{
	const struct function_entry *entry;
	size_t steps;
	int error;

	/* Finds the function's program, reading it the first time. */
	error = get_entry(document, function, FUNCTION_PROGRAM, &entry);
	if (error != 0)
		return error;

	/* Takes the run's steps from the allowance before running them. */
	steps = pdf_calculator_steps(entry->calculator);
	error = pdf_function_spend(document, steps);
	if (error != 0)
		return error;

	/* Runs the program. */
	error = pdf_calculator_run(entry->calculator, inputs, input_count, output, outputs);
	if (error != 0)
		return error;

	/* Succeeded: output holds the program's values. */
	return 0;
}

/*
 * Evaluates a table of samples at its inputs (ISO 32000-1 §7.10.2): the
 * samples at the corners of the cell that holds the inputs, each weighted by
 * how near the inputs are to it, then mapped by /Decode and kept inside
 * /Range.  The evaluation's corners are taken from the page's allowance.
 *
 * Reports ENOTSUP when the allowance is spent or the table is too large,
 * PDF_EFORMAT when the table is broken or does not have the inputs and
 * outputs asked for, and what reading it reports otherwise.
 */
int
pdf_function_samples(
	struct pdf_document *document,
	struct pdf_object *function,
	const double *inputs,
	int input_count,
	double *output,
	int outputs)
{
	const struct function_entry *entry;
	const struct function_samples *table;
	size_t low[FUNCTION_INPUTS_MAX];
	size_t high[FUNCTION_INPUTS_MAX];
	double fraction[FUNCTION_INPUTS_MAX];
	double sum[FUNCTION_OUTPUTS_MAX];
	double position;
	double largest;
	double whole;
	double weight;
	double maximum;
	unsigned long sample;
	size_t corners;
	size_t corner;
	size_t number;
	size_t stride;
	size_t bit;
	int axis;
	int index;
	int error;

	/* Finds the function's table, reading it the first time. */
	error = get_entry(document, function, FUNCTION_SAMPLES, &entry);
	if (error != 0)
		return error;
	table = entry->samples;

	/* The table must have the inputs given, and at least the outputs asked for. */
	if (table->inputs != input_count)
		return PDF_EFORMAT;
	if (outputs > table->outputs || outputs > FUNCTION_OUTPUTS_MAX)
		return PDF_EFORMAT;

	/* Takes the evaluation's corners from the allowance before visiting them. */
	corners = (size_t)1 << table->inputs;
	error = pdf_function_spend(document, corners * (size_t)(table->inputs + outputs));
	if (error != 0)
		return error;

	/* Finds the cell that holds the inputs, and where they are in it. */
	for (axis = 0; axis < table->inputs; axis++) {
		/* The input mapped from its domain onto the axis's samples by /Encode. */
		position = table->encode[2 * axis];
		if (table->domain[2 * axis + 1] != table->domain[2 * axis])
			position += (inputs[axis] - table->domain[2 * axis]) * (table->encode[2 * axis + 1] - table->encode[2 * axis]) / (table->domain[2 * axis + 1] - table->domain[2 * axis]);

		/* A position outside the samples (or not a number) is brought to an end of them. */
		largest = (double)(table->size[axis] - 1);
		if (!(position >= 0.0))
			position = 0.0;
		if (position > largest)
			position = largest;

		/* The samples on each side of it; the one above counts only between two. */
		whole = floor(position);
		low[axis] = (size_t)whole;
		fraction[axis] = position - whole;
		high[axis] = low[axis];
		if (fraction[axis] != 0.0)
			high[axis] = low[axis] + 1;
	}

	/* Adds up the samples at the cell's corners, each by its weight. */
	for (index = 0; index < FUNCTION_OUTPUTS_MAX; index++)
		sum[index] = 0.0;
	for (corner = 0; corner < corners; corner++) {
		/* The corner's weight and its position in the table, the first input moving fastest. */
		weight = 1.0;
		number = 0;
		stride = 1;
		for (axis = 0; axis < table->inputs; axis++) {
			if ((corner & ((size_t)1 << axis)) != 0) {
				weight *= fraction[axis];
				number += high[axis] * stride;
			} else {
				weight *= 1.0 - fraction[axis];
				number += low[axis] * stride;
			}

			/* A step on the next axis passes all of this one's samples. */
			stride *= table->size[axis];
		}

		/* A corner of no weight is not read. */
		if (weight == 0.0)
			continue;

		/* The corner's sample of each output asked for. */
		for (index = 0; index < outputs; index++) {
			bit = (number * (size_t)table->outputs + (size_t)index) * (size_t)table->bits;
			sample = read_sample_bits(table->data, bit, table->bits);
			sum[index] += weight * (double)sample;
		}
	}

	/* Maps each sum by its /Decode pair and keeps it inside its /Range pair. */
	maximum = pow(2.0, (double)table->bits) - 1.0;
	for (index = 0; index < outputs; index++) {
		output[index] = table->decode[2 * index] + sum[index] * (table->decode[2 * index + 1] - table->decode[2 * index]) / maximum;
		if (output[index] < table->range[2 * index])
			output[index] = table->range[2 * index];
		if (output[index] > table->range[2 * index + 1])
			output[index] = table->range[2 * index + 1];
	}

	/* Succeeded: output holds the values. */
	return 0;
}

/*
 * Takes an amount of computing from the page's allowance.
 *
 * Reports ENOTSUP, and leaves nothing of the allowance, when it holds less
 * than the amount.
 */
int
pdf_function_spend(
	struct pdf_document *document,
	size_t amount)
{
	struct pdf_function_cache *cache;
	int error;

	/* Finds the document's functions, which hold the allowance. */
	error = get_cache(document, &cache);
	if (error != 0)
		return error;

	/* An allowance too small for the amount is spent whole. */
	if (cache->work < amount) {
		cache->work = 0;
		return ENOTSUP;
	}

	/* Succeeded: the amount is taken. */
	cache->work -= amount;
	return 0;
}

/*
 * Starts a page's allowance of computing anew.
 */
void
pdf_function_start_page(
	struct pdf_document *document)
{
	struct pdf_function_cache *cache;

	/* A document that has evaluated no function still has all of it. */
	cache = pdf_reader_function_cache(document);
	if (cache == NULL)
		return;

	/* The page has the whole allowance. */
	cache->work = PDF_FUNCTION_WORK_MAX;
}

/* Gives the document's functions, making them the first time. */
static int
get_cache(
	struct pdf_document *document,
	struct pdf_function_cache **cache)
{
	struct pdf_function_cache *created;

	/* The document's, when it has them. */
	*cache = pdf_reader_function_cache(document);
	if (*cache != NULL)
		return 0;

	/* Makes them empty, with a page's whole allowance. */
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->work = PDF_FUNCTION_WORK_MAX;

	/* The document frees them when it is closed. */
	pdf_reader_set_function_cache(document, created, release_cache);

	/* Succeeded: cache is the document's functions. */
	*cache = created;
	return 0;
}

/*
 * Finds a function's entry, reading its stream as a program or a table when
 * the document does not keep it.  A stream that cannot be read is kept with
 * its error, so that it is not decoded again for each colour.
 *
 * The entry given is good until the next call.
 */
static int
get_entry(
	struct pdf_document *document,
	struct pdf_object *function,
	enum function_kind kind,
	const struct function_entry **entry)
{
	struct pdf_function_cache *cache;
	struct function_entry *slot;
	struct pdf_calculator *calculator;
	struct function_samples *samples;
	size_t index;
	int error;

	/* Finds the document's functions. */
	error = get_cache(document, &cache);
	if (error != 0)
		return error;

	/* A function already read answers as it did then. */
	for (index = 0; index < FUNCTION_CACHE_ENTRIES; index++) {
		slot = &cache->entries[index];
		if (slot->object != function)
			continue;
		if (slot->kind != kind)
			return PDF_EFORMAT;
		if (slot->error != 0)
			return slot->error;

		/* Succeeded: what the stream holds was kept. */
		*entry = slot;
		return 0;
	}

	/* Nothing more is decoded once the page's allowance is spent. */
	if (cache->work == 0)
		return ENOTSUP;

	/* Only a stream holds a program or samples. */
	if (function->type != PDF_OBJECT_STREAM)
		return PDF_EFORMAT;

	/* Reads the stream as the kind of function asked for. */
	calculator = NULL;
	samples = NULL;
	if (kind == FUNCTION_PROGRAM) {
		error = read_program(document, function, &calculator);
	} else {
		error = read_samples(document, function, &samples);
	}

	/* Being out of memory, or out of the page's allowance, says nothing about the function. */
	if (error == ENOMEM)
		return error;
	if (error == ENOTSUP && cache->work == 0)
		return error;

	/* Takes the oldest entry's place with what was read. */
	slot = &cache->entries[cache->next];
	pdf_calculator_free(slot->calculator);
	free_samples(slot->samples);
	slot->object = function;
	slot->kind = kind;
	slot->error = error;
	slot->calculator = calculator;
	slot->samples = samples;
	cache->next = (cache->next + 1) % FUNCTION_CACHE_ENTRIES;

	/* Reports why there is nothing to evaluate. */
	if (error != 0)
		return error;

	/* Succeeded: the stream was read and kept. */
	*entry = slot;
	return 0;
}

/* Reads a calculator function's program from its stream. */
static int
read_program(
	struct pdf_document *document,
	struct pdf_object *function,
	struct pdf_calculator **calculator)
{
	const unsigned char *data;
	unsigned char *owned;
	size_t size;
	int error;

	/* Decodes the stream. */
	error = decode_stream(document, function, &data, &size, &owned);
	if (error != 0)
		return error;

	/* Reads the program, which keeps nothing of the decoded bytes. */
	error = pdf_calculator_read(data, size, calculator);
	free(owned);
	if (error != 0)
		return error;

	/* Succeeded: calculator is the program. */
	return 0;
}

/* Reads a table of samples (ISO 32000-1 §7.10.2); /Order is not read, the table is interpolated linearly. */
static int
read_samples(
	struct pdf_document *document,
	struct pdf_object *function,
	struct function_samples **samples)
{
	struct function_samples *table;
	int error;

	/* Makes the table empty. */
	table = calloc(1, sizeof(*table));
	if (table == NULL)
		return ENOMEM;

	/* Reads the function into it; a table that cannot be read goes. */
	error = fill_samples(document, function, table);
	if (error != 0) {
		free_samples(table);
		return error;
	}

	/* Succeeded: samples is the table. */
	*samples = table;
	return 0;
}

/* Reads a table's shape, then its mappings, then its samples. */
static int
fill_samples(
	struct pdf_document *document,
	struct pdf_object *function,
	struct function_samples *table)
{
	int error;

	/* The shape, which bounds the bytes of samples before any is decoded. */
	error = read_shape(document, function, table);
	if (error != 0)
		return error;

	/* How the inputs and outputs are mapped. */
	error = read_mappings(document, function, table);
	if (error != 0)
		return error;

	/* The samples themselves. */
	error = load_samples(document, function, table);
	if (error != 0)
		return error;

	/* Succeeded: the table can be evaluated. */
	return 0;
}

/*
 * Reads the shape of a table from /Size, /Range and /BitsPerSample, and
 * sets data_size to the bytes of samples it needs.
 */
static int
read_shape(
	struct pdf_document *document,
	struct pdf_object *function,
	struct function_samples *table)
{
	struct pdf_object *size_object;
	struct pdf_object *range_object;
	struct pdf_object *bits_object;
	double sizes[FUNCTION_INPUTS_MAX];
	double whole;
	size_t positions;
	size_t needed;
	size_t count;
	size_t index;
	long bits;
	int error;

	/* /Size has one number for each input; more inputs than are read are not supported. */
	error = pdf_reader_resolve_key(document, function, "Size", &size_object);
	if (error != 0)
		return error;
	if (size_object->type != PDF_OBJECT_ARRAY || size_object->count == 0)
		return PDF_EFORMAT;
	if (size_object->count > FUNCTION_INPUTS_MAX)
		return ENOTSUP;
	count = size_object->count;
	error = pdf_function_numbers(document, size_object, sizes, count);
	if (error != 0)
		return error;

	/* Each is a whole number of samples, one at least; their product is the table's positions. */
	positions = 1;
	for (index = 0; index < count; index++) {
		whole = floor(sizes[index]);
		if (sizes[index] < 1.0 || sizes[index] != whole)
			return PDF_EFORMAT;

		/* One axis longer than a whole table may be is refused while it is still a double, so the conversion is defined. */
		if (sizes[index] > (double)FUNCTION_POSITIONS_MAX)
			return ENOTSUP;
		table->size[index] = (size_t)sizes[index];
		if (positions > FUNCTION_POSITIONS_MAX / table->size[index])
			return ENOTSUP;
		positions *= table->size[index];
	}

	/* One input for each axis. */
	table->inputs = (int)count;

	/* /Range has two numbers for each output, and so tells how many numbers each position holds. */
	error = pdf_reader_resolve_key(document, function, "Range", &range_object);
	if (error != 0)
		return error;
	if (range_object->type != PDF_OBJECT_ARRAY)
		return PDF_EFORMAT;
	count = range_object->count / 2;
	if (count < 1 || count > FUNCTION_WIDTH_MAX)
		return PDF_EFORMAT;
	table->outputs = (int)count;

	/* The bits of each sample. */
	error = pdf_reader_resolve_key(document, function, "BitsPerSample", &bits_object);
	if (error != 0)
		return error;
	if (bits_object->type != PDF_OBJECT_INTEGER)
		return PDF_EFORMAT;
	bits = bits_object->integer;
	if (bits != 1 &&
	    bits != 2 &&
	    bits != 4 &&
	    bits != 8 &&
	    bits != 12 &&
	    bits != 16 &&
	    bits != 24 &&
	    bits != 32)
		return PDF_EFORMAT;
	table->bits = (int)bits;

	/* The bytes the samples take, at most 2^20 positions of 32 numbers of 32 bits. */
	needed = (positions * (size_t)table->outputs * (size_t)table->bits + 7) / 8;
	if (needed > FUNCTION_SAMPLES_MAX)
		return ENOTSUP;
	table->data_size = needed;

	/* Succeeded: the shape is read. */
	return 0;
}

/*
 * Reads how a table's inputs and outputs are mapped: /Domain and /Range,
 * then /Encode and /Decode, which keep their defaults when they are short
 * or broken.  The shape must have been read.
 */
static int
read_mappings(
	struct pdf_document *document,
	struct pdf_object *function,
	struct function_samples *table)
{
	struct pdf_object *domain_object;
	struct pdf_object *range_object;
	struct pdf_object *encode_object;
	struct pdf_object *decode_object;
	double encode[2 * FUNCTION_INPUTS_MAX];
	double decode[2 * FUNCTION_OUTPUTS_MAX];
	size_t inputs;
	size_t kept;
	size_t index;
	int error;

	/* Two numbers for each input, and for each of the outputs that are kept. */
	inputs = (size_t)table->inputs;
	kept = (size_t)table->outputs;
	if (kept > FUNCTION_OUTPUTS_MAX)
		kept = FUNCTION_OUTPUTS_MAX;

	/* The domain of the inputs. */
	error = pdf_reader_resolve_key(document, function, "Domain", &domain_object);
	if (error != 0)
		return error;
	error = pdf_function_numbers(document, domain_object, table->domain, 2 * inputs);
	if (error != 0)
		return error;

	/* The range of the outputs. */
	error = pdf_reader_resolve_key(document, function, "Range", &range_object);
	if (error != 0)
		return error;
	error = pdf_function_numbers(document, range_object, table->range, 2 * kept);
	if (error != 0)
		return error;

	/* By default each input covers all of its axis's samples. */
	for (index = 0; index < inputs; index++) {
		table->encode[2 * index] = 0.0;
		table->encode[2 * index + 1] = (double)(table->size[index] - 1);
	}

	/* /Encode says otherwise when it holds all its numbers. */
	error = pdf_reader_resolve_key(document, function, "Encode", &encode_object);
	if (error == 0)
		error = pdf_function_numbers(document, encode_object, encode, 2 * inputs);
	if (error == ENOMEM)
		return error;
	if (error == 0)
		memcpy(table->encode, encode, 2 * inputs * sizeof(encode[0]));

	/* The samples are decoded into the range unless /Decode holds all its numbers. */
	memcpy(table->decode, table->range, sizeof(table->decode));
	error = pdf_reader_resolve_key(document, function, "Decode", &decode_object);
	if (error == 0)
		error = pdf_function_numbers(document, decode_object, decode, 2 * kept);
	if (error == ENOMEM)
		return error;
	if (error == 0)
		memcpy(table->decode, decode, 2 * kept * sizeof(decode[0]));

	/* Succeeded: the mappings are read. */
	return 0;
}

/* Decodes a table's stream and keeps the bytes of samples its shape needs. */
static int
load_samples(
	struct pdf_document *document,
	struct pdf_object *function,
	struct function_samples *table)
{
	const unsigned char *data;
	unsigned char *owned;
	size_t size;
	int error;

	/* Decodes the stream. */
	error = decode_stream(document, function, &data, &size, &owned);
	if (error != 0)
		return error;

	/* The stream must hold every sample. */
	if (size < table->data_size) {
		free(owned);
		return PDF_EFORMAT;
	}

	/* Keeps only those bytes, so that a large stream is not held. */
	table->data = malloc(table->data_size);
	if (table->data == NULL) {
		free(owned);
		return ENOMEM;
	}
	memcpy(table->data, data, table->data_size);
	free(owned);

	/* Succeeded: the table holds its samples. */
	return 0;
}

/*
 * Decodes a function's stream and takes the decoding from the page's
 * allowance: the decoded bytes, or the stream's own when it cannot be
 * decoded, so that broken functions met in turn are bounded too.
 *
 * Reports ENOTSUP when the allowance does not hold that, and what decoding
 * reports otherwise.
 */
static int
decode_stream(
	struct pdf_document *document,
	struct pdf_object *function,
	const unsigned char **data,
	size_t *size,
	unsigned char **owned)
{
	int decode_error;
	int error;
	int dct;

	/* Decodes the stream. */
	decode_error = pdf_filter_decode(document, function, 0, data, size, owned, &dct);
	if (decode_error == ENOMEM)
		return decode_error;

	/* A stream that cannot be decoded costs its bytes as they are. */
	if (decode_error != 0) {
		error = pdf_function_spend(document, function->data_length / 8 + 1);
		if (error != 0)
			return error;

		/* Reports why the stream has no bytes. */
		return decode_error;
	}

	/* Takes the decoded bytes from the allowance. */
	error = pdf_function_spend(document, *size / 8 + 1);
	if (error != 0) {
		free(*owned);
		return error;
	}

	/* Succeeded: data holds the decoded bytes, and owned what the caller frees. */
	return 0;
}

/* Reads one sample's bits from a table, the high one first. */
static unsigned long
read_sample_bits(
	const unsigned char *data,
	size_t bit,
	int bits)
{
	unsigned long sample;
	size_t position;
	int step;

	/* Takes the bits one at a time. */
	sample = 0;
	for (step = 0; step < bits; step++) {
		position = bit + (size_t)step;
		sample = (sample << 1) | ((data[position / 8] >> (7 - position % 8)) & 1U);
	}

	/* Succeeded: the sample's value. */
	return sample;
}

/* Frees a table of samples, if there is one. */
static void
free_samples(
	struct function_samples *table)
{
	/* Nothing to free. */
	if (table == NULL)
		return;

	/* The samples, then the table itself. */
	free(table->data);
	free(table);
}

/* Frees a document's functions. */
static void
release_cache(
	struct pdf_function_cache *cache)
{
	size_t index;

	/* What each entry kept. */
	for (index = 0; index < FUNCTION_CACHE_ENTRIES; index++) {
		pdf_calculator_free(cache->entries[index].calculator);
		free_samples(cache->entries[index].samples);
	}

	/* The functions themselves. */
	free(cache);
}
