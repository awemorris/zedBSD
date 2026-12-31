/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the changes sessiond keeps for the person at the screen
 * (confirm-rules.h): the reading of the session's lines, whether a change
 * has to be confirmed, the ways to confirm, and the text that lists them.
 *
 * Only the words of a line decide how many secret lines follow it, so that
 * a line that cannot be carried out leaves none of its secrets to be read
 * as a request.
 */

#include "confirm-rules.h"

#include <string.h>

/* How many words of a line are looked at: the verb and the two after it. */
#define CONFIRM_WORDS_KEPT	3U

/* One word of a line: where it starts in the line and how long it is (not ended by a NUL). */
struct confirm_word {
	const char *text;
	size_t length;
};

/*
 * A line taken apart at its spaces: its first words, how many there are in
 * all, and whether one space alone parts each from the next.  Valid only
 * while the line is.
 */
struct confirm_words {
	struct confirm_word word[CONFIRM_WORDS_KEPT];
	unsigned count;
	int single_spaced;
};

/* A way to confirm and its word. */
struct confirm_style {
	unsigned style;
	const char *word;
};

/* The ways, in the order an ASK lists them (the first is shown first). */
static const struct confirm_style confirm_styles[] = {
	{ SESSIOND_CONFIRM_PIN, "pin" },
	{ SESSIOND_CONFIRM_PASSWORD, "password" },
	{ SESSIOND_CONFIRM_RECOVERY, "recovery" },
};

/* The words of a CHANGE's ORIGIN, by enum sessiond_change_origin. */
static const char *const confirm_origins[] = {
	"-",
	"stale",
	"other-program",
};

/* The words of a CHANGE's WHAT, by enum sessiond_change after SESSIOND_CHANGE_NONE. */
static const char *const confirm_changes[] = {
	"pin",
	"secure-pin",
	"secure-pin-changed",
};

static void confirm_split(const char *text, struct confirm_words *words);
static int confirm_word_is(const struct confirm_word *word, const char *text);
static int confirm_word_find(const struct confirm_word *word, const char *const *table, int count);
static unsigned confirm_word_style(const struct confirm_word *word);
static int confirm_word_id(const struct confirm_word *word, uint32_t *id);
static void confirm_read_change(const struct confirm_words *words, struct sessiond_confirm_line *line);
static void confirm_read_confirm(const struct confirm_words *words, struct sessiond_confirm_line *line);
static void confirm_read_give(const struct confirm_words *words, struct sessiond_confirm_line *line);

/*
 * Reads one of the session's lines (without its newline).
 */
void
sessiond_confirm_line_read(
	const char *text,
	struct sessiond_confirm_line *line)
{
	struct confirm_words words;
	int change;
	int confirm;
	int give;

	/* A line about something else until its verb says otherwise. */
	memset(line, 0, sizeof(*line));

	/* The line's words. */
	confirm_split(text, &words);
	if (words.count == 0U)
		return;

	/* The verb is the first word, and it decides how the rest is read. */
	change = confirm_word_is(&words.word[0], "CHANGE");
	confirm = confirm_word_is(&words.word[0], "CONFIRM");
	give = confirm_word_is(&words.word[0], "GIVE");
	if (change) {
		confirm_read_change(&words, line);
	} else if (confirm) {
		confirm_read_confirm(&words, line);
	} else if (give) {
		confirm_read_give(&words, line);
	}
}

/*
 * Tells whether the person signed in or unlocked the screen less than
 * SESSIOND_RECENT_MS ago: recent_ms is when, on the clock of now_ms; 0 and
 * a time to come are never.
 */
int
sessiond_confirm_recent(
	long long now_ms,
	long long recent_ms)
{
	long long age;

	/* Never signed in, or a time that cannot have been. */
	if (recent_ms <= 0LL)
		return 0;
	if (recent_ms > now_ms)
		return 0;

	/* Too long ago. */
	age = now_ms - recent_ms;
	if (age >= SESSIOND_RECENT_MS)
		return 0;

	/* Just now. */
	return 1;
}

/*
 * Tells whether a change from origin has to be confirmed: not one the
 * person asked for just after signing in or unlocking the screen.
 */
int
sessiond_confirm_wanted(
	enum sessiond_change_origin origin,
	long long now_ms,
	long long recent_ms)
{
	int recent;

	/* Only the person's own change may go without asking. */
	if (origin != SESSIOND_ORIGIN_PERSON)
		return 1;

	/* It goes so only just after the person typed a secret. */
	recent = sessiond_confirm_recent(now_ms, recent_ms);
	if (recent)
		return 0;

	/* It has to be confirmed. */
	return 1;
}

/*
 * Gives the ways to confirm (SESSIOND_CONFIRM_* bits) from the styles the
 * account can use now ("pin password", as STYLES tells them): a security
 * key is not one, and an account left with none has its password, or its
 * recovery code when it has no password.
 */
unsigned
sessiond_confirm_styles(
	const char *listed,
	int has_password)
{
	struct confirm_word word;
	unsigned styles;
	size_t start;
	size_t place;

	/* Each word of the list that names a way; the others are passed over. */
	styles = 0U;
	place = 0U;
	while (listed[place] != '\0') {
		/* A space between words. */
		if (listed[place] == ' ') {
			place++;
			continue;
		}

		/* The word up to the next space or the end. */
		start = place;
		while (listed[place] != '\0' && listed[place] != ' ')
			place++;
		word.text = listed + start;
		word.length = place - start;
		styles |= confirm_word_style(&word);
	}

	/* An account with no way left has its password, or its recovery code. */
	if (styles != 0U)
		return styles;
	if (has_password)
		return SESSIOND_CONFIRM_PASSWORD;

	/* It has no password. */
	return SESSIOND_CONFIRM_RECOVERY;
}

/*
 * Writes the ways as an ASK lists them, the one to show first first (the
 * PIN, the password, the recovery code).  Returns the text's length.
 */
size_t
sessiond_confirm_styles_text(
	unsigned styles,
	char *text,
	size_t size)
{
	size_t used;
	size_t length;
	size_t separator;
	size_t index;

	/* The words of the ways given, as long as each still fits whole. */
	used = 0U;
	for (index = 0U; index < sizeof(confirm_styles) / sizeof(confirm_styles[0]); index++) {
		if ((styles & confirm_styles[index].style) == 0U)
			continue;

		/* A space before it, unless it is the first. */
		separator = 0U;
		if (used != 0U)
			separator = 1U;

		/* The list ends before a word that does not fit with its NUL. */
		length = strlen(confirm_styles[index].word);
		if (used + separator + length + 1U > size)
			break;

		/* The space and the word. */
		if (separator != 0U) {
			text[used] = ' ';
			used++;
		}
		memcpy(text + used, confirm_styles[index].word, length);
		used += length;
	}

	/* The end of the list, where there is room for one. */
	if (size > 0U)
		text[used] = '\0';

	/* The list's length. */
	return used;
}

/* Takes a line apart at its spaces; a line that begins with one has no words. */
static void
confirm_split(
	const char *text,
	struct confirm_words *words)
{
	size_t start;
	size_t place;

	/* No words yet, and nothing wrong with the spacing. */
	memset(words, 0, sizeof(*words));
	words->single_spaced = 1;

	/* An empty line, or one that starts with a space, begins no verb. */
	if (text[0] == '\0' || text[0] == ' ')
		return;

	/* Each word in turn. */
	place = 0U;
	for (;;) {
		start = place;
		while (text[place] != '\0' && text[place] != ' ')
			place++;

		/* Only the first words are kept; all are counted. */
		if (words->count < CONFIRM_WORDS_KEPT) {
			words->word[words->count].text = text + start;
			words->word[words->count].length = place - start;
		}
		words->count++;

		/* The line ends with this word. */
		if (text[place] == '\0')
			break;

		/* One space parts words; more of them, or one at the end, is a fault. */
		place++;
		if (text[place] == ' ' || text[place] == '\0')
			words->single_spaced = 0;
		while (text[place] == ' ')
			place++;

		/* Only spaces were left. */
		if (text[place] == '\0')
			break;
	}
}

/* Tells whether a word is the given text. */
static int
confirm_word_is(
	const struct confirm_word *word,
	const char *text)
{
	size_t length;
	int differs;

	/* A word of another length is not it. */
	length = strlen(text);
	if (word->length != length)
		return 0;

	/* Its bytes. */
	differs = memcmp(word->text, text, length);
	if (differs != 0)
		return 0;

	/* It is. */
	return 1;
}

/* Gives a word's place in a table of words, or -1. */
static int
confirm_word_find(
	const struct confirm_word *word,
	const char *const *table,
	int count)
{
	int index;
	int same;

	/* The first of the table's words that it is. */
	for (index = 0; index < count; index++) {
		same = confirm_word_is(word, table[index]);
		if (same)
			return index;
	}

	/* None of them. */
	return -1;
}

/* Gives the way a word names (SESSIOND_CONFIRM_*), or 0. */
static unsigned
confirm_word_style(
	const struct confirm_word *word)
{
	size_t index;
	int same;

	/* The way whose word it is. */
	for (index = 0U; index < sizeof(confirm_styles) / sizeof(confirm_styles[0]); index++) {
		same = confirm_word_is(word, confirm_styles[index].word);
		if (same)
			return confirm_styles[index].style;
	}

	/* It names none. */
	return 0U;
}

/* Reads a change's ID: 1 to 4294967295 in digits alone, the first not 0.  Returns 1 when it is one. */
static int
confirm_word_id(
	const struct confirm_word *word,
	uint32_t *id)
{
	uint32_t value;
	uint32_t digit;
	size_t index;

	/* No sign, no leading zero. */
	if (word->length == 0U)
		return 0;
	if (word->text[0] < '1' || word->text[0] > '9')
		return 0;

	/* Its digits, refused before the number would not fit. */
	value = 0U;
	for (index = 0U; index < word->length; index++) {
		if (word->text[index] < '0' || word->text[index] > '9')
			return 0;
		digit = (uint32_t)(word->text[index] - '0');
		if (value > (UINT32_MAX - digit) / 10U)
			return 0;
		value = value * 10U + digit;
	}

	/* Succeeded: the ID. */
	*id = value;
	return 1;
}

/* Reads CHANGE ORIGIN WHAT, or CHANGE CANCEL; neither has a secret line. */
static void
confirm_read_change(
	const struct confirm_words *words,
	struct sessiond_confirm_line *line)
{
	int cancel;
	int origin;
	int change;

	/* The word after the verb tells a cancel from a change. */
	line->verb = SESSIOND_CONFIRM_VERB_CHANGE;
	cancel = 0;
	if (words->count >= 2U)
		cancel = confirm_word_is(&words->word[1], "CANCEL");

	/* A cancel is those two words and no more. */
	if (cancel) {
		line->verb = SESSIOND_CONFIRM_VERB_CANCEL;
		if (words->count != 2U || !words->single_spaced)
			line->malformed = 1;
		return;
	}

	/* A change is three words. */
	if (words->count != 3U || !words->single_spaced) {
		line->malformed = 1;
		return;
	}

	/* Who it comes from, and what it changes. */
	origin = confirm_word_find(&words->word[1], confirm_origins, (int)(sizeof(confirm_origins) / sizeof(confirm_origins[0])));
	change = confirm_word_find(&words->word[2], confirm_changes, (int)(sizeof(confirm_changes) / sizeof(confirm_changes[0])));
	if (origin < 0 || change < 0) {
		line->malformed = 1;
		return;
	}

	/* Succeeded: the change; SESSIOND_CHANGE_NONE comes before the first word's. */
	line->origin = (enum sessiond_change_origin)origin;
	line->change = (enum sessiond_change)(change + 1);
}

/* Reads CONFIRM ID STYLE, which one secret line follows whether or not it can be carried out. */
static void
confirm_read_confirm(
	const struct confirm_words *words,
	struct sessiond_confirm_line *line)
{
	uint32_t id;
	unsigned style;
	int good;

	/* The verb and its secret line. */
	line->verb = SESSIOND_CONFIRM_VERB_CONFIRM;
	line->secrets = 1U;

	/* Three words. */
	if (words->count != 3U || !words->single_spaced) {
		line->malformed = 1;
		return;
	}

	/* The change's ID and the way. */
	id = 0U;
	good = confirm_word_id(&words->word[1], &id);
	style = confirm_word_style(&words->word[2]);
	if (!good || style == 0U) {
		line->malformed = 1;
		return;
	}

	/* Succeeded: the answer. */
	line->id = id;
	line->style = style;
}

/*
 * Reads GIVE ID pin|account.  The PIN's line follows, and the new
 * password's too when the second word after the verb is account, whether
 * or not the line can be carried out.
 */
static void
confirm_read_give(
	const struct confirm_words *words,
	struct sessiond_confirm_line *line)
{
	uint32_t id;
	int account;
	int pin;
	int good;

	/* The verb and how many secret lines follow it. */
	line->verb = SESSIOND_CONFIRM_VERB_GIVE;
	line->secrets = 1U;
	account = 0;
	if (words->count >= 3U)
		account = confirm_word_is(&words->word[2], "account");
	if (account)
		line->secrets = 2U;

	/* Three words. */
	if (words->count != 3U || !words->single_spaced) {
		line->malformed = 1;
		return;
	}

	/* The change's ID, and what is given. */
	id = 0U;
	good = confirm_word_id(&words->word[1], &id);
	pin = confirm_word_is(&words->word[2], "pin");
	if (!good || (!pin && !account)) {
		line->malformed = 1;
		return;
	}

	/* Succeeded: the new PIN, with a password or not. */
	line->id = id;
	line->account = account;
}
