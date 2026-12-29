/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the words and of their costs, read from the file ja.model.
 *
 * The file is a header of 128 bytes and ten parts (version 1) or fourteen
 * parts (version 2) that follow it in a fixed order, each padded with zeros
 * to a multiple of four bytes; every number in it is little endian.  The
 * first ten parts hold a trie of the readings, the (word, reading) pairs of
 * each node, the words with their classes and costs, the writings, the kind
 * of each class, the costs of one class after another, and, for each word,
 * the words that follow it often enough to have a cost of their own.
 * Version 2 appends four parts for costs across a particle: the listed
 * particle word numbers in ascending order, the sorted (word before,
 * particle index) keys, where each key's followers begin, and the
 * (word after, cost) pairs; their counts and positions lie in bytes 96 to
 * 123 of the header (bytes 124 to 127 are zero).
 *
 * The file is mapped read-only, or read whole into memory where it cannot
 * be mapped.  Opening checks the header and where the parts lie.  The
 * numbers inside the parts are checked where they are used, so that a
 * damaged file answers "nothing" (or the unknown word's class) and is never
 * read outside its bytes.
 *
 * Whoever replaces the file writes the new table under another name and
 * renames it into place.  A file that is open must never be made shorter:
 * a mapped page past its new end raises SIGBUS.  The lookups may be called
 * from several threads at once; ja_model_open and ja_model_close must not
 * run at the same time as any other call on the same model.
 */

#include "ja.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* The bytes a table begins with, how many they are, and the versions of the format read. */
#define MODEL_MAGIC		"ZJAMODEL"
#define MODEL_MAGIC_SIZE	8U
#define MODEL_VERSION_1		1U
#define MODEL_VERSION_2		2U

/* The header's size, and where its fields lie: the version, the file's size, the header's size, the six counts, the ten part positions, the end of the noun classes, and the version 2 counts and part positions. */
#define MODEL_HEADER_SIZE	128U
#define MODEL_VERSION_AT	8U
#define MODEL_FILE_SIZE_AT	12U
#define MODEL_HEADER_SIZE_AT	16U
#define MODEL_COUNTS_AT		24U
#define MODEL_PARTS_AT		48U
#define MODEL_NOUN_END_AT	92U
#define MODEL_ACROSS_COUNTS_AT	96U
#define MODEL_ACROSS_PARTS_AT	108U

/* The number of parts after the header in version 1, and the extra parts version 2 appends. */
#define MODEL_PARTS		10U
#define MODEL_ACROSS_PARTS	4U

/* The most particles a version 2 table may list for costs across them. */
#define MODEL_PARTICLE_MAX	16U

/* The counts of nodes, pairs, words and word pairs are below this; the bytes of writings are at most this. */
#define MODEL_COUNT_LIMIT	0x1000000U

/* The fewest classes (the fixed ones) and the most. */
#define MODEL_CLASS_MIN		5U
#define MODEL_CLASS_MAX		1024U

/* The largest table read. */
#define MODEL_FILE_MAX		(32UL * 1024UL * 1024UL)

/* A reading cost and a word pair's cost are kept in steps of this. */
#define MODEL_COST_STEP		16U

/* The writing of a word that has none of its own: the reading as it is, or in katakana. */
#define MODEL_SURFACE_READING	0x000U
#define MODEL_SURFACE_KATAKANA	0x100U

/* The kind of the unknown word's class (a word that stands by itself), and the highest kind there is. */
#define MODEL_KIND_INDEPENDENT	1U
#define MODEL_KIND_LAST		7U

/* The smallest page of the machines the system runs on; a larger page is read more than once, which costs little. */
#define MODEL_PAGE_SIZE		4096U

/* The hiragana the trie reads (ぁ to ゖ) are labelled from this; the long mark ー has a label of its own. */
#define MODEL_KANA_BASE		0x3040U
#define MODEL_KANA_FIRST	0x3041U
#define MODEL_KANA_LAST		0x3096U
#define MODEL_LONG_MARK		0x30fcU
#define MODEL_LONG_MARK_LABEL	0x57U

static int model_load(const char *path, struct ja_model *model);
static int model_read_whole(int descriptor, struct ja_model *model);
static int model_check(struct ja_model *model);
static uint32_t model_read(const struct ja_model *model, size_t position, unsigned int width);

/*
 * Opens a table of words.
 *
 * Returns 0; ENOENT when the file does not exist; EINVAL when it is not a
 * table of this version, its header does not describe its bytes or it is
 * over a limit; ENOMEM; another errno when it cannot be read.  On failure
 * the model is left closed.  The model handed in is a closed one or one not
 * yet initialized: an open one would be lost.
 */
int
ja_model_open(
	struct ja_model *model,
	const char *path)
{
	struct ja_model opened;
	int error;

	/* The caller's model is closed until everything has succeeded. */
	memset(model, 0, sizeof(*model));
	memset(&opened, 0, sizeof(opened));

	/* Brings the file's bytes into memory. */
	error = model_load(path, &opened);
	if (error != 0)
		return error;

	/* Reads the header and finds the parts. */
	error = model_check(&opened);
	if (error != 0) {
		ja_model_close(&opened);
		return error;
	}

	/* Succeeded: the caller now holds the open table. */
	*model = opened;
	return 0;
}

/*
 * Closes a table and leaves the model zeroed; a closed one stays closed.
 */
void
ja_model_close(
	struct ja_model *model)
{
	void *bytes;

	/* Gives the bytes back the way they were obtained; the table was only ever read. */
	bytes = (void *)model->bytes;
	if (model->mapped) {
		munmap(bytes, model->size);
	} else {
		free(bytes);
	}

	/* A zeroed model has no nodes and no words, so every lookup in it finds nothing. */
	memset(model, 0, sizeof(*model));
}

/*
 * Reads one byte of every page of an open table, so that the lookups that
 * follow do not wait for its file.  It is meant for a thread of its own
 * right after opening, and does nothing to a closed table.
 */
void
ja_model_touch(
	const struct ja_model *model)
{
	const volatile unsigned char *bytes;
	size_t at;
	unsigned char byte;

	/* Reads through a volatile pointer, so that the reads stay although nobody uses the values. */
	bytes = model->bytes;
	for (at = 0; at < model->size; at += MODEL_PAGE_SIZE) {
		byte = bytes[at];
		(void)byte;
	}
}

/*
 * Goes from a node of the trie to its child for one kana.
 *
 * The root is node 0.  Returns false, leaving *node as it was, when the
 * node has no child for the code, when the code is not a kana the trie
 * reads, or when the table's numbers for the node are not usable.
 */
bool
ja_model_step(
	const struct ja_model *model,
	uint32_t *node,
	uint32_t code)
{
	uint32_t label;
	uint32_t parent;
	uint32_t first;
	uint32_t end;
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* Turns the kana into the label the trie writes it with. */
	if (code >= MODEL_KANA_FIRST && code <= MODEL_KANA_LAST) {
		label = code - MODEL_KANA_BASE;
	} else if (code == MODEL_LONG_MARK) {
		label = MODEL_LONG_MARK_LABEL;
	} else {
		return false;
	}

	/* Refuses a node the table does not have. */
	parent = *node;
	if (parent >= model->node_count)
		return false;

	/* The node's children are numbered from its entry up to the next node's. */
	first = model_read(model, model->child_offset + (size_t)parent * 4U, 4U);
	end = model_read(model, model->child_offset + (size_t)parent * 4U + 4U, 4U);

	/* Refuses a range that runs backwards or past the last node. */
	if (first > end || end > model->node_count)
		return false;

	/* Finds the first child whose label is not below the one wanted; the children are in the order of their labels. */
	low = first;
	high = end;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (model->bytes[model->label_offset + (size_t)middle] < label) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* Every child's label is below the one wanted. */
	if (low >= end)
		return false;

	/* The child found has a higher label, so the node has none with this one. */
	if (model->bytes[model->label_offset + (size_t)low] != label)
		return false;

	/* A child numbered at or before its parent would let a walk go round for ever. */
	if (low <= parent)
		return false;

	/* Succeeded: the walk is at the child. */
	*node = low;
	return true;
}

/*
 * Gives the range of a node's (word, reading) pairs, from *first up to but
 * not including *end; the range is empty when the node has none.  Both are
 * 0 when the node or its numbers are not usable.
 */
void
ja_model_pairs(
	const struct ja_model *model,
	uint32_t node,
	uint32_t *first,
	uint32_t *end)
{
	uint32_t low;
	uint32_t high;

	/* The range stays empty unless the table gives a usable one. */
	*first = 0;
	*end = 0;

	/* Refuses a node the table does not have. */
	if (node >= model->node_count)
		return;

	/* The node's pairs are numbered from its entry up to the next node's. */
	low = model_read(model, model->node_pair_offset + (size_t)node * 4U, 4U);
	high = model_read(model, model->node_pair_offset + (size_t)node * 4U + 4U, 4U);

	/* Refuses a range that runs backwards or past the last pair. */
	if (low > high || high > model->pair_count)
		return;

	/* Succeeded: the node's pairs. */
	*first = low;
	*end = high;
}

/*
 * Gives the word of one (word, reading) pair.
 *
 * Returns false, leaving *word as it was, when the pair, its word or the
 * word's writing is not in the table, or the word cannot be written.  The
 * writing is given as it is in the table; whether it is UTF-8 is for the
 * one who shows it to check.
 */
bool
ja_model_word(
	const struct ja_model *model,
	uint32_t pair,
	struct ja_model_word *word)
{
	enum ja_model_surface form;
	const char *surface;
	size_t record;
	uint32_t entry;
	uint32_t lexeme;
	uint32_t writing;
	uint32_t start;
	uint32_t length;
	uint32_t word_class;

	/* Refuses a pair the table does not have. */
	if (pair >= model->pair_count)
		return false;

	/* A pair is the word's number over its reading cost. */
	entry = model_read(model, model->pair_offset + (size_t)pair * 4U, 4U);
	lexeme = entry >> 8;

	/* Refuses a word the table does not have. */
	if (lexeme >= model->lexeme_count)
		return false;

	/* A word's record is its writing (a position over a length), its class and its cost. */
	record = model->lexeme_offset + (size_t)lexeme * 8U;
	writing = model_read(model, record, 4U);
	word_class = model_read(model, record + 4U, 2U);
	start = writing >> 8;
	length = writing & 0xffU;

	/* A damaged record may name a class the table does not have; the word is then of the unknown word's class. */
	if (word_class >= model->class_count)
		word_class = JA_MODEL_CLASS_UNKNOWN;

	/* A length of 0 marks a word written from its reading, or one with no writing at all. */
	surface = NULL;
	if (length != 0U) {
		/* Refuses a writing that runs past the writings' end. */
		if (start + length > model->string_size)
			return false;

		form = JA_MODEL_TEXT;
		surface = (const char *)model->bytes + model->string_offset + start;
	} else if (writing == MODEL_SURFACE_READING) {
		form = JA_MODEL_READING;
	} else if (writing == MODEL_SURFACE_KATAKANA) {
		form = JA_MODEL_KATAKANA;
	} else {
		return false;
	}

	/* Succeeded: the word of the pair. */
	word->lexeme = lexeme;
	word->word_class = word_class;
	word->reading_cost = (entry & 0xffU) * MODEL_COST_STEP;
	word->form = form;
	word->surface = surface;
	word->surface_length = length;
	return true;
}

/*
 * Gives a word's class; a number outside the table stands for the unknown
 * word.
 */
uint32_t
ja_model_lexeme_class(
	const struct ja_model *model,
	uint32_t lexeme)
{
	uint32_t number;
	uint32_t word_class;

	/* Takes the unknown word's number for one the table does not have. */
	number = lexeme;
	if (number >= model->lexeme_count)
		number = JA_MODEL_WORD_UNKNOWN;

	/* A table without even the unknown word has no class to read. */
	if (number >= model->lexeme_count)
		return JA_MODEL_CLASS_UNKNOWN;

	/* The class follows the writing in the word's record. */
	word_class = model_read(model, model->lexeme_offset + (size_t)number * 8U + 4U, 2U);

	/* A damaged record may name a class the table does not have. */
	if (word_class >= model->class_count)
		return JA_MODEL_CLASS_UNKNOWN;

	/* The word's class. */
	return word_class;
}

/*
 * Gives what a word costs by itself; a number outside the table stands for
 * the unknown word.
 */
uint32_t
ja_model_lexeme_cost(
	const struct ja_model *model,
	uint32_t lexeme)
{
	uint32_t number;
	uint32_t cost;

	/* Takes the unknown word's number for one the table does not have. */
	number = lexeme;
	if (number >= model->lexeme_count)
		number = JA_MODEL_WORD_UNKNOWN;

	/* A table without even the unknown word has no cost to read. */
	if (number >= model->lexeme_count)
		return 0;

	/* The cost is the last field of the word's record. */
	cost = model_read(model, model->lexeme_offset + (size_t)number * 8U + 6U, 2U);

	/* The word's cost. */
	return cost;
}

/*
 * Gives the kind of a class (0 to 7: the ends of a sentence, standing by
 * itself, prefix, suffix and so on); a number outside the table stands for
 * the unknown word's class, and a kind over 7 for standing by itself.
 */
uint32_t
ja_model_class_kind(
	const struct ja_model *model,
	uint32_t word_class)
{
	uint32_t number;
	uint32_t kind;

	/* Takes the unknown word's class for one the table does not have. */
	number = word_class;
	if (number >= model->class_count)
		number = JA_MODEL_CLASS_UNKNOWN;

	/* A closed table has no kinds to read. */
	if (number >= model->class_count)
		return MODEL_KIND_INDEPENDENT;

	/* The class's kind, one byte each. */
	kind = model->bytes[model->class_kind_offset + (size_t)number];

	/* A damaged table may hold a byte that is no kind. */
	if (kind > MODEL_KIND_LAST)
		return MODEL_KIND_INDEPENDENT;

	/* The class's kind. */
	return kind;
}

/*
 * Says whether a class is a noun's: one of the classes from the common
 * noun's up to the end the table gives.  A number outside the table and a
 * closed table have no nouns.
 */
bool
ja_model_class_is_noun(
	const struct ja_model *model,
	uint32_t word_class)
{
	/* The classes before the common noun's are fixed ones that are not nouns. */
	if (word_class < JA_MODEL_CLASS_NOUN)
		return false;

	/* The nouns end at the table's number, which is inside the table and is 0 in a closed one. */
	if (word_class >= model->noun_end)
		return false;

	/* A noun. */
	return true;
}

/*
 * Gives how many classes the table has, so that a caller can make an array
 * with a place for each; a closed table has none.
 */
uint32_t
ja_model_class_count(
	const struct ja_model *model)
{
	/* The number from the header, 0 in a closed table. */
	return model->class_count;
}

/*
 * Gives how many words the table has, numbered from 0, so that a caller can
 * look at every one; a closed table has none.
 */
uint32_t
ja_model_lexeme_count(
	const struct ja_model *model)
{
	/* The number from the header, 0 in a closed table. */
	return model->lexeme_count;
}

/*
 * Gives what it costs for a word of one class to follow a word of another;
 * a number outside the table stands for the unknown word's class.
 */
uint32_t
ja_model_connect_class(
	const struct ja_model *model,
	uint32_t left_class,
	uint32_t right_class)
{
	size_t index;
	uint32_t left;
	uint32_t right;
	uint32_t cost;

	/* Takes the unknown word's class for a left class the table does not have. */
	left = left_class;
	if (left >= model->class_count)
		left = JA_MODEL_CLASS_UNKNOWN;

	/* The same for the right class. */
	right = right_class;
	if (right >= model->class_count)
		right = JA_MODEL_CLASS_UNKNOWN;

	/* A closed table has no costs to read. */
	if (left >= model->class_count || right >= model->class_count)
		return 0;

	/* The costs are a square table, one row for each class on the left. */
	index = (size_t)left * model->class_count + right;
	cost = model_read(model, model->connect_offset + index * 2U, 2U);

	/* The cost of the two classes. */
	return cost;
}

/*
 * Gives what it costs for one word to follow another: the cost of their
 * classes and of the right word by itself, or the cost the table keeps for
 * the two words when that is lower.  A number outside the table stands for
 * the unknown word; the end of a sentence is word 0.
 */
uint32_t
ja_model_connect(
	const struct ja_model *model,
	uint32_t left,
	uint32_t right)
{
	uint32_t left_word;
	uint32_t right_word;
	uint32_t left_class;
	uint32_t right_class;
	uint32_t cost;
	uint32_t word_cost;
	uint32_t pair_cost;
	uint32_t first;
	uint32_t end;
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	uint32_t entry;

	/* Takes the unknown word for a left number the table does not have. */
	left_word = left;
	if (left_word >= model->lexeme_count)
		left_word = JA_MODEL_WORD_UNKNOWN;

	/* The same for the right word. */
	right_word = right;
	if (right_word >= model->lexeme_count)
		right_word = JA_MODEL_WORD_UNKNOWN;

	/* Prices the two words by their classes and the right word by itself. */
	left_class = ja_model_lexeme_class(model, left_word);
	right_class = ja_model_lexeme_class(model, right_word);
	cost = ja_model_connect_class(model, left_class, right_class);
	word_cost = ja_model_lexeme_cost(model, right_word);
	cost += word_cost;

	/* Looks for the right word among the left word's followers, which are in the order of their numbers. */
	ja_model_row(model, left_word, &first, &end);
	low = first;
	high = end;
	while (low < high) {
		middle = low + (high - low) / 2U;
		entry = model_read(model, model->bigram_offset + (size_t)middle * 4U, 4U);
		if ((entry >> 8) < right_word) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* The right word is past every follower, so the two have no cost of their own. */
	if (low >= end)
		return cost;

	/* Reads the follower found, which may be a later word. */
	entry = model_read(model, model->bigram_offset + (size_t)low * 4U, 4U);
	if ((entry >> 8) != right_word)
		return cost;

	/* The words' own cost is used only when it is the lower one. */
	pair_cost = (entry & 0xffU) * MODEL_COST_STEP;
	if (pair_cost < cost)
		return pair_cost;

	/* The cost of the classes and the word. */
	return cost;
}

/*
 * Gives the range of the words that follow a word at a cost of their own,
 * from *first up to but not including *end, to be read with
 * ja_model_follower; the range is empty when there are none.  Both are 0
 * when the word or its numbers are not usable.
 */
void
ja_model_row(
	const struct ja_model *model,
	uint32_t left,
	uint32_t *first,
	uint32_t *end)
{
	uint32_t low;
	uint32_t high;

	/* The range stays empty unless the table gives a usable one. */
	*first = 0;
	*end = 0;

	/* Refuses a word the table does not have. */
	if (left >= model->lexeme_count)
		return;

	/* The word's followers are numbered from its entry up to the next word's. */
	low = model_read(model, model->row_offset + (size_t)left * 4U, 4U);
	high = model_read(model, model->row_offset + (size_t)left * 4U + 4U, 4U);

	/* Refuses a range that runs backwards or past the last word pair. */
	if (low > high || high > model->bigram_count)
		return;

	/* Succeeded: the word's followers. */
	*first = low;
	*end = high;
}

/*
 * Gives one entry of a range of followers: the word that follows and what
 * it costs there.
 *
 * Returns false, leaving *right and *cost as they were, when the entry or
 * its word is not in the table.
 */
bool
ja_model_follower(
	const struct ja_model *model,
	uint32_t index,
	uint32_t *right,
	uint32_t *cost)
{
	uint32_t entry;
	uint32_t number;

	/* Refuses an entry the table does not have. */
	if (index >= model->bigram_count)
		return false;

	/* An entry is the following word's number over its cost. */
	entry = model_read(model, model->bigram_offset + (size_t)index * 4U, 4U);
	number = entry >> 8;

	/* Refuses a word the table does not have. */
	if (number >= model->lexeme_count)
		return false;

	/* Succeeded: the follower and its cost. */
	*right = number;
	*cost = (entry & 0xffU) * MODEL_COST_STEP;
	return true;
}

/*
 * Says whether a word is a particle that costs are kept across, and gives
 * its place in the list.
 *
 * Returns false, leaving *index as it was, when the table is closed, is
 * version 1, or does not list the word.
 */
bool
ja_model_particle(
	const struct ja_model *model,
	uint32_t lexeme,
	uint32_t *index)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	uint32_t entry;

	/* Refuses a word outside the table and a table with no listed particles. */
	if (lexeme >= model->lexeme_count || model->particle_count == 0U)
		return false;

	/* Searches the listed particles, which are in ascending order of word number. */
	low = 0U;
	high = model->particle_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		entry = model_read(model, model->particle_offset + (size_t)middle * 4U, 4U);
		if (entry < lexeme) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* Every listed particle has a smaller number than this word. */
	if (low >= model->particle_count)
		return false;

	/* The entry found is a later word, so this word is not listed. */
	entry = model_read(model, model->particle_offset + (size_t)low * 4U, 4U);
	if (entry != lexeme)
		return false;

	/* Records the particle's place when the caller asked for it. */
	if (index != NULL)
		*index = low;

	/* Succeeded: the word is listed as a particle. */
	return true;
}

/*
 * Gives the number of the row for a word before a particle and the particle:
 * 0 when there is none, the table is closed or version 1, before is 0 or
 * outside the table, or the particle is not in the table's list.
 */
uint32_t
ja_model_across_key(
	const struct ja_model *model,
	uint32_t before,
	uint32_t particle)
{
	uint32_t particle_index;
	uint32_t target;
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	uint32_t entry;
	bool listed;

	/* Refuses sentence edge, a word outside the table, and a table with no keys. */
	if (before == 0U ||
	    before >= model->lexeme_count ||
	    model->across_key_count == 0U)
		return 0U;

	/* Finds the particle's place in the list; a word not listed has no row. */
	listed = ja_model_particle(model, particle, &particle_index);
	if (!listed)
		return 0U;

	/* Searches the keys, which are sorted by the word before over the particle's place. */
	target = (before << 4) | particle_index;
	low = 0U;
	high = model->across_key_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		entry = model_read(model, model->across_key_offset + (size_t)middle * 4U, 4U);
		if (entry < target) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* Every key in the table is below the pair wanted. */
	if (low >= model->across_key_count)
		return 0U;

	/* The key found is for a later pair, so this pair has no row. */
	entry = model_read(model, model->across_key_offset + (size_t)low * 4U, 4U);
	if (entry != target)
		return 0U;

	/* Succeeded: rows are numbered from 1 so that 0 means none. */
	return low + 1U;
}

/*
 * Gives the range of a row's followers, from *first up to but not including
 * *end, to be read with ja_model_across_follower; the range is empty for
 * row 0, a closed or version 1 table, or a row whose numbers are not usable.
 */
void
ja_model_across_row(
	const struct ja_model *model,
	uint32_t row,
	uint32_t *first,
	uint32_t *end)
{
	uint32_t entry;
	uint32_t low;
	uint32_t high;

	/* The range stays empty unless the table gives a usable one. */
	*first = 0U;
	*end = 0U;

	/* Refuses row 0 (meaning none) and any row past the table's keys. */
	if (row == 0U || row > model->across_key_count)
		return;

	/* The row's followers are numbered from its entry up to the next row's. */
	entry = row - 1U;
	low = model_read(model, model->across_row_offset + (size_t)entry * 4U, 4U);
	high = model_read(model, model->across_row_offset + (size_t)entry * 4U + 4U, 4U);

	/* Refuses a range that runs backwards or past the last across-particle pair. */
	if (low > high || high > model->across_count)
		return;

	/* Succeeded: the row's followers. */
	*first = low;
	*end = high;
}

/*
 * Gives one entry of a row of followers across a particle: the word that
 * follows and what it costs there.
 *
 * Returns false, leaving *right and *cost as they were, when the entry or
 * its word is not in the table.
 */
bool
ja_model_across_follower(
	const struct ja_model *model,
	uint32_t index,
	uint32_t *right,
	uint32_t *cost)
{
	uint32_t entry;
	uint32_t number;

	/* Refuses an entry the table does not have. */
	if (index >= model->across_count)
		return false;

	/* An entry is the following word's number over its cost. */
	entry = model_read(model, model->across_offset + (size_t)index * 4U, 4U);
	number = entry >> 8;

	/* Refuses a word the table does not have. */
	if (number >= model->lexeme_count)
		return false;

	/* Succeeded: the follower and its cost. */
	*right = number;
	*cost = (entry & 0xffU) * MODEL_COST_STEP;
	return true;
}

/*
 * Maps a table's file, or reads it whole where it cannot be mapped, and
 * sets the model's bytes, size and way of holding them.
 */
static int
model_load(
	const char *path,
	struct ja_model *model)
{
	struct stat status;
	void *map;
	int descriptor;
	int error;
	bool regular;

	/* Opens the file. */
	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		return errno;

	/* Asks what was opened and how long it is. */
	error = fstat(descriptor, &status);
	if (error != 0) {
		error = errno;
		close(descriptor);
		return error;
	}

	/* Refuses what is not a regular file. */
	regular = S_ISREG(status.st_mode);
	if (!regular) {
		close(descriptor);
		return EINVAL;
	}

	/* Refuses a file too short for a header or over the largest table. */
	if (status.st_size < (off_t)MODEL_HEADER_SIZE || status.st_size > (off_t)MODEL_FILE_MAX) {
		close(descriptor);
		return EINVAL;
	}

	/* The bytes are obtained for exactly the file's length. */
	model->size = (size_t)status.st_size;

	/* Maps the file read-only, so that a page nobody looks at is never read. */
	map = mmap(NULL, model->size, PROT_READ, MAP_PRIVATE, descriptor, 0);
	if (map != MAP_FAILED) {
		close(descriptor);
		model->bytes = map;
		model->mapped = true;
		return 0;
	}

	/* Reads the file into memory instead. */
	error = model_read_whole(descriptor, model);
	close(descriptor);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are in memory. */
	return 0;
}

/*
 * Reads the model's size of bytes from a file into memory of its own.
 */
static int
model_read_whole(
	int descriptor,
	struct ja_model *model)
{
	unsigned char *buffer;
	size_t done;
	ssize_t count;
	int error;

	/* Allocates room for the whole file. */
	buffer = malloc(model->size);
	if (buffer == NULL)
		return ENOMEM;

	/* Reads until every byte has arrived. */
	done = 0;
	while (done < model->size) {
		count = read(descriptor, buffer + done, model->size - done);
		if (count < 0) {
			/* A signal that arrived before any byte only means the read is done again. */
			if (errno == EINTR)
				continue;

			error = errno;
			free(buffer);
			return error;
		}

		/* The file became shorter while it was read. */
		if (count == 0) {
			free(buffer);
			return EINVAL;
		}

		/* The next read goes on where this one ended. */
		done += (size_t)count;
	}

	/* Succeeded: the model holds the bytes. */
	model->bytes = buffer;
	model->mapped = false;
	return 0;
}

/*
 * Checks a table's header against its bytes, and records the counts and
 * where the parts begin.  The numbers inside the parts are not looked at.
 */
static int
model_check(
	struct ja_model *model)
{
	size_t sizes[MODEL_PARTS];
	size_t across_sizes[MODEL_ACROSS_PARTS];
	uint32_t parts[MODEL_PARTS];
	uint32_t across_parts[MODEL_ACROSS_PARTS];
	size_t position;
	size_t i;
	uint32_t version;
	uint32_t file_size;
	uint32_t header_size;
	int differs;

	/* Refuses a file that does not begin as a table does. */
	differs = memcmp(model->bytes, MODEL_MAGIC, MODEL_MAGIC_SIZE);
	if (differs != 0)
		return EINVAL;

	/* Refuses another version of the format, and a header of another size. */
	version = model_read(model, MODEL_VERSION_AT, 4U);
	header_size = model_read(model, MODEL_HEADER_SIZE_AT, 4U);
	if ((version != MODEL_VERSION_1 && version != MODEL_VERSION_2) ||
	    header_size != MODEL_HEADER_SIZE)
		return EINVAL;

	/* Refuses a file cut short or with bytes after its end. */
	file_size = model_read(model, MODEL_FILE_SIZE_AT, 4U);
	if ((size_t)file_size != model->size)
		return EINVAL;

	/* Reads the six counts in the order the header has them. */
	model->node_count = model_read(model, MODEL_COUNTS_AT, 4U);
	model->pair_count = model_read(model, MODEL_COUNTS_AT + 4U, 4U);
	model->lexeme_count = model_read(model, MODEL_COUNTS_AT + 8U, 4U);
	model->class_count = model_read(model, MODEL_COUNTS_AT + 12U, 4U);
	model->bigram_count = model_read(model, MODEL_COUNTS_AT + 16U, 4U);
	model->string_size = model_read(model, MODEL_COUNTS_AT + 20U, 4U);

	/* Refuses counts over the format's limits, so that the sizes below cannot overflow. */
	if (model->node_count >= MODEL_COUNT_LIMIT ||
	    model->pair_count >= MODEL_COUNT_LIMIT ||
	    model->lexeme_count >= MODEL_COUNT_LIMIT ||
	    model->bigram_count >= MODEL_COUNT_LIMIT ||
	    model->string_size > MODEL_COUNT_LIMIT)
		return EINVAL;

	/* Refuses a table without the fixed classes, or with more than the format allows. */
	if (model->class_count < MODEL_CLASS_MIN || model->class_count > MODEL_CLASS_MAX)
		return EINVAL;

	/* Refuses a range of nouns that leaves out the common noun or reaches past the classes. */
	model->noun_end = model_read(model, MODEL_NOUN_END_AT, 4U);
	if (model->noun_end <= JA_MODEL_CLASS_NOUN || model->noun_end > model->class_count)
		return EINVAL;

	/* Works out each part's size from the counts, in the order the parts lie. */
	sizes[0] = model->node_count;
	sizes[1] = ((size_t)model->node_count + 1U) * 4U;
	sizes[2] = ((size_t)model->node_count + 1U) * 4U;
	sizes[3] = (size_t)model->pair_count * 4U;
	sizes[4] = (size_t)model->lexeme_count * 8U;
	sizes[5] = model->string_size;
	sizes[6] = model->class_count;
	sizes[7] = (size_t)model->class_count * model->class_count * 2U;
	sizes[8] = ((size_t)model->lexeme_count + 1U) * 4U;
	sizes[9] = (size_t)model->bigram_count * 4U;

	/* Each part must begin where the one before it ends, rounded up to four bytes. */
	position = MODEL_HEADER_SIZE;
	for (i = 0; i < MODEL_PARTS; i++) {
		parts[i] = model_read(model, MODEL_PARTS_AT + i * 4U, 4U);
		if ((size_t)parts[i] != position)
			return EINVAL;

		/* The next part begins after this one and its padding. */
		position = (position + sizes[i] + 3U) & ~(size_t)3U;
	}

	/* Version 2 appends four parts for costs across particles; version 1 leaves bytes 96 onward unread. */
	if (version == MODEL_VERSION_2) {
		/* Reads the three version 2 counts in the order the header has them. */
		model->particle_count = model_read(model, MODEL_ACROSS_COUNTS_AT, 4U);
		model->across_key_count = model_read(model, MODEL_ACROSS_COUNTS_AT + 4U, 4U);
		model->across_count = model_read(model, MODEL_ACROSS_COUNTS_AT + 8U, 4U);

		/* Refuses version 2 counts over the format's limits, so that the sizes below cannot overflow. */
		if (model->particle_count > MODEL_PARTICLE_MAX ||
		    model->across_key_count >= MODEL_COUNT_LIMIT ||
		    model->across_count >= MODEL_COUNT_LIMIT)
			return EINVAL;

		/* Works out each version 2 part's size from its count. */
		across_sizes[0] = (size_t)model->particle_count * 4U;
		across_sizes[1] = (size_t)model->across_key_count * 4U;
		across_sizes[2] = ((size_t)model->across_key_count + 1U) * 4U;
		across_sizes[3] = (size_t)model->across_count * 4U;

		/* Each version 2 part continues directly from where the previous part ended. */
		for (i = 0; i < MODEL_ACROSS_PARTS; i++) {
			across_parts[i] = model_read(model, MODEL_ACROSS_PARTS_AT + i * 4U, 4U);
			if ((size_t)across_parts[i] != position)
				return EINVAL;

			/* The next part begins after this one and its padding. */
			position = (position + across_sizes[i] + 3U) & ~(size_t)3U;
		}
	} else {
		/* Version 1 has no across-particle table. */
		model->particle_count = 0U;
		model->across_key_count = 0U;
		model->across_count = 0U;
		across_parts[0] = 0U;
		across_parts[1] = 0U;
		across_parts[2] = 0U;
		across_parts[3] = 0U;
	}

	/* Refuses parts that do not end exactly at the end of the file. */
	if (position != model->size)
		return EINVAL;

	/* Records where each part begins. */
	model->label_offset = parts[0];
	model->child_offset = parts[1];
	model->node_pair_offset = parts[2];
	model->pair_offset = parts[3];
	model->lexeme_offset = parts[4];
	model->string_offset = parts[5];
	model->class_kind_offset = parts[6];
	model->connect_offset = parts[7];
	model->row_offset = parts[8];
	model->bigram_offset = parts[9];
	model->particle_offset = across_parts[0];
	model->across_key_offset = across_parts[1];
	model->across_row_offset = across_parts[2];
	model->across_offset = across_parts[3];

	/* Succeeded: every part lies inside the file. */
	return 0;
}

/*
 * Reads a little-endian number of the table, of 2 or 4 bytes, byte by
 * byte, so that neither the processor's alignment nor its byte order
 * matters.  The caller has made sure the bytes are inside the file.
 */
static uint32_t
model_read(
	const struct ja_model *model,
	size_t position,
	unsigned int width)
{
	uint32_t value;
	unsigned int i;

	/* Gathers the bytes from the highest to the lowest. */
	value = 0;
	for (i = width; i != 0U; i--)
		value = (value << 8) | model->bytes[position + i - 1U];

	/* The number. */
	return value;
}
