/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations that change what is composed a character or a segment at a
 * time, and the forms a segment is written in.
 *
 * Committing one character first commits the segments before the one in
 * focus, since a later character cannot reach the application while earlier
 * ones are held back; deleting leaves those segments converted.  What is
 * left of the segment in focus is converted again when it still is a
 * reading, and kept as it is shown when it is not.  A form asked for again
 * goes on: katakana turns back to hiragana a character at a time from the
 * end, and letters go from as typed to capitals to a capital first letter.
 */

#include "ja.h"

#include <stdlib.h>
#include <string.h>

/* The half-width voiced and semi-voiced marks, which belong to the kana before them. */
#define EDIT_HALF_VOICED	0xff9eU
#define EDIT_HALF_SEMI_VOICED	0xff9fU

/* How many ways the letters typed are written by one form: as typed, in capitals, with a capital first. */
#define EDIT_LETTER_WAYS	3U

static void edit_take_first(struct ja_core *core, struct ime_output *out);
static bool edit_commit_before(struct ja_core *core, struct ime_output *out, struct ja_undo_record *record);
static void edit_rest_reading(struct ja_core *core, struct ja_text *text, size_t count);
static void edit_rest_kana(struct ja_core *core, struct ja_text *text, size_t count, const char *rest, size_t length);
static void edit_rest_shown(struct ja_core *core, const char *rest, size_t length);
static void edit_replace_units(struct ja_core *core, size_t start, size_t count, size_t new_count);
static void edit_remove_segment(struct ja_core *core, size_t index);
static size_t edit_char_length(const char *text, size_t length);
static bool edit_half_mark(uint32_t code);
static bool edit_match_units(const struct ja_core *core, const struct ja_segment *segment, const char *shown, size_t length, size_t *first);
static size_t edit_match_char(const struct ja_core *core, size_t at, size_t end, const char *text, size_t length);
static size_t edit_code_count(const char *text, size_t length);
static unsigned int edit_next_form_count(const struct ja_segment *segment, enum ja_form form);
static size_t edit_form_text(const struct ja_core *core, const struct ja_segment *segment, enum ja_form form, unsigned int count, char *out, size_t size);
static size_t edit_write_letters(const struct ja_core *core, const struct ja_segment *segment, size_t at, enum ja_form form, char *out);
static void edit_capitalize(char *text, size_t length, unsigned int count, bool full);

/*
 * Commits the first character shown: the first character of a composition,
 * or of the segment in focus after the segments before it.  It is not
 * learned.
 */
void
ja_core_commit_char(
	struct ja_core *core,
	struct ime_output *out)
{
	struct ja_undo_record *record;
	char committed[IME_CANDIDATE_MAX];
	char bytes[8];
	size_t committed_length;
	size_t used;
	size_t count;
	size_t start;
	size_t i;
	uint32_t lexeme;
	bool mark;
	bool complete;
	bool overflow;
	int error;

	/* A conversion takes it from the segment in focus. */
	if (core->converting) {
		edit_take_first(core, out);
		return;
	}

	/* The pending letters become characters first. */
	ja_engine_flush_romaji(core);
	if (core->unit_count == 0U)
		return;

	/* The first character, with the half-width voiced marks kept apart after it. */
	count = 1;
	while (count < core->unit_count) {
		mark = edit_half_mark(core->units[count].code);
		if (!mark)
			break;

		/* It goes with the first character. */
		count++;
	}

	/* Commits it as it is, and it leaves the composition. */
	start = out->commit_length;
	record = ja_undo_begin(core, 0, count);
	complete = true;
	committed_length = 0;
	overflow = false;
	for (i = 0; i < count; i++) {
		used = ja_utf8_encode(core->units[0].code, bytes);

		/* Keeps the committed character's UTF-8 bytes when they fit the left-word buffer. */
		if (committed_length + used < sizeof(committed)) {
			memcpy(committed + committed_length, bytes, used);
			committed_length += used;
		} else {
			overflow = true;
		}

		/* Appends the character to the commit output and removes it from the composition. */
		error = ime_output_append_commit(out, bytes, used);
		if (error != 0)
			complete = false;

		/* It leaves the composition, committed or not. */
		ja_engine_remove_unit(core, 0);
	}

	/* Keeps the committed character as the word before what remains, or clears it when nothing remains. */
	if (core->unit_count != 0U && !overflow) {
		lexeme = ja_convert_text_lexeme(committed, committed_length);
		ja_engine_set_left(core, lexeme, committed, committed_length, committed, committed_length);
	} else {
		ja_engine_set_left(core, 0U, NULL, 0U, NULL, 0U);
	}

	/* The cursor stays where it was among the rest. */
	if (core->caret > count) {
		core->caret -= count;
	} else {
		core->caret = 0;
	}

	/* Ends the record of the commit, which left nothing of a segment. */
	ja_undo_end(core, record, out, start, 0, complete);
}

/*
 * Deletes the first character shown of the segment in focus; the other
 * segments stay converted.  Outside a conversion it does nothing.
 */
void
ja_core_delete_char(
	struct ja_core *core)
{
	/* The same step as a commit of it, with nothing given to the application. */
	edit_take_first(core, NULL);
}

/*
 * Deletes the segment in focus with its characters; the others stay
 * converted.  With none left the engine rests with nothing composed.
 */
void
ja_core_delete_focus(
	struct ja_core *core)
{
	struct ja_segment *segment;

	/* Only a conversion has segments. */
	if (!core->converting || core->segment_count == 0U)
		return;

	/* Its characters go, then the segment itself. */
	segment = &core->segments[core->focus];
	edit_replace_units(core, segment->start, segment->end - segment->start, 0);
	edit_remove_segment(core, core->focus);
}

/*
 * Commits the first character shown of the segment in focus, or the last one,
 * after the segments before it, and drops the rest of that segment.  The
 * segments after it stay converted.  The character is not learned.
 */
void
ja_core_commit_edge(
	struct ja_core *core,
	bool last,
	struct ime_output *out)
{
	struct ja_undo_record *record;
	char shown[JA_SEGMENT_TEXT_MAX];
	size_t length;
	size_t used;
	size_t at;
	size_t start;
	uint32_t lexeme;
	bool complete;
	int error;

	/* Only a conversion has segments. */
	if (!core->converting || core->segment_count == 0U)
		return;

	/* The segments before go first; the one in focus is then the first. */
	start = out->commit_length;
	record = ja_undo_begin(core, core->focus + 1U, core->segments[core->focus].end);
	complete = edit_commit_before(core, out, record);

	/* Finds the character at that end of what the segment shows. */
	length = ja_engine_segment_text(core, &core->segments[core->focus], shown);
	at = 0;
	used = edit_char_length(shown, length);
	if (last) {
		/* Steps over the characters until the one that reaches the end. */
		while (at + used < length) {
			at += used;
			used = edit_char_length(shown + at, length - at);
		}
	}

	/* Commits the edge character alone. */
	error = ime_output_append_commit(out, shown + at, used);
	if (error != 0)
		complete = false;

	/* Keeps the committed character's class before any remaining segments, then drops the segment. */
	lexeme = ja_convert_text_lexeme(shown + at, used);
	ja_engine_set_left(core, lexeme, shown + at, used, shown + at, used);
	ja_core_delete_focus(core);
	ja_undo_end(core, record, out, start, 0, complete);
}

/*
 * Gives the segment in focus in one form (hiragana, katakana, half-width
 * katakana, or the letters typed in full or half width).  Called while
 * composing, it first makes the whole composition one segment.  The same
 * form asked for again goes on to its next way of writing.
 */
void
ja_core_apply_form(
	struct ja_core *core,
	enum ja_form form)
{
	struct ja_segment *segment;
	struct ja_text *text;
	char written[IME_CANDIDATE_MAX];
	unsigned int count;
	size_t length;
	size_t i;
	bool added;
	bool same;

	/* A composition becomes one segment first. */
	core->restored = false;
	if (!core->converting) {
		ja_engine_flush_romaji(core);

		/* Nothing is composed to give a form to. */
		if (core->unit_count == 0U)
			return;

		/* Reads the composition as the segmenter does. */
		text = malloc(sizeof(*text));
		if (text == NULL)
			return;

		/* Makes the whole of it one segment, in focus. */
		ja_text_build(text, core->units, core->unit_count);
		ja_engine_fill_segment(core, text, 0, 0, core->unit_count);
		free(text);
		core->segment_count = 1;
		core->focus = 0;
		core->converting = true;
		core->literal_latch = false;
	}

	/* Writes the segment in the form, in the next way when it has it already. */
	segment = &core->segments[core->focus];
	count = edit_next_form_count(segment, form);
	length = edit_form_text(core, segment, form, count, written, sizeof(written));
	if (length == 0U)
		return;

	/* Makes the form one of the candidates and describes it when a table is open. */
	added = ja_convert_add_candidate(core, NULL, segment, written, length);
	if (!added)
		return;

	/* A segment showing the characters typed gives them up for the form, which is a choice. */
	segment->reading = false;
	segment->unchosen = false;
	segment->chosen = true;
	segment->form = form;
	segment->form_count = count;

	/* Chooses it. */
	for (i = 0; i < segment->candidate_count; i++) {
		same = ja_bytes_equal(segment->candidates[i], strlen(segment->candidates[i]), written, length);
		if (same) {
			segment->selected = i;
			break;
		}
	}
}

/*
 * Takes the first character shown off the segment in focus, committing it
 * into an output (after the segments before) or, without one, deleting it.
 */
static void
edit_take_first(
	struct ja_core *core,
	struct ime_output *out)
{
	char shown[JA_SEGMENT_TEXT_MAX];
	const struct ja_segment *segment;
	struct ja_undo_record *record;
	struct ja_text *text;
	size_t length;
	size_t first;
	size_t first_units;
	size_t units;
	size_t rest_count;
	size_t start;
	size_t total;
	size_t focus_end;
	uint32_t lexeme;
	bool reading;
	bool matched;
	bool complete;
	int error;

	/* Only a conversion has segments. */
	if (!core->converting || core->segment_count == 0U)
		return;

	/* What the segment shows, its first character, and how it matches the characters typed. */
	segment = &core->segments[core->focus];
	length = ja_engine_segment_text(core, segment, shown);
	first = edit_char_length(shown, length);
	units = segment->end - segment->start;
	first_units = 0;
	matched = edit_match_units(core, segment, shown, length, &first_units);
	reading = segment->reading;

	/* A remainder kept as shown must fit the composition before anything is committed. */
	rest_count = edit_code_count(shown + first, length - first);
	if (!matched && core->unit_count - units + rest_count > JA_UNITS_MAX)
		return;

	/* Memory is taken before anything changes, so that running out changes nothing. */
	text = NULL;
	if (matched && first < length) {
		text = malloc(sizeof(*text));
		if (text == NULL)
			return;
	}

	/* A commit takes the segments before first, and then its character. */
	record = NULL;
	complete = true;
	start = 0;
	if (out != NULL) {
		start = out->commit_length;
		record = ja_undo_begin(core, core->focus + 1U, segment->end);
		complete = edit_commit_before(core, out, record);
		error = ime_output_append_commit(out, shown, first);
		if (error != 0)
			complete = false;

		/* Keeps the committed character's class before what remains. */
		lexeme = ja_convert_text_lexeme(shown, first);
		ja_engine_set_left(core, lexeme, shown, first, shown, first);
	}

	/* What the segment in focus and those after it hold, for what of the former is left. */
	total = core->unit_count;
	focus_end = core->segments[core->focus].end;

	/*
	 * The last character takes the segment with it.  A reading keeps the
	 * rest as typed, and characters shown one for one with those typed
	 * (kana in either script, marks) lose theirs and are converted again;
	 * anything else (a word in other characters) has no reading per
	 * character, so the rest stays as shown.
	 */
	if (first >= length) {
		ja_core_delete_focus(core);
	} else if (reading) {
		edit_rest_reading(core, text, first_units);
	} else if (matched) {
		edit_rest_kana(core, text, first_units, shown + first, length - first);
	} else {
		edit_rest_shown(core, shown + first, length - first);
	}

	/* The reading of the rest is no longer needed. */
	free(text);

	/* Only the segment in focus changed; what it has left is at the front. */
	if (out != NULL)
		ja_undo_end(core, record, out, start, core->unit_count - (total - focus_end), complete);
}

/*
 * Commits the segments before the one in focus and drops them, which leaves
 * the focus on the first segment.
 */
static bool
edit_commit_before(
	struct ja_core *core,
	struct ime_output *out,
	struct ja_undo_record *record)
{
	size_t count;
	size_t units;
	bool complete;

	/* Nothing is before the first segment. */
	count = core->focus;
	if (count == 0U)
		return true;

	/* Commits and learns them, then moves the rest to the front. */
	complete = ja_engine_commit_segments(core, count, out, record);
	units = core->segments[count - 1U].end;
	ja_engine_drop_front(core, count, units);
	return complete;
}

/*
 * Takes the first character's units off a segment showing the characters
 * typed; it keeps showing them.
 */
static void
edit_rest_reading(
	struct ja_core *core,
	struct ja_text *text,
	size_t count)
{
	struct ja_segment *segment;
	size_t start;
	size_t end;

	/* The character leaves the composition. */
	segment = &core->segments[core->focus];
	start = segment->start;
	end = segment->end - count;
	edit_replace_units(core, start, count, 0);

	/* The segment over the rest still shows the characters typed. */
	ja_text_build(text, core->units, core->unit_count);
	ja_engine_fill_segment(core, text, core->focus, start, end);
	core->segments[core->focus].reading = true;
}

/*
 * Takes the first character's units off a segment shown one for one with
 * the characters typed, converts the shorter span and chooses what is still
 * shown, so that the script stays.  Nothing was chosen, so it is not
 * learned until it is.
 */
static void
edit_rest_kana(
	struct ja_core *core,
	struct ja_text *text,
	size_t count,
	const char *rest,
	size_t length)
{
	struct ja_segment *segment;
	size_t start;
	size_t end;
	size_t i;
	bool added;
	bool same;

	/* The character leaves the composition. */
	segment = &core->segments[core->focus];
	start = segment->start;
	end = segment->end - count;
	edit_replace_units(core, start, count, 0);

	/* The segment over the rest, with its own candidates. */
	ja_text_build(text, core->units, core->unit_count);
	ja_engine_fill_segment(core, text, core->focus, start, end);
	core->segments[core->focus].unchosen = true;

	/* A rest too long for a candidate is what the characters typed show. */
	segment = &core->segments[core->focus];
	segment->selected = 0;
	segment->presses = 0;
	if (length >= IME_CANDIDATE_MAX) {
		segment->candidate_count = 0;
		return;
	}

	/* The rest becomes a candidate, in the place of the last one when the list is full. */
	added = ja_convert_add_candidate(core, text, segment, rest, length);
	if (!added && segment->candidate_count != 0U) {
		segment->candidate_count--;
		(void)ja_convert_add_candidate(core, text, segment, rest, length);
	}

	/* Chooses it. */
	for (i = 0; i < segment->candidate_count; i++) {
		same = ja_bytes_equal(segment->candidates[i], strlen(segment->candidates[i]), rest, length);
		if (same) {
			segment->selected = i;
			break;
		}
	}
}

/*
 * Replaces the characters of the segment in focus by those shown after the
 * first, kept as they are and offered alone.
 */
static void
edit_rest_shown(
	struct ja_core *core,
	const char *rest,
	size_t length)
{
	struct ja_segment *segment;
	struct ja_unit *unit;
	uint32_t code;
	uint32_t half;
	size_t start;
	size_t count;
	size_t used;
	size_t at;
	size_t i;

	/* Makes room for one character of the composition per character shown. */
	segment = &core->segments[core->focus];
	start = segment->start;
	count = edit_code_count(rest, length);
	edit_replace_units(core, start, segment->end - segment->start, count);

	/* Each is a literal; a letter or mark of ASCII, in either width, keeps the key that types it. */
	at = 0;
	for (i = 0; i < count; i++) {
		used = ja_utf8_decode(rest + at, length - at, &code);
		at += used;

		/* The character as it is shown. */
		unit = &core->units[start + i];
		memset(unit, 0, sizeof(*unit));
		unit->code = code;
		unit->kind = JA_UNIT_LITERAL;

		/* The letter a full-width or a half-width form was typed with. */
		half = ja_engine_half_mark(code);
		if (half < 0x80U)
			unit->raw[0] = (char)half;
	}

	/* The segment over them offers only what is shown. */
	segment = &core->segments[core->focus];
	segment->end = start + count;
	segment->candidate_count = 0;
	segment->selected = 0;
	segment->presses = 0;
	segment->reading = false;
	segment->form = JA_FORM_NONE;
	segment->form_count = 0;
	segment->unchosen = true;
	segment->chosen = false;
	segment->resized = false;
	(void)ja_convert_add_candidate(core, NULL, segment, rest, length);
}

/*
 * Replaces a run of characters of a conversion by another number of them,
 * which the caller fills, and moves the segments after it along.
 */
static void
edit_replace_units(
	struct ja_core *core,
	size_t start,
	size_t count,
	size_t new_count)
{
	struct ja_segment *segment;
	size_t i;

	/* A spelling cut by the run no longer stands for the characters left of it. */
	ja_engine_forget_letters(core, start, count);

	/* The characters after the run move to their new place. */
	memmove(core->units + start + new_count, core->units + start + count,
		(core->unit_count - start - count) * sizeof(core->units[0]));
	core->unit_count = core->unit_count - count + new_count;

	/* The segments after the run count from the new places. */
	for (i = 0; i < core->segment_count; i++) {
		segment = &core->segments[i];
		if (segment->start < start + count)
			continue;

		/* The others move by the change in the number of characters. */
		segment->start = segment->start - count + new_count;
		segment->end = segment->end - count + new_count;
	}

	/* A conversion's cursor is at the end, where going back to the kana puts it. */
	core->caret = core->unit_count;
}

/*
 * Takes a segment out of a conversion.  The focus stays at its place, or
 * goes to the last segment; with none left the engine rests.
 */
static void
edit_remove_segment(
	struct ja_core *core,
	size_t index)
{
	/* The segments after it close up. */
	memmove(core->segments + index, core->segments + index + 1U,
		(core->segment_count - index - 1U) * sizeof(core->segments[0]));
	core->segment_count--;

	/* Nothing is left to convert. */
	if (core->segment_count == 0U) {
		ja_core_clear(core);
		return;
	}

	/* The focus stays within the segments. */
	if (core->focus >= core->segment_count)
		core->focus = core->segment_count - 1U;
}

/*
 * Gives the length of the first character of a text: a code point, with the
 * half-width voiced marks that follow it.
 */
static size_t
edit_char_length(
	const char *text,
	size_t length)
{
	uint32_t code;
	size_t used;
	size_t next;

	/* The code point itself. */
	used = ja_utf8_decode(text, length, &code);

	/* The voiced marks after it belong to it. */
	while (used < length) {
		next = ja_utf8_decode(text + used, length - used, &code);
		if (code != EDIT_HALF_VOICED && code != EDIT_HALF_SEMI_VOICED)
			break;

		/* The mark is part of the character. */
		used += next;
	}

	/* Succeeded: the bytes of the first character. */
	return used;
}

/*
 * Tells whether a code point is a half-width voiced or semi-voiced mark.
 */
static bool
edit_half_mark(
	uint32_t code)
{
	/* The two marks. */
	if (code == EDIT_HALF_VOICED || code == EDIT_HALF_SEMI_VOICED)
		return true;

	/* Anything else. */
	return false;
}

/*
 * Tells whether what a segment shows stands one for one for the characters
 * typed: each shown character is its unit's own, its katakana or half-width
 * form, or the mark in half width.
 *
 * Gives in first how many units the first shown character stands for.
 */
static bool
edit_match_units(
	const struct ja_core *core,
	const struct ja_segment *segment,
	const char *shown,
	size_t length,
	size_t *first)
{
	size_t used;
	size_t taken;
	size_t unit;
	size_t at;

	/* One shown character at a time, each taking its units. */
	unit = segment->start;
	for (at = 0; at < length; at += used) {
		used = edit_char_length(shown + at, length - at);
		taken = edit_match_char(core, unit, segment->end, shown + at, used);
		if (taken == 0U)
			return false;

		/* The first character's units. */
		if (at == 0U)
			*first = taken;

		/* The next shown character starts after them. */
		unit += taken;
	}

	/* Units left over are not stood for by what is shown. */
	if (unit != segment->end)
		return false;

	/* Succeeded: what is shown stands one for one for the characters typed. */
	return true;
}

/*
 * Gives how many units from at, before end, one shown character stands for;
 * 0 when it stands for none.
 */
static size_t
edit_match_char(
	const struct ja_core *core,
	size_t at,
	size_t end,
	const char *text,
	size_t length)
{
	const char *half;
	uint32_t code;
	uint32_t value;
	uint32_t katakana;
	uint32_t mark;
	size_t used;
	size_t taken;
	size_t done;
	size_t half_length;
	bool same;

	/* Nothing is left to stand for. */
	if (at >= end)
		return 0;

	/* One code point: the unit's own, its katakana or its mark in half width. */
	value = core->units[at].code;
	used = ja_utf8_decode(text, length, &code);
	katakana = ja_to_katakana(value);
	mark = ja_engine_half_mark(value);
	if (used == length &&
	    (code == value ||
	     code == katakana ||
	     code == mark))
		return 1;

	/* The half-width katakana of one unit, with its voiced mark. */
	half = ja_to_half_katakana(value);
	if (half != NULL) {
		half_length = strlen(half);
		same = ja_bytes_equal(half, half_length, text, length);
		if (same)
			return 1;
	}

	/* A half-width kana and its mark kept as units of their own. */
	taken = 0;
	for (done = 0; done < length; done += used) {
		used = ja_utf8_decode(text + done, length - done, &code);
		if (at + taken >= end || core->units[at + taken].code != code)
			return 0;

		/* One unit per code point. */
		taken++;
	}

	/* Succeeded: the units it stands for. */
	return taken;
}

/*
 * Counts the code points of a text.
 */
static size_t
edit_code_count(
	const char *text,
	size_t length)
{
	uint32_t code;
	size_t count;
	size_t used;
	size_t at;

	/* One code point at a time to the end. */
	count = 0;
	for (at = 0; at < length; at += used) {
		used = ja_utf8_decode(text + at, length - at, &code);
		count++;
	}

	/* Succeeded: the number of code points. */
	return count;
}

/*
 * Gives which way a form is written this time: the first, or the next one
 * when the segment already has it.
 */
static unsigned int
edit_next_form_count(
	const struct ja_segment *segment,
	enum ja_form form)
{
	unsigned int count;

	/* A form the segment does not have starts from the first way. */
	if (segment->form != form)
		return 0;

	/* Each form goes on in its own round. */
	switch (form) {
	case JA_FORM_KATAKANA:
		/* One more character in hiragana; after all of them, katakana again. */
		count = segment->form_count + 1U;
		if (count > segment->end - segment->start)
			count = 0;

		/* Reports how many characters stay in hiragana. */
		return count;
	case JA_FORM_FULL_ASCII:
	case JA_FORM_HALF_ASCII:
		return (segment->form_count + 1U) % EDIT_LETTER_WAYS;
	default:
		break;
	}

	/* The other forms have one way. */
	return 0;
}

/*
 * Writes a segment in a form, in one of its ways: for katakana, how many
 * characters at the end stay in hiragana; for the letters, the way of
 * writing them.
 *
 * Returns the length written, 0 when it does not fit.
 */
static size_t
edit_form_text(
	const struct ja_core *core,
	const struct ja_segment *segment,
	enum ja_form form,
	unsigned int count,
	char *out,
	size_t size)
{
	const struct ja_unit *unit;
	const char *half;
	size_t length;
	size_t i;
	size_t half_length;
	uint32_t code;

	/* Writes each character of the span. */
	length = 0;
	for (i = segment->start; i < segment->end; i++) {
		unit = &core->units[i];

		/* Room for the longest thing one character becomes. */
		if (length + JA_RAW_MAX * 4U >= size)
			return 0;

		/* Each form writes the character its own way. */
		switch (form) {
		case JA_FORM_HIRAGANA:
			length += ja_utf8_encode(unit->code, out + length);
			break;
		case JA_FORM_KATAKANA:
			/* The last count characters stay in hiragana. */
			if (i + count >= segment->end) {
				length += ja_utf8_encode(unit->code, out + length);
			} else {
				length += ja_utf8_encode(ja_to_katakana(unit->code), out + length);
			}

			break;
		case JA_FORM_HALF_KATAKANA:
			half = ja_to_half_katakana(unit->code);
			if (half == NULL) {
				code = ja_engine_half_mark(unit->code);
				length += ja_utf8_encode(code, out + length);
				break;
			}

			/* The bytes of the half-width kana, with its mark. */
			half_length = strlen(half);
			memcpy(out + length, half, half_length);
			length += half_length;
			break;
		case JA_FORM_FULL_ASCII:
		case JA_FORM_HALF_ASCII:
			length += edit_write_letters(core, segment, i, form, out + length);
			break;
		default:
			break;
		}
	}

	/* The letters' capitals, over what was written. */
	out[length] = '\0';
	if (form == JA_FORM_FULL_ASCII)
		edit_capitalize(out, length, count, true);
	else if (form == JA_FORM_HALF_ASCII)
		edit_capitalize(out, length, count, false);

	/* Succeeded: the segment in the form, terminated. */
	return length;
}

/*
 * Writes the letters typed for one character of a segment, in full or half
 * width.  A character without letters is written as it is, so that no form
 * loses it, unless its letters are on the first character of its spelling,
 * before it in the segment.  A spelling that goes on past the segment is
 * written as it is on both sides of the boundary, so that no letters are
 * written for a character the other side writes too.
 *
 * Returns the bytes written.
 */
static size_t
edit_write_letters(
	const struct ja_core *core,
	const struct ja_segment *segment,
	size_t at,
	enum ja_form form,
	char *out)
{
	const struct ja_unit *unit;
	const struct ja_unit *before;
	const struct ja_unit *after;
	size_t length;
	size_t i;
	uint32_t code;

	/* A character without letters of its own. */
	unit = &core->units[at];
	if (unit->raw[0] == '\0') {
		for (i = segment->start; unit->joined && i < at; i++) {
			before = &core->units[i];
			if (before->spelling == unit->spelling && before->raw[0] != '\0')
				return 0;
		}

		/* Written as it is. */
		length = ja_utf8_encode(unit->code, out);
		return length;
	}

	/* Its letters also spell a character past the segment, which stays in kana there. */
	for (i = segment->end; i < core->unit_count; i++) {
		after = &core->units[i];
		if (after->joined && after->spelling == unit->spelling) {
			/* Written as it is. */
			length = ja_utf8_encode(unit->code, out);
			return length;
		}
	}

	/* The letters typed for it. */
	length = 0;
	for (i = 0; unit->raw[i] != '\0'; i++) {
		code = (unsigned char)unit->raw[i];
		if (form == JA_FORM_FULL_ASCII)
			code = ja_to_full_ascii(code);

		/* The letter in the width asked for. */
		length += ja_utf8_encode(code, out + length);
	}

	/* Succeeded: the letters written. */
	return length;
}

/*
 * Writes the letters of a text in the way asked: 0 leaves them as typed, 1
 * makes all of them capitals, 2 makes the first a capital and the rest
 * small.  full says the letters are the full-width ones.
 */
static void
edit_capitalize(
	char *text,
	size_t length,
	unsigned int count,
	bool full)
{
	uint32_t code;
	uint32_t letter;
	uint32_t changed;
	size_t used;
	size_t at;
	bool first;
	bool upper;

	/* As typed needs nothing. */
	if (count == 0U)
		return;

	/* Each letter, found by its code, is rewritten in place (a case change keeps its length). */
	first = true;
	for (at = 0; at < length; at += used) {
		used = ja_utf8_decode(text + at, length - at, &code);
		letter = code;
		if (full)
			letter = ja_engine_half_mark(code);

		/* Anything but a letter stays. */
		if (!((letter >= 'a' && letter <= 'z') ||
		      (letter >= 'A' && letter <= 'Z')))
			continue;

		/* A capital, or for the second way only the first letter. */
		upper = true;
		if (count == 2U && !first)
			upper = false;

		/* Any later letter is not the first. */
		first = false;

		/* The same letter in the case asked for. */
		if (upper && letter >= 'a') {
			changed = code - ('a' - 'A');
		} else if (!upper && letter <= 'Z') {
			changed = code + ('a' - 'A');
		} else {
			continue;
		}

		/* Writes it over the letter, the same length. */
		(void)ja_utf8_encode(changed, text + at);
	}
}
