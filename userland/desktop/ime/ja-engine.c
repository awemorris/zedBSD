/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Japanese engine's state and the operations on it.
 *
 * A composition is a row of characters (kana and literals), a cursor among
 * them, and the letters typed at the cursor that do not yet make a kana.
 * Characters are typed and deleted at the cursor.  Converting splits it into
 * segments, each with its candidates; the segment in focus can be moved,
 * made longer or shorter, and given another candidate or another form.  A
 * segment whose length was changed, and every one after it, shows the
 * characters typed until converted again.  Committing gives the text, whole
 * or up to the segment in focus, and teaches the user dictionary the choices.
 * ja-edit.c holds the operations on one character or one segment and the
 * forms.
 *
 * These operations know no keys: ja-keys.c decides which key does which,
 * so that another way of converting can bind the same operations
 * differently.  The ime_engine functions at the end tie the two together.
 */

#include "ja.h"

#include <keiland/keiland_thread.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many candidates one page of the candidate window shows. */
#define ENGINE_PAGE_SIZE		9U

/* How many times the next candidate is asked for before the window opens. */
#define ENGINE_PRESSES_WINDOW		1U

/* How many candidates conversion asks of the table for one segment, and for one segment of a multi-segment keyboard reading. */
#define ENGINE_CANDIDATES_LIMIT		12U
#define ENGINE_KEYBOARD_MULTI_LIMIT	1U

/*
 * How many conversions of the whole reading come before the predictions in
 * the on-screen keyboard's words; more follow them when the predictions
 * leave room.
 */
#define ENGINE_KEYBOARD_CONVERSIONS	6U

/*
 * The ASCII marks typed in full width, which are those the romaji rules
 * give no Japanese mark, and the full-width range they are typed into.
 */
#define ENGINE_FULL_MARKS	"!\"#$%&'()*+:;<=>?@\\^_`{|}~"
#define ENGINE_FULL_FIRST	0xff01U
#define ENGINE_FULL_LAST	0xff5eU
#define ENGINE_FULL_OFFSET	0xfee0U

/*
 * The ASCII marks kept in half width right after a digit, for times,
 * percentages, dates, decimals and grouped digits (12:30, 50%, 12/25, 3.5,
 * 1,000).
 */
#define ENGINE_NUMBER_MARKS	":%/.,"

static bool engine_append_units(struct ja_core *core, const struct ja_romaji_result *result);
static void engine_unread(struct ja_core *core);
static bool engine_commit_composition(struct ja_core *core, struct ime_output *out);
static bool engine_learn_chosen(struct ja_core *core, const struct ja_text *text, size_t index, struct ja_undo_record *record);
static void engine_output_conversion(const struct ja_core *core, struct ime_output *out);
static void engine_fill_segment(struct ja_core *core, const struct ja_text *text, size_t index, size_t start, size_t end, enum ja_span_source source, uint32_t right);
static size_t engine_split_from(struct ja_core *core, const struct ja_text *text, size_t first, size_t start);
static bool engine_after_digit(const struct ja_core *core);
static void engine_forget_secret(struct ja_core *core);
static void engine_key(struct ime_engine *engine, const struct ime_key *key, struct ime_output *out);
static void engine_reset(struct ime_engine *engine, bool commit, struct ime_output *out);
static void engine_surrounding(struct ime_engine *engine, const char *text, uint32_t cursor, uint32_t anchor);
static void engine_content_type(struct ime_engine *engine, uint32_t hint, uint32_t purpose);
static void engine_save(struct ime_engine *engine);
static void engine_destroy(struct ime_engine *engine);
static size_t engine_predict(struct ime_engine *engine, const char *reading, char *list, size_t size);
static void engine_learn(struct ime_engine *engine, const char *reading, const char *word);
static size_t engine_convert_reading(struct ja_core *core, const char *reading, struct ja_prediction *out, size_t max);
static size_t engine_convert_units(struct ja_core *core, const char *reading, struct ja_unit *units, struct ja_text *text, struct ja_segment *segment, struct ja_prediction *out, size_t max);
static bool engine_first_conversion(struct ja_core *core, const char *reading, char *first, size_t size);
static void engine_word_add(struct ja_prediction *list, size_t *count, size_t max, const char *text, const char *reading);
static bool engine_reading_allows_clause(const char *reading, size_t length);
static void engine_touch_model(void *argument);

/*
 * The Japanese engine's functions, as the Wayland side calls them.
 */
static const struct ime_engine_ops engine_ops = {
	"ja",
	"あ",
	engine_key,
	engine_reset,
	engine_surrounding,
	engine_content_type,
	engine_save,
	engine_destroy,
	NULL,
	NULL,
	engine_predict,
	engine_learn
};

/*
 * Makes the Japanese engine, reading its dictionaries.
 *
 * Returns 0 (also when a dictionary cannot be read: the engine then
 * converts with what it has), or ENOMEM.
 */
int
ja_engine_create(
	struct ime_engine *engine,
	const struct ja_config *config)
{
	struct ja_core *core;
	int error;

	/* Allocates the engine's state. */
	core = malloc(sizeof(*core));
	if (core == NULL)
		return ENOMEM;

	/* Opens its dictionaries. */
	error = ja_core_open(core, config);
	if (error != 0) {
		free(core);
		return error;
	}

	/* Succeeded: the engine is ready for keys. */
	engine->ops = &engine_ops;
	engine->state = core;
	return 0;
}

/*
 * Reports the error from opening the optional table of words or its
 * conversion state (0 when no table was configured or it opened cleanly).
 */
int
ja_engine_model_error(
	const struct ime_engine *engine)
{
	const struct ja_core *core;

	/* Without an engine there is no model error to report. */
	if (engine == NULL || engine->state == NULL)
		return 0;

	/* Reports the failure noted when opening the table of words. */
	core = engine->state;
	if (core->model_error != 0)
		return core->model_error;

	/* Succeeded: no error occurred when opening the table of words. */
	return 0;
}

/*
 * Reports the error from opening or reading the user dictionary file (0 when
 * it opened cleanly or did not exist yet).
 */
int
ja_engine_user_error(
	const struct ime_engine *engine)
{
	const struct ja_core *core;

	/* Without an engine there is no user dictionary error to report. */
	if (engine == NULL || engine->state == NULL)
		return 0;

	/* Reports the failure noted when opening or reading the user dictionary. */
	core = engine->state;
	if (core->user_error != 0)
		return core->user_error;

	/* Succeeded: no error occurred when reading the user dictionary. */
	return 0;
}

/*
 * Reports the error from opening or reading the table-mode learning dictionary
 * file (0 when it opened cleanly, did not exist yet, or no table is open).
 */
int
ja_engine_chosen_error(
	const struct ime_engine *engine)
{
	const struct ja_core *core;

	/* Without an engine there is no learning dictionary error to report. */
	if (engine == NULL || engine->state == NULL)
		return 0;

	/* Reports the failure noted when opening or reading the learning dictionary. */
	core = engine->state;
	if (core->chosen_error != 0)
		return core->chosen_error;

	/* Succeeded: no error occurred when reading the learning dictionary. */
	return 0;
}

/*
 * Starts touching the open table's pages on a background thread so that the
 * first conversion need not wait for the file.
 */
void
ja_engine_touch_model(
	struct ime_engine *engine)
{
	struct ja_core *core;

	/* Without an engine there is no table to touch. */
	if (engine == NULL || engine->state == NULL)
		return;

	/* Delegates to the core's model-touching thread helper. */
	core = engine->state;
	ja_core_touch_model(core);
}

/*
 * Opens the engine's state and its dictionaries.
 *
 * A dictionary that cannot be read is noted in the state and left out.
 * Returns 0, or ENOMEM.
 */
int
ja_core_open(
	struct ja_core *core,
	const struct ja_config *config)
{
	char chosen_path[1024];
	int written;
	int error;
	bool split;

	memset(core, 0, sizeof(*core));

	/* The segments of a conversion, one per character at most. */
	core->segments = calloc(JA_UNITS_MAX, sizeof(core->segments[0]));
	if (core->segments == NULL)
		return ENOMEM;

	/* The commits that can be taken back. */
	ja_undo_open(core);

	/* The user's choices come first. */
	error = ja_user_open(&core->user, config->user_dictionary);
	if (error == ENOMEM) {
		core->user_error = error;
		ja_core_close(core);
		return ENOMEM;
	}

	/* Uses the user dictionary table and records any file read failure. */
	core->user_error = error;
	if (error == 0) {
		core->lexicon.user = &core->user;
		core->user_error = core->user.load_error;
	}

	/* Then the supplement, when there is one. */
	if (config->supplement_dictionary != NULL) {
		error = ja_dict_load(&core->supplement, config->supplement_dictionary, JA_DICT_SIZE_MAX);
		core->supplement_error = error;
		if (error == ENOMEM) {
			ja_core_close(core);
			return ENOMEM;
		}

		if (error == 0) {
			core->has_supplement = true;
			core->lexicon.dicts[core->lexicon.dict_count] = &core->supplement;
			core->lexicon.dict_count++;
		}
	}

	/*
	 * Then the system dictionary.  Without a supplement of its own it may
	 * be the system's own file of two parts (SKK-JISYO.ja), whose first
	 * part is the supplement, looked in before the system's part.
	 */
	if (config->supplement_dictionary == NULL) {
		error = ja_dict_load_parts(&core->supplement, &core->system, config->system_dictionary, JA_DICT_SIZE_MAX, &split);
		if (error == 0 && split) {
			core->has_supplement = true;
			core->lexicon.dicts[core->lexicon.dict_count] = &core->supplement;
			core->lexicon.dict_count++;
		}
	} else {
		error = ja_dict_load(&core->system, config->system_dictionary, JA_DICT_SIZE_MAX);
	}
	core->system_error = error;
	if (error == ENOMEM) {
		ja_core_close(core);
		return ENOMEM;
	}

	if (error == 0) {
		core->lexicon.dicts[core->lexicon.dict_count] = &core->system;
		core->lexicon.dict_count++;
	}

	/* Opens the optional table of words and its conversion state; any failure falls back to the dictionaries. */
	if (config->model != NULL) {
		error = ja_model_open(&core->model, config->model);
		core->model_error = error;
		if (error == 0) {
			error = ja_convert_open(&core->convert, &core->model);
			core->model_error = error;
			if (error != 0)
				ja_model_close(&core->model);
		}
	}

	/* Opens the table-mode learning dictionary beside the existing user dictionary when a table is open. */
	if (core->convert != NULL && config->user_dictionary != NULL) {
		written = snprintf(chosen_path, sizeof(chosen_path), "%s.words", config->user_dictionary);
		if (written < 0 || (size_t)written >= sizeof(chosen_path)) {
			core->chosen_error = ENAMETOOLONG;
		} else {
			error = ja_user_open(&core->chosen_words, chosen_path);
			if (error == ENOMEM) {
				/* Without memory for the table's choices, falls back to the dictionary path. */
				core->chosen_error = error;
				ja_convert_free(core->convert);
				core->convert = NULL;
				ja_model_close(&core->model);
				core->model_error = ENOMEM;
			} else if (error != 0) {
				core->chosen_error = error;
			} else {
				core->chosen_error = core->chosen_words.load_error;
			}
		}
	}

	/* Succeeded: the engine rests with nothing composed, and learns. */
	ja_romaji_reset(&core->romaji);
	core->learning = true;
	core->field_learning = true;
	return 0;
}

/*
 * Starts a thread that touches every page of the open table once, so that
 * the first conversion does not wait for the file.  Without an open table,
 * or when the thread cannot be started, it does nothing.
 */
void
ja_core_touch_model(
	struct ja_core *core)
{
	struct kl_thread_options options;

	/* Nothing to touch without an open table, or if a thread was already started. */
	if (core->convert == NULL || core->touch_thread != NULL)
		return;

	/* Starts the low-priority thread to fault in the table's pages once. */
	memset(&options, 0, sizeof(options));
	options.name = "ime-model";
	options.run = engine_touch_model;
	options.argument = &core->model;
	options.priority = KL_THREAD_PRIORITY_LOW;
	(void)kl_thread_start(&options, &core->touch_thread);
}

/*
 * Frees the engine's state and its dictionaries.
 */
void
ja_core_close(
	struct ja_core *core)
{
	/*
	 * The choices not yet in the file go to the writer thread, which
	 * ja_user_free waits for: they outlive the input method.  They go
	 * by the thread rather than at once, so that an older text still
	 * waiting there is not written over the newer one.
	 */
	if (core->user_unsaved) {
		if (core->convert != NULL && core->chosen_words.slots != NULL) {
			(void)ja_user_save_later(&core->chosen_words);
		} else if (core->convert == NULL && core->lexicon.user != NULL) {
			(void)ja_user_save_later(&core->user);
		}
	}

	/* Waits for the page-touching thread before closing the table it reads. */
	if (core->touch_thread != NULL) {
		(void)kl_thread_join(core->touch_thread);
		core->touch_thread = NULL;
	}

	/* Wipes a secret field's characters before freeing what holds them. */
	if (!core->learning)
		engine_forget_secret(core);

	/* Closes the conversion state before the table it points into, then the dictionaries and segments. */
	ja_convert_free(core->convert);
	ja_model_close(&core->model);
	ja_predict_index_free(&core->indexes[0]);
	ja_predict_index_free(&core->indexes[1]);
	if (core->chosen_words.slots != NULL)
		ja_user_free(&core->chosen_words);
	ja_user_free(&core->user);
	ja_dict_free(&core->supplement);
	ja_dict_free(&core->system);
	free(core->segments);
	ja_undo_close(core);
	memset(core, 0, sizeof(*core));
}

/*
 * Tells whether anything is being composed.
 */
bool
ja_core_composing(
	const struct ja_core *core)
{
	/* Characters, or letters waiting to become one. */
	if (core->unit_count != 0U)
		return true;

	if (core->romaji.pending_length != 0U)
		return true;

	/* Nothing. */
	return false;
}

/*
 * Types a character into the composition: as romaji, or as a literal
 * while letters typed with shift are latched.
 *
 * Returns false when the composition is full and the character is not
 * added.
 */
bool
ja_core_type(
	struct ja_core *core,
	char letter)
{
	struct ja_romaji_result result;
	struct ja_unit *last;
	const char *mark;
	const char *number;
	bool digit;
	bool appended;
	bool composing;

	/* A composition started after a secret one is learned as its field allows. */
	composing = ja_core_composing(core);
	if (core->learning != core->field_learning && !composing)
		engine_forget_secret(core);

	/* A commit made before this one can no longer be taken back while converting. */
	core->typed = true;
	core->restored = false;

	/* A full composition takes no more. */
	if (core->unit_count + JA_RAW_MAX > JA_UNITS_MAX)
		return false;

	/* While latched, every character is kept as typed. */
	if (core->literal_latch) {
		result.count = 0;
		memset(&result.units[0], 0, sizeof(result.units[0]));
		result.units[0].code = (unsigned char)letter;
		result.units[0].kind = JA_UNIT_LITERAL;
		result.units[0].raw[0] = letter;
		result.count = 1;
		appended = engine_append_units(core, &result);
		if (!appended)
			return false;

		/* Succeeded: the character is in the composition. */
		return true;
	}

	/* Otherwise the letter goes through the romaji rules, which settle the letters waiting before it. */
	digit = engine_after_digit(core);
	ja_romaji_feed(&core->romaji, letter, &result);

	/* A mark the rules kept as typed, the last character made, goes in full width (the ' of n' made ん). */
	mark = strchr(ENGINE_FULL_MARKS, letter);
	if (mark != NULL && result.count != 0U) {
		last = &result.units[result.count - 1U];
		if (last->code == (unsigned char)letter)
			last->code = ja_to_full_ascii(last->code);
	}

	/* A mark of a number right after its digit stays as typed. */
	number = strchr(ENGINE_NUMBER_MARKS, letter);
	if (digit && number != NULL && result.count != 0U) {
		last = &result.units[result.count - 1U];
		last->code = (unsigned char)letter;
	}

	/* What the letter completed joins the composition. */
	appended = engine_append_units(core, &result);
	if (!appended)
		return false;

	/* Succeeded: what the letter completed is in the composition. */
	return true;
}

/*
 * Types a character as a literal, whatever the romaji rules would make of
 * it.
 *
 * Returns false when the composition is full.
 */
bool
ja_core_type_literal(
	struct ja_core *core,
	char letter)
{
	struct ja_romaji_result result;
	bool appended;
	bool composing;

	/* A composition started after a secret one is learned as its field allows. */
	composing = ja_core_composing(core);
	if (core->learning != core->field_learning && !composing)
		engine_forget_secret(core);

	/* As ja_core_type, a character typed keeps a commit from being taken back while converting. */
	core->typed = true;
	core->restored = false;

	/* A full composition takes no more. */
	if (core->unit_count + JA_RAW_MAX > JA_UNITS_MAX)
		return false;

	/* Ends the pending letters first. */
	ja_engine_flush_romaji(core);

	/* The character as typed. */
	memset(&result.units[0], 0, sizeof(result.units[0]));
	result.units[0].code = (unsigned char)letter;
	result.units[0].kind = JA_UNIT_LITERAL;
	result.units[0].raw[0] = letter;
	result.count = 1;
	appended = engine_append_units(core, &result);
	if (!appended)
		return false;

	/* Succeeded: the character is in the composition. */
	return true;
}

/*
 * Keeps every character typed from now until the next conversion or
 * commit as it is typed (a letter typed with shift starts a word in
 * letters).
 */
void
ja_core_latch_literal(
	struct ja_core *core)
{
	/* The pending letters end first, so that they are not mixed in. */
	ja_engine_flush_romaji(core);
	core->literal_latch = true;
}

/*
 * Tells whether characters are being kept as typed.
 */
bool
ja_core_literal_latched(
	const struct ja_core *core)
{
	/* The latch set by a letter typed with shift. */
	return core->literal_latch;
}

/*
 * Takes back the last thing typed: a pending letter, or the character
 * before the cursor.  While converting, it ends the conversion instead.
 */
void
ja_core_backspace(
	struct ja_core *core)
{
	bool taken;

	/* The characters are no longer as an undo gave them back. */
	core->restored = false;

	/* A conversion goes back to its kana. */
	if (core->converting) {
		ja_core_cancel_conversion(core);
		return;
	}

	/* A pending letter goes first. */
	taken = ja_romaji_backspace(&core->romaji);
	if (taken)
		return;

	/* Then the character before the cursor, when there is one. */
	if (core->caret == 0U)
		return;

	/* It leaves the composition, and the cursor steps back to its place. */
	core->caret--;
	ja_engine_remove_unit(core, core->caret);
}

/*
 * Deletes the character after the cursor.  The pending letters end first,
 * before the cursor.  In a conversion it deletes the first character shown
 * of the segment in focus.
 */
void
ja_core_delete(
	struct ja_core *core)
{
	/* The characters are no longer as an undo gave them back. */
	core->restored = false;

	/* A conversion has no cursor: the segment in focus loses its first character. */
	if (core->converting) {
		ja_core_delete_char(core);
		return;
	}

	/* The letters waiting become characters before the cursor. */
	ja_engine_flush_romaji(core);

	/* The character after the cursor, when there is one. */
	if (core->caret < core->unit_count)
		ja_engine_remove_unit(core, core->caret);
}

/*
 * Moves the cursor of a composition one character back (step below 0) or
 * forward (above 0), stopping at either end.  The pending letters end
 * first, so that a lone n becomes a kana where it was typed.
 */
void
ja_core_move_caret(
	struct ja_core *core,
	int step)
{
	/* A conversion has no cursor. */
	if (core->converting)
		return;

	/* The characters are no longer as an undo gave them back. */
	core->restored = false;
	ja_engine_flush_romaji(core);

	/* One character, within the composition. */
	if (step < 0) {
		if (core->caret > 0U)
			core->caret--;
	} else if (step > 0) {
		if (core->caret < core->unit_count)
			core->caret++;
	}
}

/*
 * Moves the cursor of a composition to its start (step below 0) or its end
 * (above 0), after ending the pending letters.
 */
void
ja_core_caret_edge(
	struct ja_core *core,
	int step)
{
	/* A conversion has no cursor. */
	if (core->converting)
		return;

	/* The characters are no longer as an undo gave them back. */
	core->restored = false;
	ja_engine_flush_romaji(core);

	/* The start or the end. */
	if (step < 0) {
		core->caret = 0;
	} else if (step > 0) {
		core->caret = core->unit_count;
	}
}

/*
 * Drops everything being composed.
 */
void
ja_core_clear(
	struct ja_core *core)
{
	/* Back to the resting state. */
	core->unit_count = 0;
	core->caret = 0;
	core->segment_count = 0;
	core->focus = 0;
	core->converting = false;
	core->literal_latch = false;
	core->typed = false;
	core->restored = false;
	memset(&core->left, 0, sizeof(core->left));
	ja_romaji_reset(&core->romaji);

	/* Wipes what a secret field's characters left, and learns again as the field allows. */
	if (!core->learning)
		engine_forget_secret(core);
}

/*
 * Converts the whole composition: splits it into segments and puts the
 * focus on the first.
 *
 * Returns false when there is nothing to convert.
 */
bool
ja_core_convert(
	struct ja_core *core)
{
	struct ja_text *text;

	/* A conversion is no longer what an undo gave back. */
	core->restored = false;

	/* A lone n and the other pending letters end first. */
	ja_engine_flush_romaji(core);

	/* Nothing to convert. */
	if (core->unit_count == 0U)
		return false;

	/* Reads the composition as the segmenter does. */
	text = malloc(sizeof(*text));
	if (text == NULL)
		return false;

	ja_text_build(text, core->units, core->unit_count);

	/* Splits all of it. */
	core->segment_count = engine_split_from(core, text, 0, 0);
	free(text);

	/* Drops conversion scratch as soon as a secret-field conversion finishes. */
	if (!core->learning)
		ja_convert_clear_scratch(core->convert);

	/* Succeeded: the conversion shows its first candidates. */
	core->focus = 0;
	core->converting = true;
	core->literal_latch = false;
	return true;
}

/*
 * Ends a conversion and goes back to the kana it was made from.
 */
void
ja_core_cancel_conversion(
	struct ja_core *core)
{
	/* The characters stay, with the cursor after them; the segments go. */
	core->restored = false;
	core->converting = false;
	core->segment_count = 0;
	core->focus = 0;
	core->caret = core->unit_count;

	/* Drops conversion scratch when leaving conversion inside a secret field. */
	if (!core->learning)
		ja_convert_clear_scratch(core->convert);
}

/*
 * Moves the segment in focus to another of its candidates, going round.
 */
void
ja_core_next_candidate(
	struct ja_core *core,
	int step)
{
	struct ja_segment *segment;
	size_t count;
	size_t moves;

	/* Only a conversion has candidates. */
	if (!core->converting || core->segment_count == 0U)
		return;

	/* A segment showing the characters typed is converted again first. */
	segment = &core->segments[core->focus];
	if (segment->reading) {
		engine_unread(core);
		return;
	}

	/* A segment without candidates has no other to step to. */
	count = segment->candidate_count;
	if (count == 0U)
		return;

	/* Steps forward or back round the list. */
	if (step >= 0) {
		moves = (size_t)step % count;
		segment->selected = (segment->selected + moves) % count;
	} else {
		moves = (size_t)(-step) % count;
		segment->selected = (segment->selected + count - moves) % count;
	}

	/* Each move counts towards opening the window; a form asked for before starts over. */
	segment->presses++;
	segment->form = JA_FORM_NONE;
	segment->unchosen = false;
	segment->chosen = true;
}

/*
 * Chooses a candidate by its number on the window's page (0 for the
 * first).
 *
 * Returns false when the window is not open or the page has no such
 * candidate.
 */
bool
ja_core_select_on_page(
	struct ja_core *core,
	size_t index)
{
	struct ja_segment *segment;
	size_t target;

	/* Only a conversion has a window. */
	if (!core->converting || core->segment_count == 0U)
		return false;

	/* The window must be open for its numbers to be seen. */
	segment = &core->segments[core->focus];
	if (segment->presses < ENGINE_PRESSES_WINDOW)
		return false;

	/* The candidate on the page the selected one is on. */
	target = segment->selected - segment->selected % ENGINE_PAGE_SIZE + index;
	if (index >= ENGINE_PAGE_SIZE || target >= segment->candidate_count)
		return false;

	/* Succeeded: the candidate is chosen, and a form asked for before starts over. */
	segment->selected = target;
	segment->form = JA_FORM_NONE;
	segment->unchosen = false;
	segment->chosen = true;
	return true;
}

/*
 * Moves the segment in focus to the first candidate of the window's page
 * after (step above 0) or before (below 0) the one the chosen candidate is
 * on, going round the pages.
 */
void
ja_core_next_page(
	struct ja_core *core,
	int step)
{
	struct ja_segment *segment;
	size_t pages;
	size_t page;

	/* Only a conversion has candidates. */
	if (!core->converting || core->segment_count == 0U)
		return;

	/* A segment showing the characters typed is converted again first. */
	segment = &core->segments[core->focus];
	if (segment->reading) {
		engine_unread(core);
		return;
	}

	/* No candidates, no pages. */
	if (segment->candidate_count == 0U || step == 0)
		return;

	/* The pages of the list, and the one the chosen candidate is on. */
	pages = (segment->candidate_count + ENGINE_PAGE_SIZE - 1U) / ENGINE_PAGE_SIZE;
	page = segment->selected / ENGINE_PAGE_SIZE;

	/* One page on or back; past either end it goes round. */
	if (step > 0) {
		page = (page + 1U) % pages;
	} else {
		page = (page + pages - 1U) % pages;
	}

	/* Chooses the first candidate of that page. */
	segment->selected = page * ENGINE_PAGE_SIZE;
	segment->form = JA_FORM_NONE;
	segment->unchosen = false;
	segment->chosen = true;

	/* Each move counts towards opening the window. */
	segment->presses++;
}

/*
 * Tells whether the window of the segment in focus is open.
 */
bool
ja_core_window_open(
	const struct ja_core *core)
{
	/* Only a conversion has a window. */
	if (!core->converting || core->segment_count == 0U)
		return false;

	/* It opens once the next candidate has been asked for often enough. */
	if (core->segments[core->focus].presses < ENGINE_PRESSES_WINDOW)
		return false;

	/* Open. */
	return true;
}

/*
 * Moves the focus to the segment before or after.
 */
void
ja_core_move_focus(
	struct ja_core *core,
	int step)
{
	/* Only a conversion has segments. */
	if (!core->converting)
		return;

	/* Stops at the first and the last segment. */
	if (step < 0) {
		if (core->focus > 0U)
			core->focus--;
	} else if (step > 0) {
		if (core->focus + 1U < core->segment_count)
			core->focus++;
	}
}

/*
 * Makes the segment in focus one character longer or shorter, and splits
 * what follows it again.
 */
void
ja_core_resize_focus(
	struct ja_core *core,
	int step)
{
	struct ja_segment *segment;
	struct ja_text *text;
	size_t new_end;
	size_t i;

	/* Only a conversion has segments. */
	if (!core->converting || core->segment_count == 0U)
		return;

	/* The new end must leave the segment at least one character. */
	segment = &core->segments[core->focus];
	new_end = segment->end;
	if (step < 0) {
		if (new_end <= segment->start + 1U)
			return;
		new_end--;
	} else if (step > 0) {
		if (new_end >= core->unit_count)
			return;
		new_end++;
	} else {
		return;
	}

	/* Reads the composition as the segmenter does. */
	text = malloc(sizeof(*text));
	if (text == NULL)
		return;

	ja_text_build(text, core->units, core->unit_count);

	/* The segment in focus takes its new length, and the rest is split again. */
	ja_engine_fill_segment(core, text, core->focus, segment->start, new_end);
	core->segment_count = engine_split_from(core, text, core->focus + 1U, new_end);
	free(text);

	/* Marks only the resized segment in focus as chosen and resized; segments split to its right were not chosen. */
	core->segments[core->focus].chosen = true;
	core->segments[core->focus].resized = true;

	/* Drops conversion scratch as soon as a secret-field resize finishes. */
	if (!core->learning)
		ja_convert_clear_scratch(core->convert);

	/* They show the characters typed until they are converted again. */
	for (i = core->focus; i < core->segment_count; i++)
		core->segments[i].reading = true;
}

/*
 * Moves the focus to the first segment (step below 0) or the last (above 0).
 */
void
ja_core_focus_edge(
	struct ja_core *core,
	int step)
{
	/* Only a conversion has segments. */
	if (!core->converting || core->segment_count == 0U)
		return;

	/* The first or the last one. */
	if (step < 0) {
		core->focus = 0;
	} else if (step > 0) {
		core->focus = core->segment_count - 1U;
	}
}

/*
 * Commits the segments from the first to the one in focus, and keeps the
 * rest converting with the focus on the first of them.  With nothing left
 * the engine rests with nothing composed.
 */
void
ja_core_commit_focus(
	struct ja_core *core,
	struct ime_output *out)
{
	struct ja_undo_record *record;
	struct ja_left left;
	char left_buffer[IME_CANDIDATE_MAX];
	size_t count;
	size_t units;
	size_t start;
	bool complete;

	/* Only a conversion has segments. */
	if (!core->converting || core->segment_count == 0U)
		return;

	/* Commits and learns them, kept to be taken back. */
	count = core->focus + 1U;
	units = core->segments[count - 1U].end;
	start = out->commit_length;
	record = ja_undo_begin(core, count, units);
	complete = ja_engine_commit_segments(core, count, out, record);

	/* The last segment took the whole composition with it; otherwise the rest moves to the front. */
	if (count >= core->segment_count) {
		ja_core_clear(core);
	} else {
		/* Keeps the last committed segment's word and full clause left of the first remaining segment. */
		ja_convert_left(core, count, &left, left_buffer);
		if (left.surface != NULL && left.clause != NULL) {
			ja_engine_set_left(core,
					   left.lexeme,
					   left.surface,
					   strlen(left.surface),
					   left.clause,
					   strlen(left.clause));

			/* Keeps the word before it too, when the context was kept at all. */
			if (core->left.present)
				core->left.before = left.before;
		} else {
			ja_engine_set_left(core, 0U, NULL, 0U, NULL, 0U);
		}

		/* Moves the remaining segments to the front. */
		ja_engine_drop_front(core, count, units);
	}

	/* Ends the record of the commit, which left nothing of a segment. */
	ja_undo_end(core, record, out, start, 0, complete);
}

/*
 * Commits what is being composed: the chosen candidates of a conversion
 * (teaching the user dictionary each choice), or the characters of a
 * composition.  The engine then rests with nothing composed.
 */
void
ja_core_commit(
	struct ja_core *core,
	struct ime_output *out)
{
	struct ja_undo_record *record;
	size_t start;
	bool complete;

	/* A conversion commits its chosen candidates; a composition its characters. */
	start = out->commit_length;
	if (core->converting) {
		record = ja_undo_begin(core, core->segment_count, core->unit_count);
		complete = ja_engine_commit_segments(core, core->segment_count, out, record);
	} else {
		/* A lone n and the other pending letters end first. */
		ja_engine_flush_romaji(core);
		record = ja_undo_begin(core, 0, core->unit_count);
		complete = engine_commit_composition(core, out);
	}

	/* The engine rests with nothing composed. */
	ja_core_clear(core);
	ja_undo_end(core, record, out, start, 0, complete);
}

/*
 * Fills an output with what the engine shows: the preedit and its cursor,
 * and the candidates of the segment in focus.
 */
void
ja_core_output(
	const struct ja_core *core,
	struct ime_output *out)
{
	size_t i;

	/* Starts from nothing shown. */
	out->preedit_length = 0;
	out->preedit[0] = '\0';
	out->cursor_begin = 0;
	out->cursor_end = 0;
	out->candidate_count = 0;
	out->candidate_selected = 0;
	out->candidates_shown = false;

	/* A conversion shows its chosen candidates and the window's state. */
	if (core->converting) {
		engine_output_conversion(core, out);
		return;
	}

	/* A composition shows the characters before the cursor, the pending letters, then the cursor. */
	for (i = 0; i < core->caret; i++)
		out->preedit_length += ja_utf8_encode(core->units[i].code, out->preedit + out->preedit_length);

	memcpy(out->preedit + out->preedit_length, core->romaji.pending, core->romaji.pending_length);
	out->preedit_length += core->romaji.pending_length;
	out->cursor_begin = (int32_t)out->preedit_length;
	out->cursor_end = (int32_t)out->preedit_length;

	/* Then the characters after it. */
	for (i = core->caret; i < core->unit_count; i++)
		out->preedit_length += ja_utf8_encode(core->units[i].code, out->preedit + out->preedit_length);

	/* Terminates the preedit. */
	out->preedit[out->preedit_length] = '\0';

	/* Something is being composed when the preedit is not empty. */
	out->composing = false;
	if (out->preedit_length != 0U)
		out->composing = true;
}

/*
 * Commits the characters of a composition as they are.  Returns false when
 * the output had no room for every one.
 */
static bool
engine_commit_composition(
	struct ja_core *core,
	struct ime_output *out)
{
	char bytes[8];
	size_t used;
	size_t i;
	bool complete;
	int error;

	/* Writes each character. */
	complete = true;
	for (i = 0; i < core->unit_count; i++) {
		used = ja_utf8_encode(core->units[i].code, bytes);
		error = ime_output_append_commit(out, bytes, used);
		if (error != 0)
			complete = false;
	}

	/* Tells whether every character was written. */
	return complete;
}

/*
 * Teaches the table-mode learning dictionary one explicitly chosen segment:
 * its whole candidate under the clause key first (unless the span contains a
 * sentence-ending mark, follows a reading segment, or the key cannot be
 * built or stored) and its content word under the content reading alone,
 * noting both changes in the undo record when given.
 */
static bool
engine_learn_chosen(
	struct ja_core *core,
	const struct ja_text *text,
	size_t index,
	struct ja_undo_record *record)
{
	const struct ja_segment *segment;
	const struct ja_segment *previous;
	const struct ja_candidate_words *words;
	struct ja_undo_segment *kept;
	struct ja_left left;
	struct ja_user_change clause_change;
	struct ja_user_change reading_change;
	struct ja_user_change *change;
	const struct ja_user_entry *known;
	const char *candidate;
	const char *reading;
	const char *clause_reading;
	const char *left_clause;
	const char *left_text;
	const char *tab;
	char left_buffer[IME_CANDIDATE_MAX];
	char content_word[IME_CANDIDATE_MAX];
	char tail[JA_CLAUSE_TAIL_MAX];
	char clause_key[IME_CANDIDATE_MAX];
	size_t candidate_length;
	size_t content_bytes;
	size_t content_units;
	size_t reading_length;
	size_t clause_reading_length;
	size_t left_length;
	size_t clause_key_length;
	bool has_mark;
	bool use_clause;
	bool has_clause_key;
	int error;

	/* Reads the content slice recorded on the selected candidate. */
	segment = &core->segments[index];
	words = &segment->words[segment->selected];
	candidate = segment->candidates[segment->selected];
	candidate_length = strlen(candidate);
	content_bytes = (size_t)words->content_bytes;
	content_units = (size_t)words->content_units;

	/* Refuses readings longer than a headword or inconsistent slice bounds. */
	if (content_units == 0U || content_units > JA_HEADWORD_MAX)
		return false;
	if (segment->start + content_units > segment->end || segment->end > text->unit_count)
		return false;
	if (content_bytes == 0U || content_bytes > candidate_length || content_bytes >= sizeof(content_word))
		return false;

	/* Slices the content reading and refuses readings containing a tab separator. */
	reading = text->bytes + text->offsets[segment->start];
	reading_length = text->offsets[segment->start + content_units] - text->offsets[segment->start];
	if (reading_length == 0U || reading_length >= IME_CANDIDATE_MAX)
		return false;

	tab = memchr(reading, '\t', reading_length);
	if (tab != NULL)
		return false;

	memcpy(content_word, candidate, content_bytes);
	content_word[content_bytes] = '\0';

	/* Spans containing a sentence-ending mark or following a reading/empty segment learn under reading alone. */
	has_mark = ja_convert_range_has_mark(text, segment->start, segment->end);
	use_clause = false;
	left_clause = NULL;
	left_text = "^";
	left_length = 1U;
	if (!has_mark) {
		use_clause = true;
		if (index > 0U) {
			previous = &core->segments[index - 1U];
			if (previous->reading || previous->candidate_count == 0U)
				use_clause = false;
		}
		if (use_clause) {
			ja_convert_left(core, index, &left, left_buffer);
			if (left.surface != NULL && left.clause != NULL) {
				left_clause = left.clause;
				left_text = left.clause;
				left_length = strlen(left_text);
			}
		}
	}

	/* Builds the clause key and its tail from the whole input text, including uncommitted trailing units. */
	memset(tail, 0, sizeof(tail));
	clause_key_length = 0U;
	has_clause_key = false;
	if (use_clause) {
		clause_reading = text->bytes + text->offsets[segment->start];
		clause_reading_length = text->offsets[segment->end] - text->offsets[segment->start];
		ja_convert_clause_tail(text, left_clause, segment->end, segment->resized, tail);
		has_clause_key = ja_convert_clause_key(left_clause,
						       clause_reading,
						       clause_reading_length,
						       segment->resized,
						       tail,
						       clause_key,
						       &clause_key_length);
	}

	/* Nothing is written yet. */
	memset(&clause_change, 0, sizeof(clause_change));
	memset(&reading_change, 0, sizeof(reading_change));

	/* A reading already learned is written first: making room for the clause key in a full table must not drop it. */
	known = ja_user_find(&core->chosen_words, reading, reading_length);
	if (known != NULL) {
		error = ja_user_learn(&core->chosen_words, reading, reading_length, content_word, &reading_change);
		if (error != 0)
			return false;
	}

	/* Writes the clause key before a new reading so that a full table drops the clause key first. */
	if (has_clause_key)
		(void)ja_user_learn(&core->chosen_words, clause_key, clause_key_length, candidate, &clause_change);

	/* Writes a new reading, or only makes a known one newer than its clause key. */
	change = &reading_change;
	if (known != NULL)
		change = NULL;

	/* When it fails, reverts any clause key so none is left orphaned. */
	error = ja_user_learn(&core->chosen_words, reading, reading_length, content_word, change);
	if (error != 0) {
		if (clause_change.learned)
			ja_user_unlearn(&core->chosen_words, clause_key, clause_key_length, candidate, &clause_change);
		return false;
	}

	/* Records both changes, the left-clause text, and the key tail for undo when a record is active. */
	if (record != NULL && index < record->segment_count) {
		kept = &record->segments[index];
		kept->learned_chosen = true;
		kept->content_bytes = (uint8_t)content_bytes;
		kept->content_units = (uint8_t)content_units;
		kept->change = reading_change;
		if (clause_change.learned && record->left_texts_length + left_length + 1U <= sizeof(record->left_texts)) {
			kept->left_at = (uint16_t)record->left_texts_length;
			kept->left_length = (uint16_t)left_length;
			kept->left_change = clause_change;
			memcpy(record->left_texts + record->left_texts_length, left_text, left_length);
			record->left_texts[record->left_texts_length + left_length] = '\0';
			record->left_texts_length += left_length + 1U;
			memcpy(kept->key_tail, tail, sizeof(kept->key_tail));
		}
	}

	/* Succeeded: the choice is learned in chosen_words. */
	return true;
}

/*
 * Fills an output with a conversion: its chosen candidates with the
 * segment in focus as the cursor range, and that segment's candidates.
 */
static void
engine_output_conversion(
	const struct ja_core *core,
	struct ime_output *out)
{
	const struct ja_segment *segment;
	char shown[JA_SEGMENT_TEXT_MAX];
	size_t length;
	size_t i;

	/* Writes what each segment shows, as much as one message carries. */
	for (i = 0; i < core->segment_count; i++) {
		segment = &core->segments[i];
		length = ja_engine_segment_text(core, segment, shown);
		if (out->preedit_length + length >= IME_TEXT_MAX)
			break;

		/* The segment in focus is the cursor range. */
		if (i == core->focus) {
			out->cursor_begin = (int32_t)out->preedit_length;
			out->cursor_end = (int32_t)(out->preedit_length + length);
		}

		memcpy(out->preedit + out->preedit_length, shown, length);
		out->preedit_length += length;
	}

	out->preedit[out->preedit_length] = '\0';

	/* A segment in focus showing the characters typed offers no candidates and no window. */
	segment = &core->segments[core->focus];
	out->composing = true;
	if (segment->reading)
		return;

	/* The candidates of the segment in focus. */
	for (i = 0; i < segment->candidate_count && i < IME_CANDIDATES_MAX; i++)
		strcpy(out->candidates[i], segment->candidates[i]);

	out->candidate_count = segment->candidate_count;
	out->candidate_selected = segment->selected;

	/* The window opens once the next candidate has been asked for. */
	if (segment->presses >= ENGINE_PRESSES_WINDOW)
		out->candidates_shown = true;
}

/*
 * Turns learning the user's choices on or off (off in a field whose text
 * is secret).
 *
 * Characters composed while it was off are still not learned after it is
 * turned on: learning starts again with the next composition.
 */
void
ja_core_set_learning(
	struct ja_core *core,
	bool learning)
{
	bool was_learning;
	bool composing;

	/* A composition made in secret stays so to its end, whatever its field becomes. */
	core->field_learning = learning;
	composing = ja_core_composing(core);
	if (learning && !core->learning && composing) {
		ja_convert_clear_scratch(core->convert);
		return;
	}

	/* What an emptied secret composition left goes before learning starts again. */
	if (!core->learning && !composing)
		engine_forget_secret(core);

	/* Read by each commit; clears conversion scratch on entering, staying in, or leaving a secret field. */
	was_learning = core->learning;
	core->learning = learning;
	if (!was_learning || !learning)
		ja_convert_clear_scratch(core->convert);

	/* Drops undo history and context when entering a secret field. */
	if (!learning) {
		ja_undo_discard(core);
		memset(&core->left, 0, sizeof(core->left));
		memset(core->before, 0, sizeof(core->before));
		core->before_length = 0;
		core->before_known = false;
	}
}

/*
 * Writes the choices learned since the last save to the user dictionary's
 * file, by its writer thread so that the caller does not wait for the disk.
 *
 * Nothing is written when nothing was learned; a save that cannot be made
 * is tried again at the next one, and at the close.
 */
void
ja_core_save(
	struct ja_core *core)
{
	int error;

	/* Nothing learned since the file was last written. */
	if (!core->user_unsaved)
		return;

	/* Hands the active learning dictionary's text to the writer thread. */
	if (core->convert != NULL) {
		if (core->chosen_words.slots == NULL)
			return;
		error = ja_user_save_later(&core->chosen_words);
	} else {
		if (core->lexicon.user == NULL)
			return;
		error = ja_user_save_later(&core->user);
	}
	if (error != 0)
		return;

	/* Succeeded: the file will hold every choice learned so far. */
	core->user_unsaved = false;
}

/*
 * Commits what the first count segments of a conversion show, and teaches
 * the user dictionary each one's choice, noting what it taught in the undo
 * record when there is one.
 *
 * Returns false when the output had no room for every segment.
 */
bool
ja_engine_commit_segments(
	struct ja_core *core,
	size_t count,
	struct ime_output *out,
	struct ja_undo_record *record)
{
	struct ja_text *text;
	struct ja_segment *segment;
	struct ja_user_change *change;
	char chosen[JA_SEGMENT_TEXT_MAX];
	size_t length;
	size_t i;
	bool learned;
	bool segment_learned;
	bool complete;
	int error;

	/* Reads the composition, for the readings the choices are learned under. */
	text = malloc(sizeof(*text));
	if (text != NULL)
		ja_text_build(text, core->units, core->unit_count);

	/* Commits what each segment shows in turn. */
	learned = false;
	complete = true;
	for (i = 0; i < count && i < core->segment_count; i++) {
		segment = &core->segments[i];
		length = ja_engine_segment_text(core, segment, chosen);
		error = ime_output_append_commit(out, chosen, length);
		if (error != 0)
			complete = false;

		/*
		 * With an open table of words, only explicitly chosen segments
		 * are learned into chosen_words; the existing user dictionary
		 * file is never modified.
		 */
		if (core->convert != NULL) {
			if (!core->learning || text == NULL || core->chosen_words.slots == NULL)
				continue;
			if (!segment->chosen || segment->reading || segment->unchosen)
				continue;
			if (segment->candidate_count == 0U || segment->selected >= segment->candidate_count)
				continue;

			segment_learned = engine_learn_chosen(core, text, i, record);
			if (segment_learned)
				learned = true;
			continue;
		}

		/*
		 * A segment with one candidate or none had no choice to learn,
		 * and one showing the characters typed, or what was left when a
		 * character was taken, was not chosen; nothing is learned in a
		 * secret field, or without memory or a dictionary.
		 */
		if (!core->learning ||
		    text == NULL ||
		    segment->reading ||
		    segment->unchosen)
			continue;

		/* Nor was one of a single candidate, or without a dictionary. */
		if (segment->candidate_count < 2U || core->lexicon.user == NULL)
			continue;

		/* Puts the choice first for the segment's reading. */
		change = NULL;
		if (record != NULL && i < record->segment_count)
			change = &record->segments[i].change;

		/* Teaches the choice, noting in the record what it taught. */
		error = ja_user_learn(&core->user, text->bytes + text->offsets[segment->start],
				      text->offsets[segment->end] - text->offsets[segment->start], chosen, change);
		if (error == 0)
			learned = true;
	}

	/* The readings are no longer needed. */
	free(text);

	/*
	 * user_unsaved tells ja_core_save and ja_core_close that the file is
	 * behind the table.  The file is not written here: a write at each
	 * commit held the keys on a slow disk, and the Wayland side
	 * asks for the save once no key has come for a while.
	 */
	if (learned)
		core->user_unsaved = true;

	/* Tells whether every segment was written. */
	return complete;
}

/*
 * Takes the first segments and their characters off the composition, so
 * that the rest of the conversion starts at its first character.  The
 * segments kept are not converted again.
 */
void
ja_engine_drop_front(
	struct ja_core *core,
	size_t segments,
	size_t units)
{
	size_t i;

	/* The characters committed leave the composition. */
	memmove(core->units, core->units + units, (core->unit_count - units) * sizeof(core->units[0]));
	core->unit_count -= units;
	if (core->caret > units) {
		core->caret -= units;
	} else {
		core->caret = 0;
	}

	/* The segments committed leave the conversion. */
	memmove(core->segments, core->segments + segments, (core->segment_count - segments) * sizeof(core->segments[0]));
	core->segment_count -= segments;

	/* The rest counts its characters from the new front, and the focus is on the first. */
	for (i = 0; i < core->segment_count; i++) {
		core->segments[i].start -= units;
		core->segments[i].end -= units;
	}

	/* The focus is on the first segment kept. */
	core->focus = 0;
}

/*
 * Writes what a segment shows and commits: its chosen candidate, or, when
 * it is too long to have any or shows the characters typed, those
 * characters, so that nothing typed is lost.
 *
 * The room given is JA_SEGMENT_TEXT_MAX bytes.  Returns the length
 * written, before the terminating NUL.
 */
size_t
ja_engine_segment_text(
	const struct ja_core *core,
	const struct ja_segment *segment,
	char *out)
{
	const char *candidate;
	size_t length;
	size_t i;

	/* The chosen candidate, when the segment has candidates and shows one. */
	if (!segment->reading && segment->candidate_count != 0U) {
		candidate = segment->candidates[segment->selected];
		length = strlen(candidate);
		memcpy(out, candidate, length + 1U);
		return length;
	}

	/* The characters as typed. */
	length = 0;
	for (i = segment->start; i < segment->end; i++)
		length += ja_utf8_encode(core->units[i].code, out + length);

	/* Succeeded: every character of the segment, terminated. */
	out[length] = '\0';
	return length;
}

/*
 * Ends the pending letters into the composition, at the cursor.
 */
void
ja_engine_flush_romaji(
	struct ja_core *core)
{
	struct ja_romaji_result result;

	/* A lone n becomes ん; other letters stay as typed. */
	result.count = 0;
	ja_romaji_flush(&core->romaji, &result);
	(void)engine_append_units(core, &result);
}

/*
 * Removes one character of the composition.  An empty composition types
 * kana again.
 */
void
ja_engine_remove_unit(
	struct ja_core *core,
	size_t at)
{
	/* A spelling the character was part of no longer stands for what is left. */
	ja_engine_forget_letters(core, at, 1U);

	/* Closes the gap it leaves. */
	memmove(core->units + at, core->units + at + 1U, (core->unit_count - at - 1U) * sizeof(core->units[0]));
	core->unit_count--;

	/* An empty composition types kana again and drops the word left of it. */
	if (core->unit_count == 0U) {
		core->literal_latch = false;
		memset(&core->left, 0, sizeof(core->left));
	}
}

/*
 * Forgets the letters typed of every character that shares a spelling with a
 * character about to go, so that F9 and F10 write it as its kana rather than
 * with letters that stood for the deleted part too.  A character that shares
 * no spelling keeps its letters.
 */
void
ja_engine_forget_letters(
	struct ja_core *core,
	size_t start,
	size_t count)
{
	struct ja_unit *gone;
	struct ja_unit *left;
	size_t i;
	size_t j;

	/* Each character about to go, against each one that stays. */
	for (i = start; i < start + count; i++) {
		gone = &core->units[i];
		for (j = 0U; j < core->unit_count; j++) {
			if (j >= start && j < start + count)
				continue;

			/* The same spelling, and one of the two is a later character of it. */
			left = &core->units[j];
			if (left->spelling != gone->spelling)
				continue;
			if (!left->joined && !gone->joined)
				continue;

			memset(left->raw, 0, sizeof(left->raw));
		}
	}
}

/*
 * Records the word and whole clause left of the first segment after a partial
 * or single-character commit, or clears both to the start of a sentence when
 * either does not fit.
 */
void
ja_engine_set_left(
	struct ja_core *core,
	uint32_t lexeme,
	const char *surface,
	size_t length,
	const char *clause,
	size_t clause_length)
{
	struct ja_core_left next;

	/* Builds into a separate copy so passing core->left fields as arguments stays valid. */
	memset(&next, 0, sizeof(next));
	if (core->learning &&
	    lexeme != 0U &&
	    surface != NULL &&
	    length != 0U &&
	    length < sizeof(next.surface) &&
	    clause != NULL &&
	    clause_length != 0U &&
	    clause_length < sizeof(next.clause)) {
		next.present = true;
		next.lexeme = lexeme;
		memcpy(next.surface, surface, length);
		next.surface[length] = '\0';
		memcpy(next.clause, clause, clause_length);
		next.clause[clause_length] = '\0';
	}

	/* Replaces the kept context as a whole. */
	core->left = next;
}

/*
 * Makes one segment over a span whose source was not given by a split,
 * deciding its source from the span itself.
 */
void
ja_engine_fill_segment(
	struct ja_core *core,
	const struct ja_text *text,
	size_t index,
	size_t start,
	size_t end)
{
	enum ja_span_source source;
	uint32_t right;

	/* Recomputes the span's source and closes the sentence when the span reaches the end. */
	source = ja_convert_span_source(core, text, start, end);
	right = UINT32_MAX;
	if (end >= text->unit_count)
		right = 0U;

	engine_fill_segment(core, text, index, start, end, source, right);

	/* Drops conversion scratch after rebuilding a segment inside a secret field. */
	if (!core->learning)
		ja_convert_clear_scratch(core->convert);
}

/*
 * Gives the ASCII mark of a full-width one; any other code point is given
 * back unchanged.
 */
uint32_t
ja_engine_half_mark(
	uint32_t code)
{
	/* Below the full-width marks. */
	if (code < ENGINE_FULL_FIRST)
		return code;

	/* Above them. */
	if (code > ENGINE_FULL_LAST)
		return code;

	/* The ASCII mark the same distance into its block. */
	return code - ENGINE_FULL_OFFSET;
}

/*
 * Puts the characters of a romaji step into the composition at the cursor.
 */
static bool
engine_append_units(
	struct ja_core *core,
	const struct ja_romaji_result *result)
{
	size_t i;

	/* The room was checked by the caller; guards against a step larger than it. */
	if (core->unit_count + result->count > JA_UNITS_MAX)
		return false;

	/* Opens room at the cursor. */
	memmove(core->units + core->caret + result->count, core->units + core->caret,
		(core->unit_count - core->caret) * sizeof(core->units[0]));

	/* Copies each character, and the cursor goes past it. */
	for (i = 0; i < result->count; i++) {
		/* The characters of one spelling share its number. */
		if (!result->units[i].joined)
			core->spellings++;

		/* The character goes in at the cursor, which passes it. */
		core->units[core->caret] = result->units[i];
		core->units[core->caret].spelling = core->spellings;
		core->caret++;
		core->unit_count++;
	}

	/* Succeeded: the characters are in the composition. */
	return true;
}

/*
 * Shows candidates again for the segments that show the characters typed,
 * from the focus on, each with its first candidate chosen.  A segment among
 * them that was given a form keeps it.
 */
static void
engine_unread(
	struct ja_core *core)
{
	size_t i;

	/* Each one from the focus on that is a reading. */
	for (i = core->focus; i < core->segment_count; i++) {
		if (!core->segments[i].reading)
			continue;

		/* It is converted again, from its first candidate. */
		core->segments[i].reading = false;
		core->segments[i].selected = 0;
		core->segments[i].presses = 0;
		core->segments[i].form = JA_FORM_NONE;
	}
}

/*
 * Makes one segment over a span with its source and right-side word context.
 */
static void
engine_fill_segment(
	struct ja_core *core,
	const struct ja_text *text,
	size_t index,
	size_t start,
	size_t end,
	enum ja_span_source source,
	uint32_t right)
{
	struct ja_segment *segment;
	struct ja_left left;
	char left_buffer[IME_CANDIDATE_MAX];
	char written[IME_CANDIDATE_MAX];
	size_t length;
	size_t i;
	uint32_t code;

	/* Resets the segment's state and lists its candidates with left and right context. */
	segment = &core->segments[index];
	segment->start = start;
	segment->end = end;
	segment->reading = false;
	segment->form = JA_FORM_NONE;
	segment->form_count = 0;
	segment->unchosen = false;
	segment->chosen = false;
	segment->resized = false;
	ja_convert_left(core, index, &left, left_buffer);
	ja_convert_candidates(core, text, source, &left, right, ENGINE_CANDIDATES_LIMIT, segment);

	/* With an open table, ja_convert_candidates already includes the half-width form. */
	if (core->convert != NULL)
		return;

	/* Writes the span with its full-width marks in half width. */
	length = 0;
	for (i = start; i < end; i++) {
		/* A span too long for a candidate has no such form. */
		if (length + 4U >= sizeof(written))
			return;

		code = ja_engine_half_mark(core->units[i].code);
		length += ja_utf8_encode(code, written + length);
	}

	/* Adds the half-width form as the last candidate when it is not already listed. */
	(void)ja_convert_add_candidate(core, text, segment, written, length);
}

/*
 * Splits the composition from a unit to its end into segments, written
 * from a segment index on.
 *
 * Returns the number of segments the conversion then has.
 */
static size_t
engine_split_from(
	struct ja_core *core,
	const struct ja_text *text,
	size_t first,
	size_t start)
{
	struct ja_convert_walk walk;
	struct ja_span span;
	struct ja_left left;
	char left_buffer[IME_CANDIDATE_MAX];
	size_t count;
	uint32_t right;
	bool has_next;

	/* Nothing is left after the start. */
	if (start >= core->unit_count)
		return first;

	/* Walks the split from left to right so each segment sees the settled left clause. */
	ja_convert_walk_begin(&walk, start);
	count = 0;
	while (first + count < JA_UNITS_MAX) {
		ja_convert_left(core, first + count, &left, left_buffer);
		has_next = ja_convert_walk_next(core,
						text,
						&walk,
						&left,
						JA_UNITS_MAX - first - count,
						&span,
						&right);
		if (!has_next)
			break;

		engine_fill_segment(core,
				    text,
				    first + count,
				    span.start,
				    span.end,
				    (enum ja_span_source)span.source,
				    right);
		count++;
	}

	/* The segments before the first, and the new ones. */
	return first + count;
}

/*
 * Tells whether the character before the cursor is a half-width digit,
 * with no letters waiting after it.
 */
static bool
engine_after_digit(
	const struct ja_core *core)
{
	uint32_t code;

	/* Letters wait to become a kana after whatever is there. */
	if (core->romaji.pending_length != 0U)
		return false;

	/* Nothing is before the cursor. */
	if (core->caret == 0U)
		return false;

	/* Below 0. */
	code = core->units[core->caret - 1U].code;
	if (code < '0')
		return false;

	/* Past 9. */
	if (code > '9')
		return false;

	/* A digit. */
	return true;
}

/*
 * Handles a key for the Wayland side.
 */
static void
engine_key(
	struct ime_engine *engine,
	const struct ime_key *key,
	struct ime_output *out)
{
	struct ja_core *core;

	core = engine->state;

	/* Starts from an empty output, lets the key act, then shows the state. */
	ime_output_clear(out);
	ja_keys_handle(core, key, out);
	ja_core_output(core, out);

	/* The application's text changes by what was committed and taken back. */
	ja_undo_follow(core, out);
}

/*
 * Ends the composition for the Wayland side, committing it or dropping it.
 */
static void
engine_reset(
	struct ime_engine *engine,
	bool commit,
	struct ime_output *out)
{
	struct ja_core *core;

	core = engine->state;

	/* Starts from an empty output. */
	ime_output_clear(out);

	/* Commits what is composed, or drops it. */
	if (commit) {
		ja_core_commit(core, out);
	} else {
		ja_core_clear(core);
	}

	/* Shows what is left, which the application's text follows. */
	ja_core_output(core, out);
	ja_undo_follow(core, out);

	/* The field or the language changes: nothing before can be taken back. */
	ja_undo_discard(core);
}

/*
 * Takes the text around the cursor, which tells whether a commit can still
 * be taken back.
 */
static void
engine_surrounding(
	struct ime_engine *engine,
	const char *text,
	uint32_t cursor,
	uint32_t anchor)
{
	struct ja_core *core;
	bool composing;

	/* Once a secret composition is gone, the text is kept as the field allows. */
	core = engine->state;
	composing = ja_core_composing(core);
	if (core->learning != core->field_learning && !composing)
		engine_forget_secret(core);

	ja_undo_surrounding(core, text, cursor, anchor);
}

/*
 * Takes what the field holds: in a field whose text is secret (a
 * password, a PIN, or text the application marks sensitive or hidden)
 * nothing is learned.
 */
static void
engine_content_type(
	struct ime_engine *engine,
	uint32_t hint,
	uint32_t purpose)
{
	struct ja_core *core;
	bool secret;

	core = engine->state;

	/* Any sign of a secret turns learning off. */
	secret = false;
	if ((hint & (IME_HINT_SENSITIVE_DATA | IME_HINT_HIDDEN_TEXT)) != 0U)
		secret = true;
	if (purpose == IME_PURPOSE_PASSWORD || purpose == IME_PURPOSE_PIN)
		secret = true;

	ja_core_set_learning(core, !secret);
}

/*
 * Writes the choices learned since the last save, away from the keys.
 */
static void
engine_save(
	struct ime_engine *engine)
{
	struct ja_core *core;

	core = engine->state;

	/* The user dictionary, by its writer thread. */
	ja_core_save(core);
}

/*
 * Frees the engine.
 */
static void
engine_destroy(
	struct ime_engine *engine)
{
	struct ja_core *core;

	core = engine->state;

	/* The state and its dictionaries. */
	ja_core_close(core);
	free(core);
	engine->state = NULL;
	engine->ops = NULL;
}

/*
 * Gives the on-screen keyboard's words for a reading: the
 * dictionaries' indexes are made the first time, and the words, the
 * reading's own first, go into the list as "WORD\tREADING" lines.
 * Returns the list's length (0 for none; a word that does not fit ends
 * the list).
 */
static size_t
engine_predict(
	struct ime_engine *engine,
	const char *reading,
	char *list,
	size_t size)
{
	struct ja_prediction predictions[JA_PREDICT_KEYBOARD_MAX];
	struct ja_prediction conversions[JA_PREDICT_KEYBOARD_MAX];
	struct ja_prediction words[JA_PREDICT_KEYBOARD_MAX];
	const struct ja_predict_index *indexes[2];
	const struct ja_user *chosen;
	struct ja_core *core;
	size_t count;
	size_t converted;
	size_t word_count;
	size_t used;
	size_t i;
	int written;
	int error;

	/* Nothing yet. */
	core = engine->state;
	if (size == 0U)
		return 0;
	list[0] = '\0';

	/* The dictionaries' indexes, made once (a dictionary whose index cannot be made is left out). */
	if (!core->indexed) {
		core->indexed = true;
		for (i = 0; i < core->lexicon.dict_count && core->index_count < 2U; i++) {
			error = ja_predict_index(core->lexicon.dicts[i], &core->indexes[core->index_count]);
			if (error == 0)
				core->index_count++;
		}
	}

	/* The words, preferring the table's choices ahead of the existing user dictionary. */
	for (i = 0; i < core->index_count; i++)
		indexes[i] = &core->indexes[i];
	chosen = NULL;
	if (core->convert != NULL && core->chosen_words.slots != NULL)
		chosen = &core->chosen_words;
	count = ja_predict_keyboard(chosen,
				    core->lexicon.user,
				    indexes,
				    core->index_count,
				    reading,
				    strlen(reading),
				    predictions,
				    JA_PREDICT_KEYBOARD_MAX);

	/*
	 * The reading converted whole as the Space key converts it (with its
	 * okurigana, which the predictions leave out), the first few
	 * before the predictions and the rest after them; a word in both is
	 * offered once, with the prediction's reading so that it is learned.
	 */
	converted = engine_convert_reading(core, reading, conversions, JA_PREDICT_KEYBOARD_MAX);
	word_count = 0;
	for (i = 0; i < converted && i < ENGINE_KEYBOARD_CONVERSIONS; i++)
		engine_word_add(words, &word_count, JA_PREDICT_KEYBOARD_MAX, conversions[i].text, conversions[i].reading);
	for (i = 0; i < count; i++)
		engine_word_add(words, &word_count, JA_PREDICT_KEYBOARD_MAX, predictions[i].text, predictions[i].reading);
	for (i = ENGINE_KEYBOARD_CONVERSIONS; i < converted; i++)
		engine_word_add(words, &word_count, JA_PREDICT_KEYBOARD_MAX, conversions[i].text, conversions[i].reading);

	/* One line each, while they fit. */
	used = 0;
	for (i = 0; i < word_count; i++) {
		written = snprintf(list + used, size - used, "%s\t%s\n", words[i].text, words[i].reading);
		if (written < 0 || (size_t)written >= size - used) {
			list[used] = '\0';
			break;
		}

		/* The line is in. */
		used += (size_t)written;
	}

	/* The length. */
	return used;
}

/*
 * Converts a reading of the on-screen keyboard whole, as the Space key
 * converts a composition: split into segments, each with its
 * okurigana and particles (engine_convert_units).  The readings given are
 * empty (a conversion is not learned as a word).  Returns how many were
 * written into out, 0 for a reading that is not all kana, does not fit,
 * or without memory.
 */
static size_t
engine_convert_reading(
	struct ja_core *core,
	const char *reading,
	struct ja_prediction *out,
	size_t max)
{
	struct ja_unit *units;
	struct ja_text *text;
	struct ja_segment *segment;
	size_t count;

	/* The reading's units. */
	units = calloc(JA_UNITS_MAX, sizeof(*units));
	if (units == NULL)
		return 0;

	/* The segmenter's text. */
	text = malloc(sizeof(*text));
	if (text == NULL) {
		free(units);
		return 0;
	}

	/* One segment at a time. */
	segment = malloc(sizeof(*segment));
	if (segment == NULL) {
		free(text);
		free(units);
		return 0;
	}

	/* The conversion, and the room it used given back. */
	count = engine_convert_units(core, reading, units, text, segment, out, max);
	free(segment);
	free(text);
	free(units);

	/* Drops conversion scratch after an on-screen keyboard lookup inside a secret field. */
	if (!core->learning)
		ja_convert_clear_scratch(core->convert);

	/* Succeeded: the conversions written. */
	return count;
}

/*
 * Converts a reading into the room given: one segment gives its
 * candidates (but the reading itself in hiragana), more give one sentence
 * of their first candidates.  Returns how many were written into out.
 */
static size_t
engine_convert_units(
	struct ja_core *core,
	const char *reading,
	struct ja_unit *units,
	struct ja_text *text,
	struct ja_segment *segment,
	struct ja_prediction *out,
	size_t max)
{
	struct ja_convert_walk walk;
	struct ja_span span;
	struct ja_left left;
	char left_surface[IME_CANDIDATE_MAX];
	char sentence[IME_CANDIDATE_MAX];
	const char *first;
	size_t length;
	size_t at;
	size_t used;
	size_t unit_count;
	size_t span_count;
	size_t count;
	size_t word;
	size_t i;
	uint32_t code;
	uint32_t right;
	bool kana;
	bool has_next;
	int order;

	/* The reading's characters: all kana (hiragana and the long vowel mark), as many as a composition holds. */
	length = strlen(reading);
	unit_count = 0;
	for (at = 0; at < length; at += used) {
		used = ja_utf8_decode(reading + at, length - at, &code);
		if (used == 0U || unit_count >= JA_UNITS_MAX)
			return 0;
		kana = ja_is_hiragana(code);
		if (!kana && code != 0x30fcU)
			return 0;
		units[unit_count].code = code;
		units[unit_count].kind = JA_UNIT_KANA;
		unit_count++;
	}

	/* Nothing to convert. */
	if (unit_count == 0U)
		return 0;

	/* Takes the first span of the walk with an empty left context. */
	ja_text_build(text, units, unit_count);
	ja_convert_walk_begin(&walk, 0U);
	memset(&left, 0, sizeof(left));
	has_next = ja_convert_walk_next(core, text, &walk, &left, JA_UNITS_MAX, &span, &right);
	if (!has_next)
		return 0;

	/* One segment covering the whole reading: each of its candidates, the reading as typed left out. */
	count = 0;
	if (span.end == unit_count) {
		segment->start = span.start;
		segment->end = span.end;
		ja_convert_candidates(core, text, (enum ja_span_source)span.source, &left, 0U, ENGINE_CANDIDATES_LIMIT, segment);
		for (i = 0; i < segment->candidate_count && count < max; i++) {
			order = strcmp(segment->candidates[i], reading);
			if (order == 0)
				continue;
			engine_word_add(out, &count, max, segment->candidates[i], "");
		}

		/* Succeeded: the segment's candidates. */
		return count;
	}

	/* More: keeps the first span already taken, then walks each following span with updated left context. */
	used = 0;
	span_count = 0;
	while (has_next) {
		segment->start = span.start;
		segment->end = span.end;
		ja_convert_candidates(core, text, (enum ja_span_source)span.source, &left, right, ENGINE_KEYBOARD_MULTI_LIMIT, segment);
		first = text->bytes + text->offsets[segment->start];
		word = text->offsets[segment->end] - text->offsets[segment->start];
		if (segment->candidate_count != 0U) {
			first = segment->candidates[0];
			word = strlen(first);
		}

		/* A sentence too long for a candidate. */
		if (used + word >= sizeof(sentence))
			return 0;
		memcpy(sentence + used, first, word);
		used += word;
		span_count++;

		/* Stops at the end of the reading; otherwise updates left context and takes the next span. */
		if (span.end >= unit_count || span_count >= JA_UNITS_MAX)
			break;

		ja_convert_segment_left(text, segment, &left, left_surface);
		has_next = ja_convert_walk_next(core, text, &walk, &left, JA_UNITS_MAX - span_count, &span, &right);
	}

	/* The sentence, unless it is the reading as typed. */
	sentence[used] = '\0';
	order = strcmp(sentence, reading);
	if (order != 0)
		engine_word_add(out, &count, max, sentence, "");

	/* Succeeded: the sentence. */
	return count;
}

/*
 * Computes the first conversion text for a reading into first (size bytes),
 * carrying left and right word context across spans, to tell whether a
 * keyboard choice differs from the default conversion.
 */
static bool
engine_first_conversion(
	struct ja_core *core,
	const char *reading,
	char *first,
	size_t size)
{
	struct ja_convert_walk walk;
	struct ja_span span;
	struct ja_unit *units;
	struct ja_text *text;
	struct ja_segment *segment;
	struct ja_left left;
	char left_surface[IME_CANDIDATE_MAX];
	const char *piece;
	size_t length;
	size_t at;
	size_t used;
	size_t unit_count;
	size_t span_count;
	size_t written;
	size_t piece_length;
	uint32_t code;
	uint32_t right;
	bool kana;
	bool has_next;
	bool ok;

	/* Allocates working state away from the stack. */
	units = calloc(JA_UNITS_MAX, sizeof(*units));
	if (units == NULL)
		return false;

	text = malloc(sizeof(*text));
	if (text == NULL) {
		free(units);
		return false;
	}

	segment = malloc(sizeof(*segment));
	if (segment == NULL) {
		free(text);
		free(units);
		return false;
	}

	/* Decodes the reading into units, marking hiragana and the long vowel mark as kana. */
	ok = false;
	length = strlen(reading);
	unit_count = 0;
	for (at = 0; at < length; at += used) {
		used = ja_utf8_decode(reading + at, length - at, &code);
		if (used == 0U || unit_count >= JA_UNITS_MAX) {
			unit_count = 0;
			break;
		}
		kana = ja_is_hiragana(code);
		units[unit_count].code = code;
		if (kana || code == 0x30fcU) {
			units[unit_count].kind = JA_UNIT_KANA;
		} else {
			units[unit_count].kind = JA_UNIT_LITERAL;
		}
		unit_count++;
	}

	/* Walks the split and collects each span's first candidate. */
	if (unit_count != 0U) {
		ja_text_build(text, units, unit_count);
		ja_convert_walk_begin(&walk, 0U);
		memset(&left, 0, sizeof(left));
		has_next = ja_convert_walk_next(core, text, &walk, &left, JA_UNITS_MAX, &span, &right);
		if (has_next) {
			written = 0;
			span_count = 0;
			ok = true;
			while (has_next) {
				segment->start = span.start;
				segment->end = span.end;
				ja_convert_candidates(core,
						      text,
						      (enum ja_span_source)span.source,
						      &left,
						      right,
						      ENGINE_KEYBOARD_MULTI_LIMIT,
						      segment);
				piece = text->bytes + text->offsets[segment->start];
				piece_length = text->offsets[segment->end] - text->offsets[segment->start];
				if (segment->candidate_count != 0U) {
					piece = segment->candidates[0];
					piece_length = strlen(piece);
				}
				if (written + piece_length >= size) {
					ok = false;
					break;
				}
				memcpy(first + written, piece, piece_length);
				written += piece_length;
				span_count++;
				if (span.end >= unit_count || span_count >= JA_UNITS_MAX)
					break;

				ja_convert_segment_left(text, segment, &left, left_surface);
				has_next = ja_convert_walk_next(core, text, &walk, &left, JA_UNITS_MAX - span_count, &span, &right);
			}
			if (ok)
				first[written] = '\0';
		}
	}

	free(segment);
	free(text);
	free(units);

	/* Reports failure when the reading could not be converted into first. */
	if (!ok)
		return false;

	/* Succeeded: first holds the default conversion of reading. */
	return true;
}

/*
 * Adds a word of the on-screen keyboard to a list unless it is there
 * already (one there without a reading takes the reading given) or the
 * list is full.
 */
static void
engine_word_add(
	struct ja_prediction *list,
	size_t *count,
	size_t max,
	const char *text,
	const char *reading)
{
	size_t text_length;
	size_t reading_length;
	size_t i;
	int order;

	/* A word listed already: it keeps its place, and gets a reading it lacks. */
	for (i = 0; i < *count; i++) {
		order = strcmp(list[i].text, text);
		if (order != 0)
			continue;
		if (list[i].reading[0] == '\0')
			(void)snprintf(list[i].reading, sizeof(list[i].reading), "%s", reading);
		return;
	}

	/* No room, or a word too long. */
	if (*count >= max)
		return;
	text_length = strlen(text);
	reading_length = strlen(reading);
	if (text_length >= sizeof(list[0].text) || reading_length >= sizeof(list[0].reading))
		return;

	/* Succeeded: the word is last in the list. */
	(void)snprintf(list[*count].text, sizeof(list[*count].text), "%s", text);
	(void)snprintf(list[*count].reading, sizeof(list[*count].reading), "%s", reading);
	(*count)++;
}

/*
 * Tells whether a keyboard reading is short enough and free of sentence-ending
 * marks to also be stored as a standalone clause key.
 */
static bool
engine_reading_allows_clause(
	const char *reading,
	size_t length)
{
	size_t at;
	size_t used;
	size_t units;
	uint32_t code;
	bool is_mark;

	/* Counts UTF-8 characters and rejects any sentence-ending mark or reading past JA_HEADWORD_MAX. */
	units = 0U;
	for (at = 0U; at < length; at += used) {
		used = ja_utf8_decode(reading + at, length - at, &code);
		if (used == 0U)
			return false;

		is_mark = ja_lattice_is_mark(code);
		if (is_mark)
			return false;

		units++;
		if (units > JA_HEADWORD_MAX)
			return false;
	}

	/* Rejects an empty reading. */
	if (units == 0U)
		return false;

	/* Succeeded: reading is eligible for a standalone clause key. */
	return true;
}

/*
 * Learns the word the on-screen keyboard's user chose for a reading, as a
 * choice of the conversion is learned; the file is written
 * with the others' later.
 */
static void
engine_learn(
	struct ime_engine *engine,
	const char *reading,
	const char *word)
{
	struct ja_core *core;
	char first[IME_CANDIDATE_MAX];
	char key[IME_CANDIDATE_MAX];
	const char *tab;
	size_t reading_length;
	size_t key_length;
	bool composing;
	bool has_first;
	bool same_first;
	bool allows_clause;
	bool has_clause_key;
	int differs;
	int error;
	int clause_error;

	/* Never learns in a secret field, nor while characters typed in one are composed. */
	core = engine->state;
	composing = ja_core_composing(core);
	if (core->learning != core->field_learning && !composing)
		engine_forget_secret(core);
	if (!core->learning)
		return;

	/* Refuses missing or empty inputs. */
	if (reading == NULL || word == NULL)
		return;

	reading_length = strlen(reading);
	if (reading_length == 0U)
		return;

	/* With an open table, writes chosen_words under reading and standalone clause key, or <TAB>reading when unchanged. */
	if (core->convert != NULL) {
		if (core->chosen_words.slots == NULL)
			return;

		tab = memchr(reading, '\t', reading_length);
		if (tab != NULL)
			return;

		/* Checks whether the chosen word matches the default conversion of reading. */
		has_first = engine_first_conversion(core, reading, first, sizeof(first));
		same_first = false;
		if (has_first) {
			differs = strcmp(first, word);
			if (differs == 0)
				same_first = true;
		}

		/* Uses a tab-prefixed key for the default conversion so conversion stays unchanged. */
		if (same_first) {
			if (1U + reading_length >= sizeof(key))
				return;
			key[0] = '\t';
			memcpy(key + 1U, reading, reading_length);
			error = ja_user_learn(&core->chosen_words, key, 1U + reading_length, word, NULL);
			if (error == 0)
				core->user_unsaved = true;
			return;
		}

		/* Writes reading first, then the standalone clause key, then refreshes reading so the clause key evicts first. */
		error = ja_user_learn(&core->chosen_words, reading, reading_length, word, NULL);
		if (error != 0)
			return;

		allows_clause = engine_reading_allows_clause(reading, reading_length);
		if (allows_clause) {
			has_clause_key = ja_convert_clause_key(NULL,
							       reading,
							       reading_length,
							       false,
							       "\t",
							       key,
							       &key_length);
			if (has_clause_key) {
				clause_error = ja_user_learn(&core->chosen_words, key, key_length, word, NULL);
				if (clause_error == 0)
					(void)ja_user_learn(&core->chosen_words, reading, reading_length, word, NULL);
			}
		}

		core->user_unsaved = true;
		return;
	}

	/* Without a table, learns into the existing user dictionary when it is open. */
	if (core->lexicon.user == NULL)
		return;

	/* The choice first for its reading. */
	error = ja_user_learn(&core->user, reading, reading_length, word, NULL);
	if (error == 0)
		core->user_unsaved = true;
}

/*
 * Wipes what is left in memory of characters composed in secret, once none
 * is composed any more, and learns again if the field allows it.
 */
static void
engine_forget_secret(
	struct ja_core *core)
{
	/* The characters, the segments made from them, and the word kept from the last commit. */
	memset(core->units, 0, sizeof(core->units));
	memset(core->segments, 0, JA_UNITS_MAX * sizeof(core->segments[0]));
	memset(&core->left, 0, sizeof(core->left));
	ja_convert_clear_scratch(core->convert);

	/* The next composition is learned unless the field is secret. */
	core->learning = core->field_learning;
}

/*
 * Reads one byte of every page of the open table once, on a thread of its own.
 */
static void
engine_touch_model(
	void *argument)
{
	const struct ja_model *model;

	/* Faults in the table's pages without holding up key handling. */
	model = argument;
	ja_model_touch(model);
}
