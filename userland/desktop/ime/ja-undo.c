/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Taking back a commit.
 *
 * Each commit is kept as a record of what was composed and what the
 * application was given; the newest few can be taken back, one at a time.
 * A commit can be taken back only while the application reports that the
 * text before its cursor still ends with what that commit gave it, and what
 * the commit left of its last segment is still unchanged, with nothing
 * composed, in a conversion nothing was typed into, or on kana that an undo
 * gave back and nothing has touched since: then the engine
 * asks for that text to be taken away, composes its characters again and
 * takes back what it taught the user dictionary.  Nothing is recorded in a
 * field whose text is secret, and every record is dropped when the field or
 * the input language changes, or a key goes on to the application.
 */

#include "ja.h"

#include <stdlib.h>
#include <string.h>

static struct ja_undo_record *undo_newest(const struct ja_core *core);
static bool undo_text_matches(const struct ja_core *core, const struct ja_undo_record *record);
static bool undo_rest_matches(const struct ja_core *core, const struct ja_undo_record *record);
static void undo_unlearn(struct ja_core *core, const struct ja_undo_record *record);
static void undo_compose(struct ja_core *core, const struct ja_undo_record *record);
static void undo_prepend(struct ja_core *core, const struct ja_undo_record *record);
static void undo_segment_kana(struct ja_core *core);
static void undo_convert(struct ja_core *core, const struct ja_undo_record *record, struct ja_text *text, bool restored);
static void undo_show(struct ja_core *core, const struct ja_text *text, struct ja_segment *segment, const struct ja_undo_record *record, const struct ja_undo_segment *kept);

/*
 * Makes the room for the records; without memory no commit can be taken
 * back.
 */
void
ja_undo_open(
	struct ja_core *core)
{
	/* The ring, empty. */
	core->undo.records = calloc(JA_UNDO_MAX, sizeof(core->undo.records[0]));
	core->undo.next = 0;
	core->undo.count = 0;
}

/*
 * Drops the records and frees their room.
 */
void
ja_undo_close(
	struct ja_core *core)
{
	/* The text held goes with them. */
	ja_undo_discard(core);
	free(core->undo.records);
	core->undo.records = NULL;
}

/*
 * Keeps what a commit is about to take: the first unit_count characters and
 * the first segment_count segments of the conversion (none for a composition
 * committed as it is).
 *
 * Returns the record to end after the commit, or NULL when the commit cannot
 * be taken back; older commits are then dropped, since they are no longer the
 * newest.
 */
struct ja_undo_record *
ja_undo_begin(
	struct ja_core *core,
	size_t segment_count,
	size_t unit_count)
{
	struct ja_undo_record *record;
	struct ja_undo_segment *kept;
	const struct ja_segment *segment;
	char shown[JA_SEGMENT_TEXT_MAX];
	size_t length;
	size_t i;

	/* The next character typed is after this commit. */
	core->typed = false;
	core->restored = false;

	/* A commit of nothing changes no text. */
	if (unit_count == 0U)
		return NULL;

	/* Nothing is kept in a secret field, or without memory. */
	if (core->undo.records == NULL || !core->learning) {
		ja_undo_discard(core);
		return NULL;
	}

	/* The next record of the ring; the oldest one goes when every one is in use. */
	record = &core->undo.records[core->undo.next];
	if (core->undo.count == JA_UNDO_MAX)
		core->undo.count--;

	/* The record holds the word before, the characters and the segments. */
	memset(record, 0, sizeof(*record));
	record->left = core->left;
	memcpy(record->units, core->units, unit_count * sizeof(core->units[0]));
	record->unit_count = unit_count;
	record->segment_count = segment_count;

	/* Each segment with what it shows. */
	for (i = 0; i < segment_count; i++) {
		segment = &core->segments[i];
		length = ja_engine_segment_text(core, segment, shown);
		if (record->shown_length + length + 1U > sizeof(record->shown)) {
			ja_undo_discard(core);
			return NULL;
		}

		/* How the segment was cut, shown and chosen. */
		kept = &record->segments[i];
		kept->start = segment->start;
		kept->end = segment->end;
		kept->form = segment->form;
		kept->form_count = segment->form_count;
		kept->reading = segment->reading;
		kept->unchosen = segment->unchosen;
		kept->chosen = segment->chosen;
		kept->resized = segment->resized;
		kept->shown_at = record->shown_length;
		kept->shown_length = length;

		/* Its shown text, terminated, after those of the segments before. */
		memcpy(record->shown + record->shown_length, shown, length);
		record->shown_length += length + 1U;
	}

	/* Succeeded: the record waits for the commit. */
	return record;
}

/*
 * Ends a record after its commit: the application was given what follows
 * start in the output, and rest_count characters of the last segment are
 * left at the front of the composition.  A commit that did not give all of
 * it (complete false) drops every record.
 */
void
ja_undo_end(
	struct ja_core *core,
	struct ja_undo_record *record,
	const struct ime_output *out,
	size_t start,
	size_t rest_count,
	bool complete)
{
	size_t length;

	/* The commit was not recorded. */
	if (record == NULL)
		return;

	/* A commit the application was not given whole cannot be taken back. */
	length = out->commit_length - start;
	if (!complete ||
	    length == 0U ||
	    length > sizeof(record->given)) {
		ja_undo_discard(core);
		return;
	}

	/* Keeps what was given and what the commit left. */
	memcpy(record->given, out->commit + start, length);
	record->given_length = length;
	record->rest_count = rest_count;
	memcpy(record->rest, core->units, rest_count * sizeof(core->units[0]));

	/* The record is now the newest. */
	core->undo.next = (core->undo.next + 1U) % JA_UNDO_MAX;
	core->undo.count++;
}

/*
 * Drops every record.
 */
void
ja_undo_discard(
	struct ja_core *core)
{
	/* Nothing is held. */
	if (core->undo.records == NULL)
		return;

	/* Empties the ring, with the text its records held. */
	memset(core->undo.records, 0, JA_UNDO_MAX * sizeof(core->undo.records[0]));
	core->undo.next = 0;
	core->undo.count = 0;
}

/*
 * Takes the text around the cursor the application reports (NULL when it
 * reports none): what is before the cursor, as much as one message carries.
 */
void
ja_undo_surrounding(
	struct ja_core *core,
	const char *text,
	uint32_t cursor,
	uint32_t anchor)
{
	size_t length;
	size_t end;
	size_t start;

	/* Nothing is known until a text is taken, and a secret field's text is not kept. */
	core->before_known = false;
	core->before_length = 0;
	if (!core->learning) {
		memset(core->before, 0, sizeof(core->before));
		return;
	}

	/* No text, or a selection, which a commit would replace. */
	if (text == NULL || cursor != anchor)
		return;

	/* A cursor outside the text tells nothing. */
	length = strlen(text);
	if (cursor > length)
		return;

	/* The text before the cursor ends at it. */
	end = cursor;

	/* The room keeps the text nearest the cursor. */
	start = 0;
	if (end > sizeof(core->before))
		start = end - sizeof(core->before);

	/* Keeps it. */
	core->before_length = end - start;
	memcpy(core->before, text + start, core->before_length);
	core->before_known = true;
}

/*
 * Follows what the engine does to the application's text, so that a second
 * commit or undo need not wait for the application's report.
 */
void
ja_undo_follow(
	struct ja_core *core,
	const struct ime_output *out)
{
	size_t length;
	size_t drop;

	/* A text the application does not report cannot be followed. */
	if (!core->before_known)
		return;

	/* Takes away what an undo removes, then adds what is committed. */
	if (out->delete_before >= core->before_length)
		core->before_length = 0;
	else
		core->before_length -= out->delete_before;

	/* The oldest text makes room for what is committed. */
	length = out->commit_length;
	if (core->before_length + length > sizeof(core->before)) {
		drop = core->before_length + length - sizeof(core->before);
		memmove(core->before, core->before + drop, core->before_length - drop);
		core->before_length -= drop;
	}

	/* Adds the commit at the end. */
	memcpy(core->before + core->before_length, out->commit, length);
	core->before_length += length;
}

/*
 * Takes back the newest commit: its text is removed from the application's
 * (out->delete_before), its characters are composed again in front of what
 * is composed now, and what it taught is taken back.
 *
 * Returns false when it cannot be taken back; the composition and the
 * application's text have then not changed.
 */
bool
ja_core_undo(
	struct ja_core *core,
	struct ime_output *out)
{
	struct ja_undo_record *record;
	struct ja_text *text;
	bool composing;
	bool matches;
	bool restored;

	/* There must be a commit to take back. */
	record = undo_newest(core);
	if (record == NULL)
		return false;

	/* Only with nothing composed, in a conversion nothing was typed into, or on kana an undo gave back. */
	composing = ja_core_composing(core);
	if (composing &&
	    core->converting &&
	    core->typed)
		return false;

	/* Kana being typed are not put aside for an older commit. */
	if (composing &&
	    !core->converting &&
	    !core->restored)
		return false;

	/* The application's text must end with what the commit gave it. */
	matches = undo_text_matches(core, record);
	if (!matches)
		return false;

	/* What the commit left must be unchanged, and the whole must fit. */
	matches = undo_rest_matches(core, record);
	if (!matches)
		return false;

	/* The composition must hold what comes back. */
	if (record->unit_count + core->unit_count - record->rest_count > JA_UNITS_MAX)
		return false;

	/* It must fit one message: what is shown now, and the commit's text. */
	ja_core_output(core, out);
	if (out->preedit_length + record->given_length >= IME_TEXT_MAX)
		return false;

	/* Memory is taken before anything changes. */
	text = malloc(sizeof(*text));
	if (text == NULL)
		return false;

	/* What the commit taught goes first, so that the candidates come as before it. */
	undo_unlearn(core, record);

	/* Restores the word before the first segment before rebuilding any segments. */
	core->left = record->left;

	/*
	 * A composition committed as it is goes back to being composed, in
	 * front of kana already given back; a conversion is converted again,
	 * taking such kana along as one segment.
	 */
	if (record->segment_count == 0U && core->unit_count == 0U) {
		undo_compose(core, record);
	} else if (record->segment_count == 0U && core->restored) {
		undo_prepend(core, record);
	} else {
		restored = core->restored;
		if (restored)
			undo_segment_kana(core);

		/* Converts the record's characters again in front. */
		undo_convert(core, record, text, restored);
	}

	/* The conversion keeps nothing of the text. */
	free(text);

	/* The application takes the commit's text away. */
	out->delete_before = record->given_length;

	/* The record is used up. */
	memset(record, 0, sizeof(*record));
	core->undo.next = (core->undo.next + JA_UNDO_MAX - 1U) % JA_UNDO_MAX;
	core->undo.count--;
	core->typed = false;

	/* Succeeded: the commit is taken back. */
	return true;
}

/*
 * Gives the newest record, or NULL.
 */
static struct ja_undo_record *
undo_newest(
	const struct ja_core *core)
{
	size_t at;

	/* An empty ring. */
	if (core->undo.records == NULL || core->undo.count == 0U)
		return NULL;

	/* The record before the next one to be written. */
	at = (core->undo.next + JA_UNDO_MAX - 1U) % JA_UNDO_MAX;
	return &core->undo.records[at];
}

/*
 * Tells whether the application's text before the cursor ends with what a
 * record gave it.
 */
static bool
undo_text_matches(
	const struct ja_core *core,
	const struct ja_undo_record *record)
{
	const char *end;
	int different;

	/* The text must be known and long enough. */
	if (!core->before_known || record->given_length > core->before_length)
		return false;

	/* Its end against what was given. */
	end = core->before + core->before_length - record->given_length;
	different = memcmp(end, record->given, record->given_length);
	if (different != 0)
		return false;

	/* The text ends with what the commit gave. */
	return true;
}

/*
 * Tells whether what a commit left is still at the front of the composition,
 * with the same characters typed.
 */
static bool
undo_rest_matches(
	const struct ja_core *core,
	const struct ja_undo_record *record)
{
	const struct ja_unit *now;
	const struct ja_unit *then;
	size_t i;
	int different;

	/* What was left must still be there. */
	if (record->rest_count > core->unit_count)
		return false;

	/* Each character, its kind and the letters that typed it. */
	for (i = 0; i < record->rest_count; i++) {
		now = &core->units[i];
		then = &record->rest[i];
		if (now->code != then->code || now->kind != then->kind)
			return false;

		/* The letters typed for it. */
		different = strncmp(now->raw, then->raw, JA_RAW_MAX);
		if (different != 0)
			return false;
	}

	/* Every character is unchanged. */
	return true;
}

/*
 * Takes back what a commit taught the user dictionary, the last segment
 * first.
 */
static void
undo_unlearn(
	struct ja_core *core,
	const struct ja_undo_record *record)
{
	const struct ja_undo_segment *kept;
	const char *left_clause;
	char reading[JA_SEGMENT_TEXT_MAX];
	char word[IME_CANDIDATE_MAX];
	char clause_key[IME_CANDIDATE_MAX];
	size_t length;
	size_t clause_key_length;
	size_t i;
	size_t j;
	bool has_key;

	/* The newest teaching is taken back first. */
	for (i = record->segment_count; i > 0U; i--) {
		kept = &record->segments[i - 1U];

		/* Table-mode choices are unlearned from chosen_words in reverse order: reading alone, then clause key. */
		if (kept->learned_chosen) {
			if (!kept->change.learned && !kept->left_change.learned)
				continue;

			/* Takes back the reading-only key first using the recorded content slice. */
			if (kept->change.learned &&
			    (size_t)kept->content_bytes != 0U &&
			    (size_t)kept->content_bytes <= kept->shown_length &&
			    (size_t)kept->content_bytes < sizeof(word)) {
				length = 0;
				for (j = 0; j < (size_t)kept->content_units && kept->start + j < kept->end; j++)
					length += ja_utf8_encode(record->units[kept->start + j].code, reading + length);

				/* The word it was learned as, terminated. */
				memcpy(word, record->shown + kept->shown_at, (size_t)kept->content_bytes);
				word[kept->content_bytes] = '\0';
				ja_user_unlearn(&core->chosen_words, reading, length, word, &kept->change);
				core->user_unsaved = true;
			}

			/* Takes back the clause key second using the saved left clause, full reading, and tail. */
			if (kept->left_change.learned &&
			    kept->left_length != 0U &&
			    (size_t)kept->left_at + (size_t)kept->left_length < sizeof(record->left_texts)) {
				length = 0;
				for (j = kept->start; j < kept->end; j++)
					length += ja_utf8_encode(record->units[j].code, reading + length);

				/* The word before it, "^" being the start of the text. */
				left_clause = record->left_texts + kept->left_at;
				if (kept->left_length == 1U && left_clause[0] == '^')
					left_clause = NULL;

				/* Takes it back when the key can be made. */
				has_key = ja_convert_clause_key(left_clause,
								reading,
								length,
								kept->resized,
								kept->key_tail,
								clause_key,
								&clause_key_length);
				if (has_key) {
					ja_user_unlearn(&core->chosen_words,
							clause_key,
							clause_key_length,
							record->shown + kept->shown_at,
							&kept->left_change);
					core->user_unsaved = true;
				}
			}

			continue;
		}

		/* A segment that taught nothing has nothing to take back. */
		if (!kept->change.learned)
			continue;

		/* The reading the choice was learned under in the dictionary-only user table. */
		length = 0;
		for (j = kept->start; j < kept->end; j++)
			length += ja_utf8_encode(record->units[j].code, reading + length);

		/* Takes the choice back from the user's dictionary, to be saved. */
		ja_user_unlearn(&core->user, reading, length, record->shown + kept->shown_at, &kept->change);
		core->user_unsaved = true;
	}
}

/*
 * Composes a record's characters again, when nothing is composed now.
 */
static void
undo_compose(
	struct ja_core *core,
	const struct ja_undo_record *record)
{
	/* The record's characters, with the cursor at the end, as an undo's kana. */
	memcpy(core->units, record->units, record->unit_count * sizeof(core->units[0]));
	core->unit_count = record->unit_count;
	core->caret = core->unit_count;
	core->literal_latch = false;
	core->restored = true;
}

/*
 * Puts a record's characters, committed as they were, in front of the kana
 * an undo gave back, in place of what the commit left of them.
 */
static void
undo_prepend(
	struct ja_core *core,
	const struct ja_undo_record *record)
{
	size_t rest;

	/* What the commit left goes, and the record's characters take its place. */
	rest = record->rest_count;
	memmove(core->units + record->unit_count, core->units + rest, (core->unit_count - rest) * sizeof(core->units[0]));
	memcpy(core->units, record->units, record->unit_count * sizeof(core->units[0]));
	core->unit_count = core->unit_count - rest + record->unit_count;
	core->caret = core->unit_count;
}

/*
 * Makes the kana an undo gave back one segment without candidates, so that
 * a conversion can be put in front of them.  Its candidates depend on the
 * word before it, so undo_convert lists them once that word is back.
 */
static void
undo_segment_kana(
	struct ja_core *core)
{
	/* One segment over all the kana, in focus. */
	memset(&core->segments[0], 0, sizeof(core->segments[0]));
	core->segments[0].end = core->unit_count;
	core->segments[0].reading = true;
	core->segment_count = 1;
	core->focus = 0;
	core->converting = true;
	core->restored = false;
}

/*
 * Puts a record's characters and segments in front of the conversion, in
 * place of what the commit left, with the focus on the first of them.  A
 * composition committed as it is comes back as one segment showing the
 * characters typed.  With restored, the conversion is the one segment
 * undo_segment_kana made of kana, whose candidates are still to be listed.
 */
static void
undo_convert(
	struct ja_core *core,
	const struct ja_undo_record *record,
	struct ja_text *text,
	bool restored)
{
	struct ja_segment *segment;
	const struct ja_undo_segment *kept;
	size_t old_count;
	size_t drop;
	size_t head;
	size_t rest;
	size_t i;
	bool straddles;
	bool kana;

	/* The conversion's segments now, none when nothing is composed. */
	rest = record->rest_count;
	old_count = 0;
	if (core->converting)
		old_count = core->segment_count;

	/* The segments over what the commit left go; one reaching past it keeps the rest of itself. */
	drop = 0;
	while (drop < old_count && core->segments[drop].end <= rest)
		drop++;

	/* A segment that reaches past what was left is cut. */
	straddles = false;
	kana = false;
	if (drop < old_count && core->segments[drop].start < rest) {
		straddles = true;
		kana = core->segments[drop].reading;
	}

	/* The record's characters take the place of what the commit left. */
	memmove(core->units + record->unit_count, core->units + rest, (core->unit_count - rest) * sizeof(core->units[0]));
	memcpy(core->units, record->units, record->unit_count * sizeof(core->units[0]));
	core->unit_count = core->unit_count - rest + record->unit_count;

	/* The record's segments go in front of those kept, which move along. */
	head = record->segment_count;
	if (head == 0U)
		head = 1;

	/* Moves the segments kept along, after the record's. */
	memmove(core->segments + head, core->segments + drop, (old_count - drop) * sizeof(core->segments[0]));
	core->segment_count = head + (old_count - drop);
	for (i = head; i < core->segment_count; i++) {
		segment = &core->segments[i];
		segment->end = segment->end - rest + record->unit_count;

		/* The segment that reached past what was left starts after the record. */
		if (i == head && straddles) {
			segment->start = record->unit_count;
		} else {
			segment->start = segment->start - rest + record->unit_count;
		}
	}

	/* The front is segmented again over the composition as it now is. */
	ja_text_build(text, core->units, core->unit_count);
	if (record->segment_count == 0U) {
		/* One segment over the composition that was committed. */
		ja_engine_fill_segment(core, text, 0, 0, record->unit_count);
		core->segments[0].reading = true;
	} else {
		/* Each segment as it was. */
		for (i = 0; i < record->segment_count; i++) {
			kept = &record->segments[i];
			ja_engine_fill_segment(core, text, i, kept->start, kept->end);
			undo_show(core, text, &core->segments[i], record, kept);
		}
	}

	/* The rest of the straddling segment is converted again, as it was not chosen; kana stay kana. */
	if (straddles) {
		segment = &core->segments[head];
		ja_engine_fill_segment(core, text, head, segment->start, segment->end);
		core->segments[head].unchosen = true;
		core->segments[head].reading = kana;
	} else if (restored && head < core->segment_count) {
		/* Kana kept whole get their candidates after the word now before them, and stay kana. */
		segment = &core->segments[head];
		ja_engine_fill_segment(core, text, head, segment->start, segment->end);
		core->segments[head].reading = true;
	}

	/* A conversion, with the focus on what came back. */
	core->converting = true;
	core->focus = 0;
	core->literal_latch = false;
	core->caret = core->unit_count;
}

/*
 * Shows a segment converted again as it was committed.
 */
static void
undo_show(
	struct ja_core *core,
	const struct ja_text *text,
	struct ja_segment *segment,
	const struct ja_undo_record *record,
	const struct ja_undo_segment *kept)
{
	const char *shown;
	size_t i;
	bool added;
	bool same;

	/* How it was shown and whether the user had chosen or resized it. */
	segment->form = kept->form;
	segment->form_count = kept->form_count;
	segment->unchosen = kept->unchosen;
	segment->chosen = kept->chosen;
	segment->resized = kept->resized;
	segment->reading = kept->reading;

	/* The characters typed show themselves. */
	shown = record->shown + kept->shown_at;
	if (kept->reading || kept->shown_length >= IME_CANDIDATE_MAX)
		return;

	/* What was shown is a candidate, in the place of the last one when the list is full. */
	added = ja_convert_add_candidate(core, text, segment, shown, kept->shown_length);
	if (!added && segment->candidate_count != 0U) {
		segment->candidate_count--;
		(void)ja_convert_add_candidate(core, text, segment, shown, kept->shown_length);
	}

	/* Chooses it. */
	for (i = 0; i < segment->candidate_count; i++) {
		same = ja_bytes_equal(segment->candidates[i], strlen(segment->candidates[i]), shown, kept->shown_length);
		if (same) {
			segment->selected = i;
			break;
		}
	}
}
