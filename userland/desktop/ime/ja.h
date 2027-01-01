/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of the Japanese engine.
 *
 * ja-romaji.c turns typed letters into kana; ja-kana.c knows the kana
 * (katakana, half width, rows and consonants); ja-dict.c reads the SKK
 * dictionaries; ja-user.c keeps the choices the user made; ja-inflect.c
 * knows how verbs and adjectives end; ja-segment.c splits a reading into
 * segments and lists each one's candidates; ja-model.c reads the table of
 * words and of what it costs for one to follow another; ja-lattice.c splits
 * and lists candidates through that table; ja-convert.c joins the table and
 * the dictionaries for the engine; ja-engine.c holds what is being
 * composed and the operations on it, ja-edit.c those on one character or
 * segment and the forms, and ja-undo.c keeps the commits that can be taken
 * back; ja-keys.c binds keys to those operations.  Only ja-keys.c knows
 * which key does what, so that another way of converting can replace it
 * alone.
 */

#ifndef IME_JA_H
#define IME_JA_H

#include "engine.h"

/* The most characters one composition holds. */
#define JA_UNITS_MAX		200U

/* The longest run of letters one typed character may stand for. */
#define JA_RAW_MAX		8U

/* The longest reading the dictionaries are looked up with, in characters. */
#define JA_HEADWORD_MAX		16U

/* The largest system dictionary read, and the largest user dictionary. */
#define JA_DICT_SIZE_MAX	(8UL * 1024UL * 1024UL)
#define JA_USER_SIZE_MAX	(1024UL * 1024UL)

/* The most readings the user dictionary keeps, and candidates per reading. */
#define JA_USER_ENTRIES_MAX	10000U
#define JA_USER_CANDIDATES_MAX	8U

/*
 * The room for what a segment shows: its characters as typed, which may be
 * the whole composition, or a candidate, which is shorter than that.
 */
#define JA_SEGMENT_TEXT_MAX	(JA_UNITS_MAX * 4U + 1U)

/* How many commits can be taken back, and room for left-word surfaces across one commit. */
#define JA_UNDO_MAX		8U
#define JA_UNDO_LEFT_MAX	(IME_TEXT_MAX + IME_CANDIDATE_MAX + JA_UNITS_MAX)

/* The characters of the reading after a resized segment that its key holds, and the room for a TAB, them and the NUL. */
#define JA_CLAUSE_FOLLOW_UNITS	2U
#define JA_CLAUSE_TAIL_MAX	(JA_CLAUSE_FOLLOW_UNITS * 4U + 2U)

/*
 * The numbers every table of words gives the same meaning: the word that
 * stands for one the table does not have, the fixed words for a number and
 * a symbol, and the unknown word's class.
 */
#define JA_MODEL_WORD_UNKNOWN	1U
#define JA_MODEL_WORD_NUMBER	2U
#define JA_MODEL_WORD_SYMBOL	3U
#define JA_MODEL_CLASS_UNKNOWN	1U

/* The class of the common noun, which is the first of every table's noun classes. */
#define JA_MODEL_CLASS_NOUN	4U

/*
 * What one character of a composition is.
 *
 * Kana are converted; a literal (a letter typed with shift, a digit, a
 * punctuation mark) is kept as it is and ends any segment it touches.
 */
enum ja_unit_kind {
	JA_UNIT_KANA,
	JA_UNIT_LITERAL
};

/*
 * How a segment is to be written when the user asks for one form of it
 * with a function key rather than for a candidate.  JA_FORM_NONE is that of
 * a segment no form was asked for.
 */
enum ja_form {
	JA_FORM_NONE,
	JA_FORM_HIRAGANA,
	JA_FORM_KATAKANA,
	JA_FORM_HALF_KATAKANA,
	JA_FORM_FULL_ASCII,
	JA_FORM_HALF_ASCII
};

/*
 * One character of what is being composed.
 *
 * The raw letters are the keys that typed it (the "kya" of きゃ is kept
 * on き, and ゃ has none), so that the composition can be given back as
 * the letters typed.  The characters one spelling made share its number,
 * and those after the first are joined to it.
 */
struct ja_unit {
	uint32_t code;
	enum ja_unit_kind kind;
	char raw[JA_RAW_MAX];
	unsigned int spelling;
	bool joined;
};

/*
 * The letters typed that do not yet make a kana.
 *
 * It lives in the engine for as long as the composition does, and is
 * empty between compositions.
 */
struct ja_romaji {
	char pending[JA_RAW_MAX];
	size_t pending_length;
};

/*
 * The characters one romaji step produced.
 */
struct ja_romaji_result {
	struct ja_unit units[JA_RAW_MAX];
	size_t count;
};

/*
 * A composition as the segmenter reads it: its characters in UTF-8, where
 * each one starts, and which are kana.
 *
 * It is built from the composition before each split and not changed
 * while it is read.
 */
struct ja_text {
	char bytes[JA_UNITS_MAX * 4U + 1U];
	size_t length;
	size_t offsets[JA_UNITS_MAX + 1U];
	bool kana[JA_UNITS_MAX];
	size_t unit_count;
};

/*
 * How a verb's or an adjective's candidate conjugates, as the candidate's
 * SKK annotation says (たべr /食べ;一段/, かえr /帰;五段/変え;一段/), or that
 * a noun is written for the forms of する alone (きしゃs /帰社;サ変/), or
 * that it is an adnominal word, which stands before a noun, never changes
 * and takes no particle (ちいさな /小さな;連体詞/).
 *
 * The supplement writes a verb's stem with every kana that does not
 * change, so that its headword letter is the row of the kana that
 * conjugates (五段), the る of an ichidan verb (一段) or the い of an
 * adjective (形容詞); a サ変 noun's headword ends with s.  A candidate without such an annotation, as every
 * one of SKK-JISYO.X is, may take every okurigana the rules know.
 */
enum ja_conjugation {
	JA_CONJUGATION_ANY,
	JA_CONJUGATION_GODAN,
	JA_CONJUGATION_ICHIDAN,
	JA_CONJUGATION_ADJECTIVE,
	JA_CONJUGATION_SURU,
	JA_CONJUGATION_ADNOMINAL
};

/*
 * One headword of an SKK dictionary: the reading (with the consonant of
 * the okurigana for a verb or an adjective) and its candidates as the
 * dictionary writes them ("/a/b/").
 */
struct ja_dict_entry {
	const char *key;
	size_t key_length;
	const char *candidates;
	size_t candidates_length;
};

/*
 * One SKK dictionary read into memory.
 *
 * The file's bytes are kept for the dictionary's lifetime; the entries
 * point into them, in a table hashed by headword.
 */
struct ja_dict {
	char *data;
	size_t size;
	struct ja_dict_entry *slots;
	size_t slot_count;
	size_t entry_count;
	size_t malformed_count;
};

/*
 * One reading the user has converted, and the candidates chosen for it,
 * most recent first.
 */
struct ja_user_entry {
	char *reading;
	char *candidates[JA_USER_CANDIDATES_MAX];
	size_t candidate_count;
	uint64_t stamp;
};

/*
 * What one ja_user_learn changed, for ja_user_unlearn to take it back:
 * whether it recorded anything, whether the entry had the candidate and at
 * what place, and the entry's stamp before.
 */
struct ja_user_change {
	bool learned;
	bool known;
	size_t position;
	uint64_t stamp;
};

/*
 * The user's dictionary of choices.
 *
 * The entries are kept in a table hashed by reading.  The learned
 * choices are written back to the file, which is replaced as a whole,
 * when the engine is told to save and when it closes.  When reading the
 * existing file failed for a reason other than its absence, load_error
 * holds that errno and save_refused stays true so that saving never
 * overwrites the unread file.
 */
struct ja_user {
	char path[1024];
	struct ja_user_entry *slots;
	size_t slot_count;
	size_t entry_count;
	uint64_t stamp;
	size_t malformed_count;
	int load_error;
	bool save_refused;
};

/* The most predictions offered for a reading (one page of the candidate window), and the longest reading kept with one. */
#define JA_PREDICT_MAX		9U

/* The most words offered to the on-screen keyboard for a reading (its candidates' tab). */
#define JA_PREDICT_KEYBOARD_MAX	12U
#define JA_PREDICT_READING_MAX	(JA_HEADWORD_MAX * 4U + 1U)

/*
 * One prediction: a word whose reading starts with what is
 * typed, and that reading (so that the choice can be learned).
 */
struct ja_prediction {
	char text[IME_CANDIDATE_MAX];
	char reading[JA_PREDICT_READING_MAX];
};

/*
 * A dictionary's headwords without okurigana, in the byte order of their
 * readings, for finding every reading that starts with a prefix by a binary
 * search.  The entries are the dictionary's own and live as
 * long as it does.
 */
struct ja_predict_index {
	const struct ja_dict_entry **entries;
	size_t count;
};

/*
 * Everything a reading is looked up in, in the order it is looked up.
 */
struct ja_lexicon {
	const struct ja_user *user;
	const struct ja_dict *dicts[2];
	size_t dict_count;
};

/*
 * What a candidate's words are, as far as the next segment and learning need
 * to know.  The last word's writing reaches the end of the candidate, so
 * that where it starts is enough to give it.  Only a conversion through the
 * table of words fills them.
 */
struct ja_candidate_words {
	/* The last word's number; 0 when the candidate ends a sentence. */
	uint32_t last_lexeme;

	/* The number of the word before the last one (left of the candidate when it has one word); 0 when there is none or it has no number. */
	uint32_t before_lexeme;

	/* Where the last word's writing starts in the candidate, in bytes. */
	uint8_t last_start;

	/* The candidate without the attached words at its end, in bytes. */
	uint8_t content_bytes;

	/* From the candidate's start to the end of the last word that is not attached and was priced after the word before a particle, in bytes; 0 when none. */
	uint8_t across_bytes;

	/* The characters of the reading which that part has. */
	uint8_t content_units;

	/* The class of the first attached word after that part; 0 when nothing follows it. */
	uint16_t attached_class;

	/* The cost of the table's way that wrote a candidate; only the candidates the lattice listed have one. */
	int32_t cost;

	/* Whether that part has a word of the table or of the user's own, not only words the table does not know. */
	bool content_known;

	/* Whether a word in that part is a user-only word matching the newest reading-only choice. */
	bool user_choice;
};

/*
 * One segment of a conversion: where it lies in the composition, its
 * candidates, what each one's words are, and the one chosen.  A segment
 * with reading set shows the characters typed rather than its candidate,
 * after the length of a segment was changed, until it is converted again.
 * form is the form last asked for and form_count the way it was written,
 * which the next asking of the same form goes on from.
 */
struct ja_segment {
	size_t start;
	size_t end;
	char candidates[IME_CANDIDATES_MAX][IME_CANDIDATE_MAX];
	struct ja_candidate_words words[IME_CANDIDATES_MAX];
	size_t candidate_count;
	size_t selected;
	unsigned int presses;
	bool reading;
	enum ja_form form;
	unsigned int form_count;
	/* What it shows was left by taking a character, not chosen: it is not learned until chosen again. */
	bool unchosen;
	/* Whether the user changed this segment's candidate, form, or boundary since it was made. */
	bool chosen;
	/* Whether the user changed this segment's boundary since it was made. */
	bool resized;
};

/*
 * How a span of a split was made: from the dictionaries alone, from the
 * table of words, or from words of the dictionaries kept ahead of the table:
 * everyday words, and a piece typed on its own that the table does not read
 * as one clause that begins with a word it knows.
 */
enum ja_span_source {
	JA_SPAN_DICTIONARY,
	JA_SPAN_TABLE,
	JA_SPAN_EVERYDAY
};

/*
 * A span of a split, as the segmenter hands it back.  A split through the
 * table of words also gives the numbers of its first and last words; a span
 * of the dictionaries has only the first, when the table splits there too.
 * name_no tells that the table begins it with a name that ends with the kana
 * の written 野, and that a particle, a suffix or the like follows (中野です).
 */
struct ja_span {
	size_t start;
	size_t end;
	uint32_t first_lexeme;
	uint32_t last_lexeme;
	uint8_t source;
	bool everyday;
	bool user_choice;
	bool name_no;
};

/*
 * The context left of a range that is converted: the last word's number and
 * writing for the lattice, and the whole preceding segment's writing for
 * clause-key learning.  A NULL surface is the start of a sentence, and both
 * lexeme (0) and clause (NULL) are then empty.
 */
struct ja_left {
	uint32_t lexeme;
	uint32_t before;
	const char *surface;
	const char *clause;
};

/*
 * The context left of the first segment, kept after a part of the composition
 * was committed and cleared when the composition ends.
 */
struct ja_core_left {
	bool present;
	uint32_t lexeme;
	uint32_t before;
	char surface[IME_CANDIDATE_MAX];
	char clause[IME_CANDIDATE_MAX];
};

/*
 * State of a left-to-right walk over a split that recalls learned clause
 * boundaries and re-splits the remainder when a resized boundary is recalled
 * outside the current split's boundaries.
 */
struct ja_convert_walk {
	struct ja_span spans[JA_UNITS_MAX];
	size_t count;	/* how many of spans are filled */
	size_t next;	/* the span to use next */
	size_t start;	/* where the next segment begins */
	size_t budget;	/* how many characters may still be split again */
};

/* The lattice of one table of words and its working memory; only ja-lattice.c sees inside. */
struct ja_lattice;

/* The conversion state over a table of words and its working memory; only ja-convert.c sees inside. */
struct ja_convert;

/* The thread handle that touches the table's pages away from the keys. */
struct kl_thread;

/*
 * How a word of the table is written: a string of the table, the reading
 * as it is, or the reading in katakana.
 */
enum ja_model_surface {
	JA_MODEL_TEXT,
	JA_MODEL_READING,
	JA_MODEL_KATAKANA
};

/*
 * One word that has the reading asked for.
 *
 * It points into the table it came from and is good until that table is
 * closed.
 */
struct ja_model_word {
	/* The word's number, which the connection costs are asked with. */
	uint32_t lexeme;

	/* The word's class, always one of the table's classes. */
	uint32_t word_class;

	/* What the word costs with this reading. */
	uint32_t reading_cost;

	/* Where the word's writing comes from. */
	enum ja_model_surface form;

	/* The writing and its length in bytes (not terminated); NULL and 0 unless the form is JA_MODEL_TEXT. */
	const char *surface;
	size_t surface_length;
};

/*
 * An open table of words: the bytes of the file, the counts of its header
 * and where its parts begin.  A zeroed one is closed.  Only ja-model.c
 * reads the fields.
 *
 * The file behind it is replaced by renaming a new one into its place and
 * is never made shorter while it is open (a mapped page past the new end
 * raises SIGBUS).  The lookups may be called from several threads at once;
 * ja_model_open and ja_model_close must not run at the same time as any
 * other call on the same model.  ja_model_open takes a closed or an
 * uninitialized model.
 */
struct ja_model {
	/* The whole file, mapped or read into memory. */
	const unsigned char *bytes;
	size_t size;
	bool mapped;

	/* The numbers of trie nodes, (word, reading) pairs, words, classes, word pairs and bytes of writings. */
	uint32_t node_count;
	uint32_t pair_count;
	uint32_t lexeme_count;
	uint32_t class_count;
	uint32_t bigram_count;
	uint32_t string_size;

	/* The class after the last noun: the nouns are the classes from JA_MODEL_CLASS_NOUN up to but not including it. */
	uint32_t noun_end;

	/* The numbers of particles, across-particle keys and across-particle pairs; all 0 in a version 1 table. */
	uint32_t particle_count;
	uint32_t across_key_count;
	uint32_t across_count;

	/* Where each part begins, in bytes from the start of the file. */
	uint32_t label_offset;
	uint32_t child_offset;
	uint32_t node_pair_offset;
	uint32_t pair_offset;
	uint32_t lexeme_offset;
	uint32_t string_offset;
	uint32_t class_kind_offset;
	uint32_t connect_offset;
	uint32_t row_offset;
	uint32_t bigram_offset;
	uint32_t particle_offset;
	uint32_t across_key_offset;
	uint32_t across_row_offset;
	uint32_t across_offset;
};

/*
 * One segment of a commit that can be taken back: its characters among the
 * record's, what it showed (in the record's shown text, NUL terminated),
 * how it was shown, whether the user explicitly chose it, and what
 * committing it taught (one key in user, or reading and optional left key
 * in chosen_words).
 */
struct ja_undo_segment {
	size_t start;
	size_t end;
	size_t shown_at;
	size_t shown_length;
	enum ja_form form;
	unsigned int form_count;
	bool reading;
	bool unchosen;
	bool chosen;
	bool resized;
	bool learned_chosen;
	uint8_t content_bytes;
	uint8_t content_units;
	uint16_t left_at;
	uint16_t left_length;
	char key_tail[JA_CLAUSE_TAIL_MAX];
	struct ja_user_change change;
	struct ja_user_change left_change;
};

/*
 * One commit that can be taken back.
 *
 * units and segments are what was composed, from the front as far as the
 * commit reached; a segment committed in part is kept whole.  rest is what
 * the commit left of that segment at the front of the composition, which
 * must still be there unchanged for the commit to be taken back.  A
 * composition committed without a conversion has no segments.  given is the
 * text the application was given.  left is the word before the first
 * segment before the commit.
 */
struct ja_undo_record {
	struct ja_unit units[JA_UNITS_MAX];
	struct ja_unit rest[JA_UNITS_MAX];
	struct ja_undo_segment segments[JA_UNITS_MAX];
	char shown[IME_TEXT_MAX];
	char given[IME_TEXT_MAX];
	char left_texts[JA_UNDO_LEFT_MAX];
	size_t unit_count;
	size_t rest_count;
	size_t segment_count;
	size_t shown_length;
	size_t given_length;
	size_t left_texts_length;
	struct ja_core_left left;
};

/*
 * The commits that can be taken back, the newest before next: a ring of
 * JA_UNDO_MAX records made when the engine opens (NULL without memory).
 */
struct ja_undo {
	struct ja_undo_record *records;
	size_t next;
	size_t count;
};

/*
 * The Japanese engine's state: what is being composed, and, while it is
 * being converted, its segments.
 *
 * It lives for the input method's lifetime.  An empty composition with
 * nothing pending is the resting state between inputs.  user_unsaved
 * says the active learning dictionary's file (chosen_words when a table of
 * words is open, else user) is behind its table: set when a choice is
 * learned or taken back, cleared when ja_core_save hands the text to the
 * writer.
 */
struct ja_core {
	struct ja_unit units[JA_UNITS_MAX];
	size_t unit_count;
	/* Where characters are typed: the index of the character after the cursor, up to unit_count. */
	size_t caret;
	/* The last number given to the characters of one spelling. */
	unsigned int spellings;
	struct ja_romaji romaji;
	bool literal_latch;
	bool converting;
	struct ja_segment *segments;
	size_t segment_count;
	size_t focus;
	struct ja_dict system;
	struct ja_dict supplement;
	bool has_supplement;
	struct ja_user user;
	struct ja_user chosen_words;
	struct ja_lexicon lexicon;
	struct ja_model model;
	struct ja_convert *convert;
	struct kl_thread *touch_thread;
	struct ja_core_left left;
	struct ja_predict_index indexes[2];
	size_t index_count;
	bool indexed;
	/*
	 * Whether what is composed may be learned, and whether the field's text
	 * may.  They differ while characters typed in a secret field are still
	 * composed after the field stopped being secret.
	 */
	bool learning;
	bool field_learning;
	bool user_unsaved;
	/* The commits that can be taken back, and whether a character was typed since the last commit or undo. */
	struct ja_undo undo;
	bool typed;
	/*
	 * Whether what is composed is kana that an undo gave back and that
	 * nothing has touched since, so that the commit before it can be taken
	 * back too.
	 */
	bool restored;
	/*
	 * The application's text before the cursor, followed with what the
	 * engine commits and takes back; known only while the application
	 * reports its text with no selection.
	 */
	char before[IME_TEXT_MAX];
	size_t before_length;
	bool before_known;
	int system_error;
	int supplement_error;
	int user_error;
	int chosen_error;
	int model_error;
};

/* ja-kana.c */
size_t ja_utf8_encode(uint32_t code, char *out);
size_t ja_utf8_decode(const char *text, size_t length, uint32_t *code);
bool ja_bytes_equal(const char *left, size_t left_length, const char *right, size_t right_length);
bool ja_is_hiragana(uint32_t code);
bool ja_starts_no_word(uint32_t code);
bool ja_is_loanword_mark(uint32_t code);
uint32_t ja_to_katakana(uint32_t code);
const char *ja_to_half_katakana(uint32_t code);
uint32_t ja_to_full_ascii(uint32_t code);
char ja_kana_consonant(uint32_t code);
int ja_kana_vowel(uint32_t code);
uint32_t ja_godan_kana(char consonant, int vowel);

/* ja-romaji.c */
void ja_romaji_reset(struct ja_romaji *romaji);
void ja_romaji_feed(struct ja_romaji *romaji, char letter, struct ja_romaji_result *result);
void ja_romaji_flush(struct ja_romaji *romaji, struct ja_romaji_result *result);
bool ja_romaji_backspace(struct ja_romaji *romaji);

/* ja-dict.c */
int ja_dict_load(struct ja_dict *dict, const char *path, size_t size_max);
int ja_dict_load_parts(struct ja_dict *first, struct ja_dict *second, const char *path, size_t size_max, bool *split);
void ja_dict_free(struct ja_dict *dict);
const struct ja_dict_entry *ja_dict_find(const struct ja_dict *dict, const char *key, size_t key_length);
bool ja_dict_next_candidate(const struct ja_dict_entry *entry, size_t *position, const char **candidate, size_t *length);
bool ja_dict_next_conjugated(const struct ja_dict_entry *entry, size_t *position, const char **candidate, size_t *length, enum ja_conjugation *conjugation);

/* ja-user.c */
int ja_user_open(struct ja_user *user, const char *path);
void ja_user_free(struct ja_user *user);
const struct ja_user_entry *ja_user_find(const struct ja_user *user, const char *reading, size_t length);
int ja_user_learn(struct ja_user *user, const char *reading, size_t length, const char *candidate, struct ja_user_change *change);
void ja_user_unlearn(struct ja_user *user, const char *reading, size_t length, const char *candidate, const struct ja_user_change *change);
int ja_user_save(const struct ja_user *user);
int ja_user_save_later(const struct ja_user *user);

/* ja-inflect.c */
void ja_inflect_ends(const struct ja_text *text, size_t stem_end, char consonant, bool adjective, bool *ends);
void ja_inflect_conjugated_ends(const struct ja_text *text, size_t stem_end, char consonant, enum ja_conjugation conjugation, bool *ends);
void ja_inflect_suru_ends(const struct ja_text *text, size_t start, bool *ends);
void ja_inflect_honorific_ends(const struct ja_text *text, size_t start, bool *ends);
void ja_inflect_continuative_ends(const struct ja_text *text, size_t stem_end, char consonant, enum ja_conjugation conjugation, bool *ends);
void ja_inflect_kuru_ends(const struct ja_text *text, size_t start, bool *ends);
void ja_inflect_kana_verb_ends(const struct ja_text *text, size_t start, bool *ends);
size_t ja_inflect_kana_verb_stem(const struct ja_text *text, size_t start, size_t end);
void ja_particle_ends(const struct ja_text *text, size_t start, bool *ends);
bool ja_is_particle(const struct ja_text *text, size_t start, size_t end);
bool ja_text_match(const struct ja_text *text, size_t start, const char *suffix, size_t *end);

/* ja-segment.c */
void ja_text_build(struct ja_text *text, const struct ja_unit *units, size_t unit_count);
size_t ja_segment_split(const struct ja_lexicon *lexicon, const struct ja_text *text, size_t start, struct ja_span *spans, size_t spans_max);
void ja_segment_candidates(const struct ja_lexicon *lexicon, const struct ja_text *text, struct ja_segment *segment);
bool ja_segment_add_candidate(struct ja_segment *segment, const char *text, size_t length);

/* ja-model.c: every class it gives back is one of the table's classes, and every kind is 0 to 7. */
int ja_model_open(struct ja_model *model, const char *path);
void ja_model_close(struct ja_model *model);
void ja_model_touch(const struct ja_model *model);
bool ja_model_step(const struct ja_model *model, uint32_t *node, uint32_t code);
void ja_model_pairs(const struct ja_model *model, uint32_t node, uint32_t *first, uint32_t *end);
bool ja_model_word(const struct ja_model *model, uint32_t pair, struct ja_model_word *word);
uint32_t ja_model_lexeme_class(const struct ja_model *model, uint32_t lexeme);
uint32_t ja_model_lexeme_cost(const struct ja_model *model, uint32_t lexeme);
uint32_t ja_model_class_kind(const struct ja_model *model, uint32_t word_class);
bool ja_model_class_is_noun(const struct ja_model *model, uint32_t word_class);
uint32_t ja_model_class_count(const struct ja_model *model);
uint32_t ja_model_lexeme_count(const struct ja_model *model);
uint32_t ja_model_connect_class(const struct ja_model *model, uint32_t left_class, uint32_t right_class);
uint32_t ja_model_connect(const struct ja_model *model, uint32_t left, uint32_t right);
void ja_model_row(const struct ja_model *model, uint32_t left, uint32_t *first, uint32_t *end);
bool ja_model_follower(const struct ja_model *model, uint32_t index, uint32_t *right, uint32_t *cost);
/* Says whether a word is a particle that costs are kept across, and gives its place in the list. */
bool ja_model_particle(const struct ja_model *model, uint32_t lexeme, uint32_t *index);
/* Gives the number of the row for a word before a particle and the particle: 0 when there is none. */
uint32_t ja_model_across_key(const struct ja_model *model, uint32_t before, uint32_t particle);
/* Gives the range of a row's followers; empty for row 0 or a damaged one. */
void ja_model_across_row(const struct ja_model *model, uint32_t row, uint32_t *first, uint32_t *end);
/* Gives one follower and its cost. */
bool ja_model_across_follower(const struct ja_model *model, uint32_t index, uint32_t *right, uint32_t *cost);

/* ja-lattice.c: the table stays open while the lattice is used; spans has room for one span per character of the range; limit is 1 to 12 candidates. */
int ja_lattice_create(struct ja_lattice **lattice, const struct ja_model *model);
void ja_lattice_free(struct ja_lattice *lattice);
void ja_lattice_clear(struct ja_lattice *lattice);
bool ja_lattice_split(struct ja_lattice *lattice, const struct ja_text *text, size_t start, size_t end, const struct ja_left *left, const struct ja_user *chosen, struct ja_span *spans, size_t *count);
void ja_lattice_candidates(struct ja_lattice *lattice, const struct ja_text *text, size_t start, size_t end, const struct ja_left *left, uint32_t right, const struct ja_user *chosen, size_t limit, struct ja_segment *segment);
void ja_lattice_describe(const struct ja_lattice *lattice, const struct ja_text *text, struct ja_segment *segment, size_t index);
bool ja_lattice_replaces(const struct ja_lattice *lattice, const struct ja_text *text, size_t start, size_t end, uint32_t attached_class, const char *held, size_t held_length, const char *value, size_t value_length);
bool ja_lattice_is_mark(uint32_t code);
bool ja_lattice_is_digit(uint32_t code);

/* ja-convert.c */
int ja_convert_open(struct ja_convert **convert, const struct ja_model *model);
void ja_convert_free(struct ja_convert *convert);
void ja_convert_clear_scratch(struct ja_convert *convert);
size_t ja_convert_split(struct ja_core *core, const struct ja_text *text, size_t start, const struct ja_left *left, struct ja_span *spans, size_t max);
size_t ja_convert_choose_spans(const struct ja_text *text, size_t start, const struct ja_left *left, const struct ja_span *dict_spans, size_t dict_count, const struct ja_span *table_spans, size_t table_count, struct ja_span *spans, size_t max);
void ja_convert_candidates(struct ja_core *core, const struct ja_text *text, enum ja_span_source source, const struct ja_left *left, uint32_t right, size_t limit, struct ja_segment *segment);
enum ja_span_source ja_convert_span_source(struct ja_core *core, const struct ja_text *text, size_t start, size_t end);
bool ja_convert_add_candidate(struct ja_core *core, const struct ja_text *text, struct ja_segment *segment, const char *candidate, size_t length);
void ja_convert_left(const struct ja_core *core, size_t index, struct ja_left *left, char *buffer);
void ja_convert_segment_left(const struct ja_text *text, const struct ja_segment *segment, struct ja_left *left, char *buffer);
uint32_t ja_convert_text_lexeme(const char *text, size_t length);
bool ja_convert_range_all_marks(const struct ja_text *text, size_t start, size_t end);
bool ja_convert_range_has_mark(const struct ja_text *text, size_t start, size_t end);
void ja_convert_clause_tail(const struct ja_text *text, const char *clause, size_t end, bool resized, char *tail);
bool ja_convert_clause_key(const char *clause, const char *reading, size_t reading_length, bool resized, const char *tail, char *key, size_t *length);
void ja_convert_walk_begin(struct ja_convert_walk *walk, size_t start);
bool ja_convert_walk_next(struct ja_core *core, const struct ja_text *text, struct ja_convert_walk *walk, const struct ja_left *left, size_t max, struct ja_span *span, uint32_t *right);

/* ja-engine.c */
int ja_core_open(struct ja_core *core, const struct ja_config *config);
void ja_core_close(struct ja_core *core);
void ja_core_touch_model(struct ja_core *core);
bool ja_core_composing(const struct ja_core *core);
bool ja_core_type(struct ja_core *core, char letter);
bool ja_core_type_literal(struct ja_core *core, char letter);
void ja_core_latch_literal(struct ja_core *core);
bool ja_core_literal_latched(const struct ja_core *core);
void ja_core_backspace(struct ja_core *core);
void ja_core_delete(struct ja_core *core);
void ja_core_move_caret(struct ja_core *core, int step);
void ja_core_caret_edge(struct ja_core *core, int step);
void ja_core_clear(struct ja_core *core);
bool ja_core_convert(struct ja_core *core);
void ja_core_cancel_conversion(struct ja_core *core);
void ja_core_next_candidate(struct ja_core *core, int step);
bool ja_core_select_on_page(struct ja_core *core, size_t index);
void ja_core_next_page(struct ja_core *core, int step);
bool ja_core_window_open(const struct ja_core *core);
void ja_core_move_focus(struct ja_core *core, int step);
void ja_core_resize_focus(struct ja_core *core, int step);
void ja_core_focus_edge(struct ja_core *core, int step);
void ja_core_commit_focus(struct ja_core *core, struct ime_output *out);
void ja_core_commit(struct ja_core *core, struct ime_output *out);
void ja_core_output(const struct ja_core *core, struct ime_output *out);
void ja_core_set_learning(struct ja_core *core, bool learning);
void ja_core_save(struct ja_core *core);

/* ja-engine.c, for ja-edit.c: the pieces its operations are made of. */
bool ja_engine_commit_segments(struct ja_core *core, size_t count, struct ime_output *out, struct ja_undo_record *record);
void ja_engine_drop_front(struct ja_core *core, size_t segments, size_t units);
size_t ja_engine_segment_text(const struct ja_core *core, const struct ja_segment *segment, char *out);
void ja_engine_flush_romaji(struct ja_core *core);
void ja_engine_remove_unit(struct ja_core *core, size_t at);
void ja_engine_forget_letters(struct ja_core *core, size_t start, size_t count);
void ja_engine_fill_segment(struct ja_core *core, const struct ja_text *text, size_t index, size_t start, size_t end);
void ja_engine_set_left(struct ja_core *core, uint32_t lexeme, const char *surface, size_t length, const char *clause, size_t clause_length);
uint32_t ja_engine_half_mark(uint32_t code);

/* ja-undo.c: each commit is recorded between ja_undo_begin and ja_undo_end. */
void ja_undo_open(struct ja_core *core);
void ja_undo_close(struct ja_core *core);
struct ja_undo_record *ja_undo_begin(struct ja_core *core, size_t segment_count, size_t unit_count);
void ja_undo_end(struct ja_core *core, struct ja_undo_record *record, const struct ime_output *out, size_t start, size_t rest_count, bool complete);
void ja_undo_discard(struct ja_core *core);
void ja_undo_surrounding(struct ja_core *core, const char *text, uint32_t cursor, uint32_t anchor);
void ja_undo_follow(struct ja_core *core, const struct ime_output *out);
bool ja_core_undo(struct ja_core *core, struct ime_output *out);

/* ja-edit.c */
void ja_core_commit_char(struct ja_core *core, struct ime_output *out);
void ja_core_delete_char(struct ja_core *core);
void ja_core_delete_focus(struct ja_core *core);
void ja_core_commit_edge(struct ja_core *core, bool last, struct ime_output *out);
void ja_core_apply_form(struct ja_core *core, enum ja_form form);

/* ja-keys.c */
void ja_keys_handle(struct ja_core *core, const struct ime_key *key, struct ime_output *out);

/* ja-predict.c */
int ja_predict_index(const struct ja_dict *dict, struct ja_predict_index *index);
void ja_predict_index_free(struct ja_predict_index *index);
size_t ja_predict(const struct ja_user *user, const struct ja_predict_index *const *indexes, size_t index_count, const char *reading, size_t length, struct ja_prediction *out, size_t max);
size_t ja_predict_keyboard(const struct ja_user *chosen, const struct ja_user *user, const struct ja_predict_index *const *indexes, size_t index_count, const char *reading, size_t length, struct ja_prediction *out, size_t max);

#endif
