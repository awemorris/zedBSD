/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the kana-kanji conversion with a small table of words: the
 * number of the word before the last one, as the candidates of the lattice,
 * the candidates written from outside it and the context kept after a
 * partial commit carry it, the clauses a reading is split into and the order
 * of its candidates when a particle's costs depend on the word before it,
 * and that order against an everyday word of the supplement dictionary,
 * conjugated or not, a helping verb after a て form, the honorific words
 * made of お or ご, the dictionary's nouns after other words, and the words
 * listed for the forms of する alone (サ変).
 * The words and their
 * numbers are those of tests/ime-across-model.txt; the runner builds it as
 * written (v2.model) and without its particle and across lines (v1.model)
 * in the working directory.
 */

#include "engine.h"
#include "ja.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Path buffer length for the files of the working directory. */
#define TEST_PATH_MAX		1024U

/* The numbers of the table's words. */
#define LEXEME_FUKU_CLOTHES	16U
#define LEXEME_WO		17U
#define LEXEME_KIRU_WEAR	18U
#define LEXEME_KIRU_CUT		19U
#define LEXEME_FUKU_LUCK	20U
#define LEXEME_MO		23U

/* The readings and writings of the cases, in UTF-8. */
#define KANA_WO			"\xe3\x82\x92"
#define KANA_FUKUWO		"\xe3\x81\xb5\xe3\x81\x8f\xe3\x82\x92"
#define KANA_FUKUWOKIRU		"\xe3\x81\xb5\xe3\x81\x8f\xe3\x82\x92\xe3\x81\x8d\xe3\x82\x8b"
#define WORD_LUCK_WO		"\xe7\xa6\x8f\xe3\x82\x92"
#define WORD_CLOTHES_WO		"\xe6\x9c\x8d\xe3\x82\x92"
#define WORD_VICE_WO		"\xe5\x89\xaf\xe3\x82\x92"
#define WORD_LUCK_WOMO		"\xe7\xa6\x8f\xe3\x82\x92\xe3\x82\x82"
#define WORD_CLOTHES_WOMO	"\xe6\x9c\x8d\xe3\x82\x92\xe3\x82\x82"
#define WORD_CUT		"\xe5\x88\x87\xe3\x82\x8b"
#define WORD_LUCK_WO_CUT	WORD_LUCK_WO WORD_CUT
#define WORD_FUKUWO_CUT		KANA_FUKUWO WORD_CUT
#define KANA_KIRU		"\xe3\x81\x8d\xe3\x82\x8b"
#define WORD_WEAR		"\xe7\x9d\x80\xe3\x82\x8b"
#define WORD_CLOTHES_WO_WEAR	WORD_CLOTHES_WO WORD_WEAR
#define WORD_CLOTHES_WO_CUT	WORD_CLOTHES_WO WORD_CUT
#define WORD_LUCK_WO_WEAR	WORD_LUCK_WO WORD_WEAR
#define WORD_LUCK_MO_CUT	"\xe7\xa6\x8f\xe3\x82\x82" WORD_CUT
#define WORD_PAPER_WO_CUT	"\xe7\xb4\x99\xe3\x82\x92" WORD_CUT
#define WORD_LUCK_NI_CUT	"\xe7\xa6\x8f\xe3\x81\xab" WORD_CUT

/* The writings of the everyday words' cases. */
#define WORD_SHOE_WO		"\xe9\x9d\xb4\xe3\x82\x92"
#define WORD_KNOW		"\xe7\x9f\xa5\xe3\x82\x8b"
#define WORD_SOUP		"\xe6\xb1\x81"
#define WORD_ARU			"\xe3\x81\x82\xe3\x82\x8b"
#define WORD_BE			"\xe6\x9c\x89\xe3\x82\x8b"
#define WORD_RUN		"\xe9\xa7\x86\xe3\x81\x91\xe3\x82\x8b"
#define WORD_HANG		"\xe6\x8e\x9b\xe3\x81\x91\xe3\x82\x8b"
#define WORD_WEAR_LOAD		"\xe7\x9d\x80\xe3\x82\x8b\xe8\x8d\xb7"
#define WORD_WEAR_NI		"\xe7\x9d\x80\xe3\x82\x8b\xe3\x81\xab"
#define WORD_CUT_NI		"\xe5\x88\x87\xe3\x82\x8b\xe3\x81\xab"

#define WORD_CAT_WO		"\xe7\x8c\xab\xe3\x82\x92"
#define WORD_ROOT		"\xe6\xa0\xb9\xe5\xad\x90"
#define KANA_INU_WO		"\xe3\x81\x84\xe3\x81\xac\xe3\x82\x92"
#define WORD_GO		"\xe8\xa1\x8c\xe3\x81\x93\xe3\x81\x86"
#define WORD_MOVE		"\xe7\xa7\xbb\xe8\xa1\x8c"
#define WORD_INCENSE		"\xe5\xbe\xa1\xe9\xa6\x99"
#define WORD_ROLE		"\xe5\xbd\xb9"
#define WORD_GREET		"\xe8\xbf\x8e\xe3\x81\x88"
#define WORD_WINDOW_WO		"窓を"
#define WORD_DESK_WO		"机を"
#define WORD_ISU_WO		"以素を"
#define WORD_RIVERSIDE_WO	"河辺を"
#define WORD_YAMATO		"大和"
#define WORD_PROCESS		"\xe5\x8a\xa0\xe5\xb7\xa5"
#define WORD_HEAR		"\xe8\x81\x9e\xe3\x81\x93\xe3\x81\x86"
#define WORD_EATING		"\xe9\xa3\x9f\xe3\x81\xb9\xe3\x81\xa6"
#define WORD_READING		"\xe8\xaa\xad\xe3\x82\x93\xe3\x81\xa7"
#define WORD_FIRST		"\xe5\x88\x9d\xe3\x82\x81\xe3\x81\xa6"
#define WORD_AT_HOME		"\xe5\xae\xb6\xe3\x81\xa7"
#define KANA_MIYOU		"\xe3\x81\xbf\xe3\x82\x88\xe3\x81\x86"
#define WORD_SEE		"\xe8\xa6\x8b\xe3\x82\x88\xe3\x81\x86"
#define SPLIT_AME		"\xe9\x9b\xa8"
#define SPLIT_AMEKAZE		"\xe9\x9b\xa8\xe9\xa2\xa8"
#define SPLIT_AME_KAZE		"\xe9\x9b\xa8\x7c\xe9\xa2\xa8"
#define SPLIT_MARKED		"\xe9\x9b\xa8\xe9\xa2\xa8\x7c\xe3\x80\x81\x7c\xe7\xa7\x8b\x7c\xe7\xa9\xba"

/* The most candidates a case of their order looks at. */
#define ORDER_MAX		4U

/* The most code points of a reading and clauses of a split case. */
#define SPLIT_UNITS_MAX		8U
#define SPLIT_SPANS_MAX		3U

/* One clause a split gives: where it lies and the numbers of its first and last words. */
struct split_span {
	size_t start;
	size_t end;
	uint32_t first;
	uint32_t last;
};

/*
 * A reading split after an optional word (its number and the one before it),
 * and what each version of the table gives.
 */
struct split_case {
	const char *what;
	uint32_t codes[SPLIT_UNITS_MAX];
	size_t count;
	bool has_left;
	uint32_t left_lexeme;
	uint32_t left_before;
	struct split_span plain[SPLIT_SPANS_MAX];
	size_t plain_count;
	struct split_span across[SPLIT_SPANS_MAX];
	size_t across_count;
};

/* The readings of the split cases. */
static const struct split_case split_cases[] = {
	{ "P1 clothes to wear", { 0x3075U, 0x304fU, 0x3092U, 0x304dU, 0x308bU }, 5U, false, 0U, 0U,
	  { { 0U, 3U, 20U, 17U }, { 3U, 5U, 19U, 19U } }, 2U,
	  { { 0U, 3U, 16U, 17U }, { 3U, 5U, 18U, 18U } }, 2U },
	{ "P2 costs as usual", { 0x3075U, 0x304fU, 0x3082U, 0x304dU, 0x308bU }, 5U, false, 0U, 0U,
	  { { 0U, 3U, 20U, 23U }, { 3U, 5U, 19U, 19U } }, 2U,
	  { { 0U, 3U, 20U, 23U }, { 3U, 5U, 19U, 19U } }, 2U },
	{ "P3 a costly word before", { 0x304bU, 0x307fU, 0x3092U, 0x304dU, 0x308bU }, 5U, false, 0U, 0U,
	  { { 0U, 3U, 21U, 17U }, { 3U, 5U, 19U, 19U } }, 2U,
	  { { 0U, 3U, 21U, 17U }, { 3U, 5U, 19U, 19U } }, 2U },
	{ "P4 a particle before", { 0x3075U, 0x304fU, 0x3092U, 0x3082U, 0x304dU, 0x308bU }, 6U, false, 0U, 0U,
	  { { 0U, 4U, 20U, 23U }, { 4U, 6U, 19U, 19U } }, 2U,
	  { { 0U, 4U, 20U, 23U }, { 4U, 6U, 19U, 19U } }, 2U },
	{ "P5 a particle not listed", { 0x3075U, 0x304fU, 0x306bU, 0x304dU, 0x308bU }, 5U, false, 0U, 0U,
	  { { 0U, 3U, 20U, 25U }, { 3U, 5U, 19U, 19U } }, 2U,
	  { { 0U, 3U, 20U, 25U }, { 3U, 5U, 19U, 19U } }, 2U },
	{ "P6 twice", { 0x3075U, 0x304fU, 0x3092U, 0x3075U, 0x304fU, 0x3092U, 0x304dU, 0x308bU }, 8U, false, 0U, 0U,
	  { { 0U, 3U, 20U, 17U }, { 3U, 6U, 20U, 17U }, { 6U, 8U, 19U, 19U } }, 3U,
	  { { 0U, 3U, 20U, 17U }, { 3U, 6U, 16U, 17U }, { 6U, 8U, 18U, 18U } }, 3U },
	{ "P7 after the noun kept", { 0x304dU, 0x308bU }, 2U, true, 17U, 16U,
	  { { 0U, 2U, 19U, 19U } }, 1U,
	  { { 0U, 2U, 18U, 18U } }, 1U },
	{ "P8 after another noun", { 0x304dU, 0x308bU }, 2U, true, 17U, 20U,
	  { { 0U, 2U, 19U, 19U } }, 1U,
	  { { 0U, 2U, 19U, 19U } }, 1U },
	{ "P8 after no noun", { 0x304dU, 0x308bU }, 2U, true, 17U, 0U,
	  { { 0U, 2U, 19U, 19U } }, 1U,
	  { { 0U, 2U, 19U, 19U } }, 1U },
	{ "P9 the third noun of a reading", { 0x306fU, 0x3057U, 0x3092U, 0x3082U, 0x3064U }, 5U, false, 0U, 0U,
	  { { 0U, 3U, 101U, 17U }, { 3U, 5U, 104U, 104U } }, 2U,
	  { { 0U, 3U, 103U, 17U }, { 3U, 5U, 104U, 104U } }, 2U }
};

/*
 * A reading's candidates, the first of them in order, after an optional word
 * and before another (its number), for each version of the table.
 */
struct order_case {
	const char *what;
	uint32_t codes[SPLIT_UNITS_MAX];
	size_t count;
	bool has_left;
	uint32_t left_before;
	uint32_t right;
	const char *plain[ORDER_MAX];
	const char *across[ORDER_MAX];
};

/* The readings of the order cases; a list ends at its first NULL. */
static const struct order_case order_cases[] = {
	{ "C1 clothes to wear", { 0x3075U, 0x304fU, 0x3092U, 0x304dU, 0x308bU }, 5U, false, 0U, 0U,
	  { WORD_LUCK_WO_CUT, WORD_CLOTHES_WO_CUT, WORD_LUCK_WO_WEAR, WORD_CLOTHES_WO_WEAR },
	  { WORD_CLOTHES_WO_WEAR, WORD_LUCK_WO_CUT, WORD_LUCK_WO_WEAR, WORD_CLOTHES_WO_CUT } },
	{ "C2 twice", { 0x3075U, 0x304fU, 0x3092U, 0x3075U, 0x304fU, 0x3092U, 0x304dU, 0x308bU }, 8U, false, 0U, 0U,
	  { WORD_LUCK_WO WORD_LUCK_WO_CUT },
	  { WORD_LUCK_WO WORD_CLOTHES_WO_WEAR, WORD_CLOTHES_WO WORD_CLOTHES_WO_WEAR,
	    WORD_LUCK_WO WORD_LUCK_WO_CUT, WORD_CLOTHES_WO WORD_LUCK_WO_CUT } },
	{ "C3 after clothes kept", { 0x304dU, 0x308bU }, 2U, true, 16U, 0U,
	  { WORD_CUT, WORD_WEAR, KANA_KIRU },
	  { WORD_WEAR, WORD_CUT, KANA_KIRU } },
	{ "C4 after luck kept", { 0x304dU, 0x308bU }, 2U, true, 20U, 0U,
	  { WORD_CUT, WORD_WEAR, KANA_KIRU },
	  { WORD_CUT, WORD_WEAR, KANA_KIRU } },
	{ "C5 before wearing", { 0x3075U, 0x304fU, 0x3092U }, 3U, false, 0U, LEXEME_KIRU_WEAR,
	  { WORD_LUCK_WO, WORD_CLOTHES_WO, KANA_FUKUWO },
	  { WORD_CLOTHES_WO, WORD_LUCK_WO, KANA_FUKUWO } },
	{ "C6 before cutting", { 0x3075U, 0x304fU, 0x3092U }, 3U, false, 0U, LEXEME_KIRU_CUT,
	  { WORD_LUCK_WO, WORD_CLOTHES_WO, KANA_FUKUWO },
	  { WORD_LUCK_WO, WORD_CLOTHES_WO, KANA_FUKUWO } },
	{ "N1 costs as usual", { 0x3075U, 0x304fU, 0x3082U, 0x304dU, 0x308bU }, 5U, false, 0U, 0U,
	  { WORD_LUCK_MO_CUT },
	  { WORD_LUCK_MO_CUT } },
	{ "N1 a costly word before", { 0x304bU, 0x307fU, 0x3092U, 0x304dU, 0x308bU }, 5U, false, 0U, 0U,
	  { WORD_PAPER_WO_CUT },
	  { WORD_PAPER_WO_CUT } },
	{ "N1 a particle not listed", { 0x3075U, 0x304fU, 0x306bU, 0x304dU, 0x308bU }, 5U, false, 0U, 0U,
	  { WORD_LUCK_NI_CUT },
	  { WORD_LUCK_NI_CUT } }
};

/*
 * Letters converted with the supplement dictionary: the first clause and the
 * first two writings of the second, for each version of the table.
 */
struct everyday_case {
	const char *what;
	const char *letters;
	const char *left[2];
	const char *plain[2];
	const char *across[2];
};

/*
 * The cases of the everyday words.  In D7 no dictionary has 猫, so the
 * table's word keeps its place only by costing more than 2048 less than
 * 根子 with 猫を in front of 切る (根子's cost and the bigram 猫 を); alone
 * (neko) the two are within 2048 and the dictionary's 根子 holds.
 */
static const struct everyday_case everyday_cases[] = {
	{ "D1 wear shoes", "kutuwokiru", { WORD_SHOE_WO, WORD_SHOE_WO }, { WORD_CUT, WORD_WEAR }, { WORD_WEAR, WORD_CUT } },
	{ "D2 a shorter dictionary word", "kutuwosiru", { WORD_SHOE_WO, WORD_SHOE_WO }, { WORD_SOUP, WORD_KNOW }, { WORD_KNOW, WORD_SOUP } },
	{ "D3 a word written in kana", "kutuwoaru", { WORD_SHOE_WO, WORD_SHOE_WO }, { WORD_ARU, WORD_BE }, { WORD_ARU, WORD_BE } },
	{ "D4 costs as usual", "kutuwokakeru", { WORD_SHOE_WO, WORD_SHOE_WO }, { WORD_RUN, WORD_HANG }, { WORD_RUN, WORD_HANG } },
	{ "D5 the same start", "kutuwokiruni", { WORD_SHOE_WO, WORD_SHOE_WO }, { WORD_WEAR_LOAD, WORD_CUT_NI }, { WORD_WEAR_LOAD, WORD_WEAR_NI } },
	{ "D6 the word after decides", "fukuwokiru", { WORD_LUCK_WO, WORD_CLOTHES_WO }, { WORD_CUT, WORD_WEAR }, { WORD_WEAR, WORD_CUT } },
	{ "D7 cheaper with a word after", "nekowokiru", { WORD_CAT_WO, WORD_CAT_WO }, { WORD_CUT, WORD_WEAR }, { WORD_CUT, WORD_WEAR } },
	{ "D8 written in kana", "inuwokiru", { KANA_INU_WO, KANA_INU_WO }, { WORD_CUT, WORD_WEAR }, { WORD_CUT, WORD_WEAR } },
	{ "D9 the word after decides the noun", "hasiwomotu", { "橋を", "箸を" }, { "持つ", "もつ" }, { "持つ", "もつ" } },
	{ "D10 another particle", "hasimomotu", { "橋も", "橋も" }, { "持つ", "もつ" }, { "持つ", "もつ" } }
};

/*
 * Letters converted with the supplement dictionary into two clauses: the
 * writing each of them takes.  A NULL first clause is not looked at.
 */
struct two_clause_case {
	const char *what;
	const char *letters;
	const char *left;
	const char *expected;
};

/*
 * The cases of the conjugated words: the table writes another word of the
 * reading more cheaply than the dictionary's conjugated one, by the costs in
 * the model.  The table lists twelve candidates, the reading itself among
 * them: twelve nouns fill its list for E5, and ten leave it room for E6.
 */
static const struct two_clause_case conjugated_cases[] = {
	{ "E1 conjugated against a noun", "kutuwoikou", WORD_SHOE_WO, WORD_GO },
	{ "E2 conjugated against a much cheaper noun", "kutuwookou", WORD_SHOE_WO, WORD_INCENSE },
	{ "E3 one kana may end a noun", "kutuwoyaku", WORD_SHOE_WO, WORD_ROLE },
	{ "E4 a verb against a verb", "kutuwomukae", WORD_SHOE_WO, WORD_GREET },
	{ "E5 missing from a full list", "kutuwokakou", WORD_SHOE_WO, WORD_PROCESS },
	{ "E6 missing from a list with room", "kutuwokikou", WORD_SHOE_WO, WORD_HEAR }
};

/* The cases of a helping verb after a て form (みよう), and of the same verb after other words. */
static const struct two_clause_case helper_cases[] = {
	{ "T1 after a te form", "tabetemiyou", WORD_EATING, KANA_MIYOU },
	{ "T2 after a voiced te form", "yondemiyou", WORD_READING, KANA_MIYOU },
	{ "T3 after the particle de", "iedemiyou", WORD_AT_HOME, WORD_SEE },
	{ "T4 after a word that only ends so", "hajimetemiyou", WORD_FIRST, WORD_SEE }
};

/*
 * The cases of the dictionary's nouns after other words: the table writes
 * another word of the reading more cheaply.  A writing missing from a full
 * list is kept when the dictionary's writing ends with no kana and the
 * table's does; against a word no dictionary has, over as many kana of the
 * reading, the dictionary's noun holds as a word alone does.
 */
static const struct two_clause_case noun_cases[] = {
	{ "N1 missing from a full list", "kutuwomadowo", WORD_SHOE_WO, WORD_WINDOW_WO },
	{ "N2 a word no dictionary has, a little cheaper", "kutuwotukuewo", WORD_SHOE_WO, WORD_DESK_WO },
	{ "N3 a word no dictionary has, much cheaper", "kutuwoisuwo", WORD_SHOE_WO, WORD_ISU_WO },
	{ "N4 a word the system dictionary has", "kutuwokabewo", WORD_SHOE_WO, WORD_RIVERSIDE_WO },
	{ "N5 another count of kana", "kutuwoyamato", WORD_SHOE_WO, WORD_YAMATO }
};

/*
 * Letters converted with the supplement dictionary into any clauses: the
 * clauses as one string parted by "|" (NULL when not looked at), a part
 * that must appear in it and a part that must not (NULL for none).
 */
struct written_case {
	const char *what;
	const char *letters;
	const char *expected;
	const char *has;
	const char *lacks;
};

/*
 * The cases of the honorific words: a verb's continuative or a noun after
 * お or ご, what may follow it, and the noun headwords, the counters and
 * the short forms that keep the dictionary's words instead.
 */
static const struct written_case honorific_cases[] = {
	{ "H1 a godan verb after お", "okikikudasai", "お聞きください", NULL, NULL },
	{ "H2 a causative before ください", "okikasekudasai", "お聞かせください", NULL, NULL },
	{ "H3 an ichidan verb after お", "okimesimasu", "お決めします", NULL, NULL },
	{ "H4 a noun of three kana after ご", "goyoyakukudasai", "ご予約ください", NULL, NULL },
	{ "H5 a noun with いただく", "gokakuninnitadakemasuka", "ご確認いただけますか", NULL, NULL },
	{ "H6 a noun of two kana after ご", "goinkudasai", NULL, NULL, "ご員" },
	{ "H7 a counter after ご", "gojikankudasai", NULL, NULL, "ご時間" },
	{ "H8 a number after ご", "gojuuninaru", NULL, NULL, "ご十" },
	{ "H9 五十 is not pushed out by ご自由", "gojuuni", "五十に", NULL, NULL },
	{ "H10 ご自由 is another reading", "gojiyuuni", "ご自由に", NULL, NULL },
	{ "H11 a noun headword of another writing", "otonaninaru", NULL, "大人", "お隣" },
	{ "H12 the same before ください", "otonakudasai", NULL, "大人", "お隣" },
	{ "H13 a noun headword before を", "ohanasiwo", "お話を", NULL, NULL },
	{ "H14 the same before ください", "ohanasikudasai", "お話しください", NULL, NULL },
	{ "H15 the same before します", "ohanasisimasu", "お話しします", NULL, NULL },
	{ "H16 no short form after お", "ookina", NULL, NULL, "お置き" },
	{ "H17 a verb that stands alone", "ookuri", "お送り", NULL, NULL },
	{ "H18 お取り before ください", "otorikudasai", "お取りください", NULL, NULL },
	{ "H19 お受け before します", "oukesimasu", "お受けします", NULL, NULL },
	{ "H20 お払い before ください", "oharaikudasai", "お払いください", NULL, NULL },
	{ "H21 王家 alone", "oukeni", "王家に", NULL, NULL },
	{ "H22 the honorific against a much cheaper word", "kutuwookakikudasai", "靴を|お書きください", NULL, NULL }
};

/*
 * The cases of a phrase of the dictionary, a particle between two words: it
 * holds against the same words the table writes much more cheaply (2816 here).
 */
static const struct written_case phrase_cases[] = {
	{ "Q1 a phrase alone", "isuwokiru", "椅子を着る", NULL, NULL },
	{ "Q2 a phrase conjugated", "isuwokita", "椅子を着た", NULL, NULL }
};

/*
 * The cases of a word listed for the forms of する alone (てんきs /転記;サ変/):
 * it is written before those forms and nowhere else, and only under a
 * headword that ends with s.
 */
static const struct written_case suru_cases[] = {
	{ "S1 before する", "tenkisuru", "転記する", NULL, NULL },
	{ "S2 before した", "tenkisita", "転記した", NULL, NULL },
	{ "S3 before します", "tenkisimasu", "転記します", NULL, NULL },
	{ "S4 before される", "tenkisareru", "転記される", NULL, NULL },
	{ "S5 the reading alone", "tenki", NULL, NULL, "転記" },
	{ "S6 before を", "tenkiwo", NULL, NULL, "転記" },
	{ "S7 before さる", "tenkisaru", NULL, NULL, "転記" },
	{ "S8 a headword letter other than s", "asobisuru", NULL, NULL, "遊" }
};

/* Whether the engine's cases open the supplement dictionary of the working directory. */
static bool test_supplemented;

/* The table the engine's cases open, in the working directory. */
static const char *test_table = "v1.model";

/* Working directory passed by the runner script. */
static const char *test_workdir;

/* Total assertions checked and total assertions failed across the run. */
static unsigned test_checks;
static unsigned test_failures;

static void check(bool condition, const char *what);
static void build_text(struct ja_text *text, const uint32_t *codes, size_t count);
static void list_candidates(struct ja_lattice *lattice, const struct ja_text *text, const struct ja_left *left, uint32_t right, size_t limit, struct ja_segment *segment);
static size_t find_candidate(const struct ja_segment *segment, const char *written);
static uint32_t before_of(const struct ja_segment *segment, const char *written);
static bool has_before(const struct ja_segment *segment, const char *written, uint32_t before);
static void add_candidate(struct ja_segment *segment, const char *written);
static void case_lattice_words(struct ja_lattice *lattice);
static void case_lattice_left(struct ja_lattice *lattice);
static void case_described_words(struct ja_lattice *lattice);
static void case_described_attached(struct ja_lattice *lattice);
static void case_splits(struct ja_lattice *lattice, bool across);
static void case_orders(struct ja_lattice *lattice, bool across);
static void case_engine_across(const char *user_name, const char *first, const char *second, uint32_t before);
static void case_engine_across_character(void);
static void case_everyday(bool across);
static void case_everyday_alone(const char *user_name, const char *letters, const char *expected);
static void case_everyday_chosen(void);
static void case_everyday_kept(void);
static void case_two_clauses(const struct two_clause_case *cases, size_t count, const char *group);
static void case_helper_chosen(void);
static void case_split(const char *user_name, const char *letters, const char *expected);
static void case_split_chosen(void);
static void case_written(const struct written_case *cases, size_t count, const char *group);
static void case_honorific_long(const char *head, const char *repeated, size_t count, const char *tail);
static void join_clauses(const struct ja_core *core, char *out, size_t size);
static bool open_core(struct ja_core *core, const char *user_name, bool learning);
static bool convert_typed(struct ja_core *core, const char *letters);
static bool choose(struct ja_core *core, const char *written);
static void case_engine_candidates(void);
static void case_engine_commit(const char *user_name, const char *choice, uint32_t before);
static void case_engine_commit_character(void);
static void case_engine_without_learning(void);
static void case_engine_long(void);

/*
 * Runs every case against the version 1 table of the working directory.
 */
int
main(
	int argc,
	char **argv)
{
	struct ja_model model;
	struct ja_lattice *lattice;
	char path[TEST_PATH_MAX];
	int written;
	int error;

	/* Requires the working directory with the table and the dictionary. */
	if (argc < 2 || argv[1][0] == '\0') {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return 2;
	}
	test_workdir = argv[1];

	/* The table of words and a lattice over it. */
	written = snprintf(path, sizeof(path), "%s/v1.model", test_workdir);
	if (written <= 0 || (size_t)written >= sizeof(path)) {
		fprintf(stderr, "FAIL workdir path too long\n");
		return 2;
	}
	memset(&model, 0, sizeof(model));
	error = ja_model_open(&model, path);
	if (error != 0) {
		fprintf(stderr, "FAIL cannot open %s\n", path);
		return 2;
	}
	lattice = NULL;
	error = ja_lattice_create(&lattice, &model);
	if (error != 0) {
		fprintf(stderr, "FAIL cannot make the lattice\n");
		return 2;
	}

	/* The lattice alone. */
	case_lattice_words(lattice);
	case_lattice_left(lattice);
	case_described_words(lattice);
	case_described_attached(lattice);
	case_splits(lattice, false);
	case_orders(lattice, false);
	ja_lattice_free(lattice);
	ja_model_close(&model);

	/* The splits with the table's costs across particles. */
	written = snprintf(path, sizeof(path), "%s/v2.model", test_workdir);
	if (written <= 0 || (size_t)written >= sizeof(path)) {
		fprintf(stderr, "FAIL workdir path too long\n");
		return 2;
	}
	memset(&model, 0, sizeof(model));
	error = ja_model_open(&model, path);
	if (error != 0) {
		fprintf(stderr, "FAIL cannot open %s\n", path);
		return 2;
	}
	lattice = NULL;
	error = ja_lattice_create(&lattice, &model);
	if (error != 0) {
		fprintf(stderr, "FAIL cannot make the lattice\n");
		return 2;
	}
	case_splits(lattice, true);
	case_orders(lattice, true);
	ja_lattice_free(lattice);
	ja_model_close(&model);

	/* The engine's core. */
	case_engine_candidates();
	case_engine_commit("user-first", WORD_LUCK_WO, LEXEME_FUKU_LUCK);
	case_engine_commit("user-clothes", WORD_CLOTHES_WO, LEXEME_FUKU_CLOTHES);
	case_engine_commit("user-vice", WORD_VICE_WO, 0U);
	case_engine_commit_character();
	case_engine_without_learning();
	case_engine_long();
	case_engine_across("user-plain", WORD_LUCK_WO, WORD_CUT, LEXEME_FUKU_LUCK);

	/* The same with the table's costs across particles. */
	test_table = "v2.model";
	case_engine_across("user-across", WORD_CLOTHES_WO, WORD_WEAR, LEXEME_FUKU_CLOTHES);
	case_engine_across_character();

	/* The everyday words of the supplement dictionary, against both tables. */
	test_supplemented = true;
	test_table = "v1.model";
	case_everyday(false);
	case_two_clauses(conjugated_cases, sizeof(conjugated_cases) / sizeof(conjugated_cases[0]), "conjugated-v1");
	test_table = "v2.model";
	case_everyday(true);
	case_two_clauses(conjugated_cases, sizeof(conjugated_cases) / sizeof(conjugated_cases[0]), "conjugated-v2");

	/* The dictionary's nouns after other words, against both tables. */
	test_table = "v1.model";
	case_two_clauses(noun_cases, sizeof(noun_cases) / sizeof(noun_cases[0]), "nouns-v1");
	test_table = "v2.model";
	case_two_clauses(noun_cases, sizeof(noun_cases) / sizeof(noun_cases[0]), "nouns-v2");

	/* A helping verb, with the table that lists the particle で. */
	case_two_clauses(helper_cases, sizeof(helper_cases) / sizeof(helper_cases[0]), "helper");
	case_helper_chosen();

	/*
	 * A range of everyday words against one word of the table: taken apart
	 * unless the table's one word is much cheaper (2000 against 1008 here),
	 * each range between marks on its own, and as the user last split it.
	 */
	case_split("user-split-cheap", "amekaze", SPLIT_AMEKAZE);
	case_split("user-split-near", "akisora", "\xe7\xa7\x8b|\xe7\xa9\xba");
	case_split("user-split-marked", "amekaze,akisora", SPLIT_MARKED);
	case_split_chosen();

	/* The honorific words, and readings as long as the engine takes them. */
	case_written(honorific_cases, sizeof(honorific_cases) / sizeof(honorific_cases[0]), "honorific");
	case_written(phrase_cases, sizeof(phrase_cases) / sizeof(phrase_cases[0]), "phrase");
	case_written(suru_cases, sizeof(suru_cases) / sizeof(suru_cases[0]), "suru");
	case_honorific_long("", "a", JA_UNITS_MAX - 1U, "o");
	case_honorific_long("o", "a", JA_HEADWORD_MAX, "kudasai");
	case_honorific_long("go", "a", JA_HEADWORD_MAX, "kudasai");
	case_honorific_long("", "a", JA_UNITS_MAX - 3U, "okime");

	/* The same verb at the start of a sentence is written in its own letters. */
	case_everyday_alone("user-miyou", "miyou", WORD_SEE);
	case_everyday_alone("user-kiru", "kiru", WORD_CUT);
	case_everyday_alone("user-siru", "siru", WORD_SOUP);
	case_everyday_alone("user-neko", "neko", WORD_ROOT);
	case_everyday_chosen();
	case_everyday_kept();

	/* Says how the run went. */
	printf("%u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Counts a check and prints it when it does not hold. */
static void
check(
	bool condition,
	const char *what)
{
	test_checks++;
	if (condition)
		return;
	test_failures++;
	fprintf(stderr, "FAIL %s\n", what);
}

/* Builds the text of a reading given as kana code points. */
static void
build_text(
	struct ja_text *text,
	const uint32_t *codes,
	size_t count)
{
	struct ja_unit units[16];
	size_t index;

	/* One kana unit for each code point. */
	memset(units, 0, sizeof(units));
	for (index = 0; index < count; index++) {
		units[index].code = codes[index];
		units[index].kind = JA_UNIT_KANA;
	}
	ja_text_build(text, units, count);
}

/* Lists the lattice's candidates of the whole text into an empty segment. */
static void
list_candidates(
	struct ja_lattice *lattice,
	const struct ja_text *text,
	const struct ja_left *left,
	uint32_t right,
	size_t limit,
	struct ja_segment *segment)
{
	/* The segment is the whole text. */
	memset(segment, 0, sizeof(*segment));
	segment->start = 0;
	segment->end = text->unit_count;
	ja_lattice_candidates(lattice, text, 0, text->unit_count, left, right, NULL, limit, segment);
}

/* Gives the place of a written candidate; candidate_count when it is not listed. */
static size_t
find_candidate(
	const struct ja_segment *segment,
	const char *written)
{
	size_t index;
	int differs;

	/* The candidates are looked for by their writing, not their order. */
	for (index = 0; index < segment->candidate_count; index++) {
		differs = strcmp(segment->candidates[index], written);
		if (differs == 0)
			break;
	}

	/* Succeeded: the place, or candidate_count. */
	return index;
}

/* Gives the before number of a written candidate; UINT32_MAX when it is not listed. */
static uint32_t
before_of(
	const struct ja_segment *segment,
	const char *written)
{
	size_t index;

	/* A missing candidate matches no expected number. */
	index = find_candidate(segment, written);
	if (index >= segment->candidate_count) {
		fprintf(stderr, "missing candidate %s\n", written);
		return UINT32_MAX;
	}

	/* Succeeded: the number recorded with it. */
	return segment->words[index].before_lexeme;
}

/* Tells whether a written candidate carries a before number. */
static bool
has_before(
	const struct ja_segment *segment,
	const char *written,
	uint32_t before)
{
	uint32_t found;

	/* Prints what was found when it differs. */
	found = before_of(segment, written);
	if (found != before) {
		fprintf(stderr, "%s: before %u, expected %u\n", written, (unsigned)found, (unsigned)before);
		return false;
	}

	/* Succeeded: the number is the one expected. */
	return true;
}

/* Adds a written candidate as one from outside the lattice. */
static void
add_candidate(
	struct ja_segment *segment,
	const char *written)
{
	size_t index;

	/* The candidate goes to the next free place. */
	index = segment->candidate_count;
	(void)snprintf(segment->candidates[index], sizeof(segment->candidates[index]), "%s", written);
	segment->candidate_count++;
}

/* The words before the last one, over a whole reading with nothing left of it. */
static void
case_lattice_words(
	struct ja_lattice *lattice)
{
	static const uint32_t codes[] = { 0x3075U, 0x304fU, 0x3092U, 0x304dU, 0x308bU };
	static struct ja_segment segment;
	struct ja_text text;
	bool holds;

	/* The reading of the clothes being cut. */
	build_text(&text, codes, 5U);
	list_candidates(lattice, &text, NULL, 0U, 12U, &segment);

	/* The particle, one unknown word with it, and one unknown word alone. */
	holds = has_before(&segment, WORD_LUCK_WO_CUT, LEXEME_WO);
	check(holds, "lattice: the word before the last is the particle");
	holds = has_before(&segment, WORD_FUKUWO_CUT, 1U);
	check(holds, "lattice: an unknown word before the last gives number 1");
	holds = has_before(&segment, KANA_FUKUWOKIRU, 0U);
	check(holds, "lattice: a candidate of one unknown word with nothing left gives 0");
}

/* The word left of the range is the one before a candidate of one word. */
static void
case_lattice_left(
	struct ja_lattice *lattice)
{
	static const uint32_t codes[] = { 0x304dU, 0x308bU };
	static struct ja_segment segment;
	struct ja_text text;
	struct ja_left left;
	bool holds;

	/* With the particle left of the range. */
	build_text(&text, codes, 2U);
	memset(&left, 0, sizeof(left));
	left.lexeme = LEXEME_WO;
	left.surface = KANA_WO;
	left.clause = KANA_WO;
	list_candidates(lattice, &text, &left, 0U, 12U, &segment);
	holds = has_before(&segment, WORD_CUT, LEXEME_WO);
	check(holds, "lattice: the word left of the range is before the only word");

	/* With nothing left of the range. */
	list_candidates(lattice, &text, NULL, 0U, 12U, &segment);
	holds = has_before(&segment, WORD_CUT, 0U);
	check(holds, "lattice: the start of a sentence gives 0");
}

/* Candidates written from outside the lattice that end with the same particle. */
static void
case_described_words(
	struct ja_lattice *lattice)
{
	static const uint32_t codes[] = { 0x3075U, 0x304fU, 0x3092U };
	static struct ja_segment segment;
	struct ja_text text;
	bool holds;

	/* The lattice's first candidate, before the cutting word on the right. */
	build_text(&text, codes, 3U);
	list_candidates(lattice, &text, NULL, LEXEME_KIRU_CUT, 1U, &segment);
	holds = has_before(&segment, WORD_LUCK_WO, LEXEME_FUKU_LUCK);
	check(holds, "describe: the first candidate is luck, with its word before");
	check(segment.candidate_count == 1U, "describe: one candidate was asked for");

	/* A writing the table has and one it has not. */
	add_candidate(&segment, WORD_CLOTHES_WO);
	add_candidate(&segment, WORD_VICE_WO);
	ja_lattice_describe(lattice, &text, &segment, 1U);
	ja_lattice_describe(lattice, &text, &segment, 2U);
	check(segment.words[1].last_lexeme == LEXEME_WO, "describe: the clothes end with the particle");
	check(segment.words[2].last_lexeme == LEXEME_WO, "describe: the other writing ends with the particle");
	holds = has_before(&segment, WORD_CLOTHES_WO, LEXEME_FUKU_CLOTHES);
	check(holds, "describe: the word before is looked up in the table");
	holds = has_before(&segment, WORD_VICE_WO, 0U);
	check(holds, "describe: a word the table has not gives 0");
}

/* With two attached words the word before the last is the first candidate's. */
static void
case_described_attached(
	struct ja_lattice *lattice)
{
	static const uint32_t codes[] = { 0x3075U, 0x304fU, 0x3092U, 0x3082U };
	static struct ja_segment segment;
	struct ja_text text;
	bool holds;

	/* Two particles after the noun. */
	build_text(&text, codes, 4U);
	list_candidates(lattice, &text, NULL, 0U, 1U, &segment);
	holds = has_before(&segment, WORD_LUCK_WOMO, LEXEME_WO);
	check(holds, "describe: the word before the last attached word is the other one");
	check(segment.words[0].last_lexeme == LEXEME_MO, "describe: the last word is the second particle");

	/* The same attached words after another noun. */
	add_candidate(&segment, WORD_CLOTHES_WOMO);
	ja_lattice_describe(lattice, &text, &segment, 1U);
	holds = has_before(&segment, WORD_CLOTHES_WOMO, LEXEME_WO);
	check(holds, "describe: two attached words keep the first candidate's number");
}

/* The clauses and their words of every split case, with or without the costs across particles. */
static void
case_splits(
	struct ja_lattice *lattice,
	bool across)
{
	static struct ja_span spans[JA_UNITS_MAX];
	const struct split_case *one;
	const struct split_span *expected;
	struct ja_text text;
	struct ja_left left;
	const struct ja_left *before;
	size_t expected_count;
	size_t count;
	size_t index;
	size_t at;
	bool split;
	bool same;

	/* Each reading in turn. */
	for (index = 0; index < sizeof(split_cases) / sizeof(split_cases[0]); index++) {
		one = &split_cases[index];
		expected = one->plain;
		expected_count = one->plain_count;
		if (across) {
			expected = one->across;
			expected_count = one->across_count;
		}

		/* The word left of the reading, when the case has one. */
		memset(&left, 0, sizeof(left));
		before = NULL;
		if (one->has_left) {
			left.lexeme = one->left_lexeme;
			left.before = one->left_before;
			left.surface = KANA_WO;
			left.clause = KANA_WO;
			before = &left;
		}

		build_text(&text, one->codes, one->count);
		count = 0;
		split = ja_lattice_split(lattice, &text, 0, text.unit_count, before, NULL, spans, &count);

		/* Every clause as expected. */
		same = split && count == expected_count;
		for (at = 0; same && at < count; at++) {
			if (spans[at].start != expected[at].start || spans[at].end != expected[at].end)
				same = false;
			if (spans[at].first_lexeme != expected[at].first || spans[at].last_lexeme != expected[at].last)
				same = false;
		}
		if (!same) {
			for (at = 0; at < count; at++)
				fprintf(stderr, "  %zu-%zu %u..%u\n", spans[at].start, spans[at].end,
					(unsigned)spans[at].first_lexeme, (unsigned)spans[at].last_lexeme);
			fprintf(stderr, "%s with across costs: %d\n", one->what, (int)across);
		}
		check(same, one->what);
	}
}

/* The first candidates of every order case, with or without the costs across particles. */
static void
case_orders(
	struct ja_lattice *lattice,
	bool across)
{
	static struct ja_segment segment;
	const struct order_case *one;
	const char *const *expected;
	struct ja_text text;
	struct ja_left left;
	const struct ja_left *before;
	size_t index;
	size_t at;
	int differs;
	bool same;

	/* Each reading in turn. */
	for (index = 0; index < sizeof(order_cases) / sizeof(order_cases[0]); index++) {
		one = &order_cases[index];
		expected = one->plain;
		if (across)
			expected = one->across;

		/* The particle left of the reading, when the case has one. */
		memset(&left, 0, sizeof(left));
		before = NULL;
		if (one->has_left) {
			left.lexeme = LEXEME_WO;
			left.before = one->left_before;
			left.surface = KANA_WO;
			left.clause = KANA_WO;
			before = &left;
		}

		build_text(&text, one->codes, one->count);
		list_candidates(lattice, &text, before, one->right, 12U, &segment);

		/* The first candidates as expected. */
		same = true;
		for (at = 0; same && at < ORDER_MAX && expected[at] != NULL; at++) {
			if (at >= segment.candidate_count) {
				same = false;
				break;
			}
			differs = strcmp(segment.candidates[at], expected[at]);
			if (differs != 0)
				same = false;
		}
		if (!same) {
			for (at = 0; at < segment.candidate_count && at < ORDER_MAX; at++)
				fprintf(stderr, "  %s\n", segment.candidates[at]);
			fprintf(stderr, "%s with across costs: %d\n", one->what, (int)across);
		}
		check(same, one->what);
	}
}

/* The engine's first conversion, the kept context after its first clause, and the conversion again. */
static void
case_engine_across(
	const char *user_name,
	const char *first,
	const char *second,
	uint32_t before)
{
	static struct ja_core core;
	static struct ime_output out;
	const struct ja_segment *segment;
	bool ready;
	int differs;

	/* Fuku wo kiru, as the table orders it. */
	ready = open_core(&core, user_name, true);
	check(ready, "across: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "fukuwokiru");
	check(ready && core.segment_count == 2U, "across: two segments");
	if (!ready || core.segment_count != 2U) {
		ja_core_close(&core);
		return;
	}
	segment = &core.segments[0];
	differs = strcmp(segment->candidates[segment->selected], first);
	check(differs == 0, "across: the first clause");
	segment = &core.segments[1];
	differs = strcmp(segment->candidates[segment->selected], second);
	check(differs == 0, "across: the second clause");

	/* Committing the first clause keeps the word before the particle. */
	ime_output_clear(&out);
	ja_core_commit_focus(&core, &out);
	check(core.left.lexeme == LEXEME_WO, "across: the particle is kept");
	check(core.left.before == before, "across: the word before the particle is kept");

	/* The rest converted again still has it. */
	ja_core_cancel_conversion(&core);
	ready = ja_core_convert(&core);
	check(ready && core.segment_count == 1U, "across: converted again");
	if (ready && core.segment_count == 1U) {
		segment = &core.segments[0];
		differs = strcmp(segment->candidates[segment->selected], second);
		if (differs != 0)
			fprintf(stderr, "again: %s\n", segment->candidates[segment->selected]);
		check(differs == 0, "across: the second clause again");
	}

	ja_core_close(&core);
}

/* One character committed after the conversion keeps no word before it. */
static void
case_engine_across_character(void)
{
	static struct ja_core core;
	static struct ime_output out;
	bool ready;

	/* The first character of the first clause. */
	ready = open_core(&core, "user-across-character", true);
	check(ready, "across character: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "fukuwokiru");
	check(ready, "across character: convert");
	if (ready) {
		ime_output_clear(&out);
		ja_core_commit_char(&core, &out);
		check(core.left.before == 0U, "across character: nothing is before it");
	}

	ja_core_close(&core);
}

/* The first clause and the first two writings of the second, for every everyday case. */
static void
case_everyday(
	bool across)
{
	static struct ja_core core;
	const struct everyday_case *one;
	const char *const *expected;
	const struct ja_segment *segment;
	char user_name[64];
	size_t index;
	bool ready;
	bool same;
	int differs;

	/* Each case with a user dictionary of its own. */
	for (index = 0; index < sizeof(everyday_cases) / sizeof(everyday_cases[0]); index++) {
		one = &everyday_cases[index];
		expected = one->plain;
		if (across)
			expected = one->across;

		(void)snprintf(user_name, sizeof(user_name), "user-everyday-%d-%zu", (int)across, index);
		ready = open_core(&core, user_name, true);
		check(ready, one->what);
		if (!ready)
			continue;
		ready = convert_typed(&core, one->letters);
		same = ready && core.segment_count == 2U;

		/* The clauses as expected. */
		if (same) {
			segment = &core.segments[0];
			differs = strcmp(segment->candidates[segment->selected], one->left[across]);
			if (differs != 0)
				same = false;
			segment = &core.segments[1];
			differs = strcmp(segment->candidates[0], expected[0]);
			if (differs != 0)
				same = false;
			differs = strcmp(segment->candidates[1], expected[1]);
			if (differs != 0)
				same = false;
			if (!same)
				fprintf(stderr, "  %s | %s %s\n", core.segments[0].candidates[core.segments[0].selected],
					segment->candidates[0], segment->candidates[1]);
		}
		if (!same)
			fprintf(stderr, "%s with across costs: %d\n", one->what, (int)across);
		check(same, one->what);
		ja_core_close(&core);
	}
}

/* The writings of the two clauses, for every case of a group. */
static void
case_two_clauses(
	const struct two_clause_case *cases,
	size_t count,
	const char *group)
{
	static struct ja_core core;
	const struct two_clause_case *one;
	const struct ja_segment *segment;
	char user_name[64];
	size_t index;
	bool ready;
	bool same;
	int differs;

	/* Each case with a user dictionary of its own. */
	for (index = 0; index < count; index++) {
		one = &cases[index];

		(void)snprintf(user_name, sizeof(user_name), "user-%s-%zu", group, index);
		ready = open_core(&core, user_name, true);
		check(ready, one->what);
		if (!ready)
			continue;
		ready = convert_typed(&core, one->letters);
		same = ready && core.segment_count == 2U;

		/* The clauses as expected. */
		if (same) {
			segment = &core.segments[0];
			differs = strcmp(segment->candidates[segment->selected], one->left);
			if (differs != 0)
				same = false;
			segment = &core.segments[1];
			differs = strcmp(segment->candidates[segment->selected], one->expected);
			if (differs != 0)
				same = false;
			if (!same)
				fprintf(stderr, "  %s | %s\n", core.segments[0].candidates[core.segments[0].selected],
					segment->candidates[segment->selected]);
		}

		if (!same)
			fprintf(stderr, "%s in %s\n", one->what, group);
		check(same, one->what);
		ja_core_close(&core);
	}
}

/* A writing of the verb the user chose after a te form comes first the next time. */
static void
case_helper_chosen(void)
{
	static struct ja_core core;
	static struct ime_output out;
	const struct ja_segment *segment;
	bool ready;
	int differs;

	/* Chooses the writing in its own letters and commits. */
	ready = open_core(&core, "user-helper-chosen", true);
	check(ready, "helper chosen: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "tabetemiyou");
	ready = ready && core.segment_count == 2U;
	if (ready) {
		ja_core_move_focus(&core, 1);
		ready = choose(&core, WORD_SEE);
	}

	check(ready, "helper chosen: choose the writing");
	if (ready) {
		ime_output_clear(&out);
		ja_core_commit(&core, &out);

		/* The same letters again. */
		ready = convert_typed(&core, "tabetemiyou");
		check(ready && core.segment_count == 2U, "helper chosen: converted again");
		if (ready && core.segment_count == 2U) {
			segment = &core.segments[1];
			differs = strcmp(segment->candidates[segment->selected], WORD_SEE);
			check(differs == 0, "helper chosen: the chosen writing is first");
		}
	}

	ja_core_close(&core);
}

/* The clauses the letters split into, with their chosen writings. */
static void
case_split(
	const char *user_name,
	const char *letters,
	const char *expected)
{
	static struct ja_core core;
	char joined[TEST_PATH_MAX];
	bool ready;
	int differs;

	ready = open_core(&core, user_name, true);
	check(ready, "split: open");
	if (!ready)
		return;
	ready = convert_typed(&core, letters);
	check(ready, "split: convert");
	if (ready) {
		join_clauses(&core, joined, sizeof(joined));
		differs = strcmp(joined, expected);
		if (differs != 0)
			fprintf(stderr, "%s: %s\n", letters, joined);
		check(differs == 0, "split: the clauses");
	}

	ja_core_close(&core);
}

/* A split the user made is taken the next time, however cheap the table's one word is. */
static void
case_split_chosen(void)
{
	static struct ja_core core;
	static struct ime_output out;
	char joined[TEST_PATH_MAX];
	bool ready;
	int differs;

	/* Shortens the first clause to its first word, converts it and commits. */
	ready = open_core(&core, "user-split-chosen", true);
	check(ready, "split chosen: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "amekaze");
	check(ready && core.segment_count == 1U, "split chosen: one clause");
	if (ready) {
		ja_core_resize_focus(&core, -1);
		ja_core_resize_focus(&core, -1);

		/* Converts the shortened clause (the space bar) and turns back to the first word's writing. */
		ja_core_next_candidate(&core, 1);
		(void)choose(&core, SPLIT_AME);
		join_clauses(&core, joined, sizeof(joined));
		differs = strcmp(joined, SPLIT_AME_KAZE);
		check(differs == 0, "split chosen: taken apart");
		ime_output_clear(&out);
		ja_core_commit(&core, &out);

		/* The same letters again. */
		ready = convert_typed(&core, "amekaze");
		check(ready, "split chosen: converted again");
		if (ready) {
			join_clauses(&core, joined, sizeof(joined));
			differs = strcmp(joined, SPLIT_AME_KAZE);
			if (differs != 0)
				fprintf(stderr, "split chosen: %s\n", joined);
			check(differs == 0, "split chosen: the split is kept");
		}
	}

	ja_core_close(&core);
}

/* Each written case, with a user dictionary of its own. */
static void
case_written(
	const struct written_case *cases,
	size_t count,
	const char *group)
{
	static struct ja_core core;
	const struct written_case *one;
	char user_name[64];
	char joined[TEST_PATH_MAX];
	const char *found;
	size_t index;
	bool ready;
	bool same;
	int differs;

	for (index = 0; index < count; index++) {
		one = &cases[index];

		(void)snprintf(user_name, sizeof(user_name), "user-%s-%zu", group, index);
		ready = open_core(&core, user_name, true);
		check(ready, one->what);
		if (!ready)
			continue;
		ready = convert_typed(&core, one->letters);
		check(ready, one->what);
		if (!ready) {
			ja_core_close(&core);
			continue;
		}
		join_clauses(&core, joined, sizeof(joined));

		/* The whole writing, a part it has and a part it lacks, as the case names them. */
		same = true;
		if (one->expected != NULL) {
			differs = strcmp(joined, one->expected);
			if (differs != 0)
				same = false;
		}
		if (one->has != NULL) {
			found = strstr(joined, one->has);
			if (found == NULL)
				same = false;
		}
		if (one->lacks != NULL) {
			found = strstr(joined, one->lacks);
			if (found != NULL)
				same = false;
		}

		if (!same)
			fprintf(stderr, "%s: %s: %s\n", one->what, one->letters, joined);
		check(same, one->what);
		ja_core_close(&core);
	}
}

/*
 * A reading of the head, a letter repeated and the tail converts: the
 * honorific words are looked for up to the ends of the reading and of the
 * longest headword.
 */
static void
case_honorific_long(
	const char *head,
	const char *repeated,
	size_t count,
	const char *tail)
{
	static struct ja_core core;
	char letters[JA_UNITS_MAX + 64U];
	size_t length;
	size_t index;
	bool ready;

	length = 0;
	letters[0] = '\0';
	length += (size_t)snprintf(letters + length, sizeof(letters) - length, "%s", head);
	for (index = 0; index < count && length < sizeof(letters); index++)
		length += (size_t)snprintf(letters + length, sizeof(letters) - length, "%s", repeated);
	(void)snprintf(letters + length, sizeof(letters) - length, "%s", tail);

	ready = open_core(&core, "user-honorific-long", true);
	check(ready, "honorific long: open");
	if (!ready)
		return;
	ready = convert_typed(&core, letters);
	check(ready, "honorific long: converted");
	ja_core_close(&core);
}

/* Writes the chosen writings of the clauses with a bar between them; out has room for them. */
static void
join_clauses(
	const struct ja_core *core,
	char *out,
	size_t size)
{
	const struct ja_segment *segment;
	size_t length;
	size_t index;
	int written;

	/* One clause after another, while they fit. */
	length = 0;
	out[0] = '\0';
	for (index = 0; index < core->segment_count; index++) {
		segment = &core->segments[index];
		written = snprintf(out + length, size - length, "%s%s", index == 0U ? "" : "|",
				   segment->candidates[segment->selected]);
		if (written < 0 || (size_t)written >= size - length)
			return;
		length += (size_t)written;
	}
}

/* A word converted alone keeps the dictionary's first writing. */
static void
case_everyday_alone(
	const char *user_name,
	const char *letters,
	const char *expected)
{
	static struct ja_core core;
	const struct ja_segment *segment;
	bool ready;
	int differs;

	ready = open_core(&core, user_name, true);
	check(ready, "alone: open");
	if (!ready)
		return;
	ready = convert_typed(&core, letters);
	check(ready && core.segment_count == 1U, "alone: one clause");
	if (ready && core.segment_count == 1U) {
		segment = &core.segments[0];
		differs = strcmp(segment->candidates[segment->selected], expected);
		if (differs != 0)
			fprintf(stderr, "%s: %s\n", letters, segment->candidates[segment->selected]);
		check(differs == 0, "alone: the dictionary's word");
	}

	ja_core_close(&core);
}

/* A writing the user chose comes first the next time. */
static void
case_everyday_chosen(void)
{
	static struct ja_core core;
	static struct ime_output out;
	const struct ja_segment *segment;
	bool ready;
	int differs;

	/* Chooses the other writing and commits. */
	ready = open_core(&core, "user-chosen", true);
	check(ready, "chosen: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "kutuwokiru");
	ready = ready && core.segment_count == 2U;
	if (ready) {
		ja_core_move_focus(&core, 1);
		ready = choose(&core, WORD_CUT);
	}
	check(ready, "chosen: choose the writing");
	if (ready) {
		ime_output_clear(&out);
		ja_core_commit(&core, &out);

		/* The same letters again. */
		ready = convert_typed(&core, "kutuwokiru");
		check(ready && core.segment_count == 2U, "chosen: converted again");
		if (ready && core.segment_count == 2U) {
			segment = &core.segments[1];
			differs = strcmp(segment->candidates[segment->selected], WORD_CUT);
			check(differs == 0, "chosen: the chosen writing is first");
		}
	}

	ja_core_close(&core);
}

/* The word kept after a partial commit still puts the table's word first. */
static void
case_everyday_kept(void)
{
	static struct ja_core core;
	static struct ime_output out;
	const struct ja_segment *segment;
	bool ready;
	int differs;

	ready = open_core(&core, "user-kept", true);
	check(ready, "kept: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "kutuwokiru");
	check(ready && core.segment_count == 2U, "kept: two clauses");
	if (ready && core.segment_count == 2U) {
		ime_output_clear(&out);
		ja_core_commit_focus(&core, &out);
		ja_core_cancel_conversion(&core);
		ready = ja_core_convert(&core);
		check(ready && core.segment_count == 1U, "kept: converted again");
		if (ready && core.segment_count == 1U) {
			segment = &core.segments[0];
			differs = strcmp(segment->candidates[segment->selected], WORD_WEAR);
			if (differs != 0)
				fprintf(stderr, "kept: %s\n", segment->candidates[segment->selected]);
			check(differs == 0, "kept: the verb of the shoes");
		}
	}

	ja_core_close(&core);
}

/* Opens a core over the table and the dictionary, with a user dictionary of its own. */
static bool
open_core(
	struct ja_core *core,
	const char *user_name,
	bool learning)
{
	static char dictionary[TEST_PATH_MAX];
	static char user[TEST_PATH_MAX];
	static char table[TEST_PATH_MAX];
	static char supplement[TEST_PATH_MAX];
	struct ja_config config;
	int error;

	/* The files of the working directory. */
	(void)snprintf(dictionary, sizeof(dictionary), "%s/dict.skk", test_workdir);
	(void)snprintf(user, sizeof(user), "%s/%s", test_workdir, user_name);
	(void)snprintf(table, sizeof(table), "%s/%s", test_workdir, test_table);

	memset(&config, 0, sizeof(config));
	config.system_dictionary = dictionary;
	config.user_dictionary = user;
	config.model = table;
	if (test_supplemented) {
		(void)snprintf(supplement, sizeof(supplement), "%s/supplement.skk", test_workdir);
		config.supplement_dictionary = supplement;
	}
	memset(core, 0, sizeof(*core));
	error = ja_core_open(core, &config);
	if (error != 0)
		return false;
	ja_core_set_learning(core, learning);

	/* Succeeded: the core can be typed into. */
	return true;
}

/* Types the letters and converts them, with the focus on the first segment. */
static bool
convert_typed(
	struct ja_core *core,
	const char *letters)
{
	size_t index;
	bool converted;

	/* One letter for each key. */
	for (index = 0; letters[index] != '\0'; index++)
		(void)ja_core_type(core, letters[index]);

	converted = ja_core_convert(core);
	if (!converted)
		return false;
	ja_core_move_focus(core, -(int)core->segment_count);

	/* Succeeded: the composition is converted. */
	return true;
}

/* Turns the focused segment's candidate to a written one. */
static bool
choose(
	struct ja_core *core,
	const char *written)
{
	const struct ja_segment *segment;
	size_t turn;
	int differs;

	/* At most one whole turn over the candidates. */
	segment = &core->segments[core->focus];
	for (turn = 0; turn <= segment->candidate_count; turn++) {
		differs = strcmp(segment->candidates[segment->selected], written);
		if (differs == 0)
			return true;
		ja_core_next_candidate(core, 1);
	}

	/* The writing is not among the candidates. */
	fprintf(stderr, "no candidate %s\n", written);
	return false;
}

/* The candidates of the engine carry the word before the last one. */
static void
case_engine_candidates(void)
{
	static struct ja_core core;
	bool ready;
	bool holds;

	/* Fuku wo kiru, two segments. */
	ready = open_core(&core, "user-list", true);
	check(ready, "engine: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "fukuwokiru");
	check(ready && core.segment_count == 2U, "engine: two segments");
	if (!ready || core.segment_count != 2U) {
		ja_core_close(&core);
		return;
	}

	/* The first segment's writings, and the second's. */
	holds = has_before(&core.segments[0], WORD_LUCK_WO, LEXEME_FUKU_LUCK);
	check(holds, "engine: luck is before the particle");
	holds = has_before(&core.segments[0], WORD_CLOTHES_WO, LEXEME_FUKU_CLOTHES);
	check(holds, "engine: clothes are before the particle");
	holds = has_before(&core.segments[0], WORD_VICE_WO, 0U);
	check(holds, "engine: a word the table has not gives 0");
	holds = has_before(&core.segments[0], KANA_FUKUWO, 0U);
	check(holds, "engine: the reading as it is gives 0");
	holds = has_before(&core.segments[1], WORD_CUT, LEXEME_WO);
	check(holds, "engine: the particle is before the verb");

	ja_core_close(&core);
}

/* Committing the first segment keeps the word before its last one. */
static void
case_engine_commit(
	const char *user_name,
	const char *choice,
	uint32_t before)
{
	static struct ja_core core;
	static struct ime_output out;
	bool ready;

	/* The first segment with the chosen writing. */
	ready = open_core(&core, user_name, true);
	check(ready, "commit: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "fukuwokiru");
	ready = ready && choose(&core, choice);
	check(ready, "commit: choose the writing");
	if (ready) {
		ime_output_clear(&out);
		ja_core_commit_focus(&core, &out);
		check(core.left.present, "commit: the context is kept");
		check(core.left.lexeme == LEXEME_WO, "commit: the particle is kept");
		if (core.left.before != before)
			fprintf(stderr, "%s: kept before %u, expected %u\n", choice, (unsigned)core.left.before, (unsigned)before);
		check(core.left.before == before, "commit: the word before the particle is kept");
	}

	ja_core_close(&core);
}

/* Committing one character keeps no word before it. */
static void
case_engine_commit_character(void)
{
	static struct ja_core core;
	static struct ime_output out;
	bool ready;

	/* The first character of the first segment. */
	ready = open_core(&core, "user-character", true);
	check(ready, "character: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "fukuwokiru");
	check(ready, "character: convert");
	if (ready) {
		ime_output_clear(&out);
		ja_core_commit_char(&core, &out);
		check(core.left.present, "character: the context is kept");
		check(core.left.lexeme == 1U, "character: an unknown word is kept");
		check(core.left.before == 0U, "character: nothing is before it");
	}

	ja_core_close(&core);
}

/* Without learning no context is kept, so none is added to it. */
static void
case_engine_without_learning(void)
{
	static struct ja_core core;
	static struct ime_output out;
	bool ready;

	/* The same commit as before, with learning off. */
	ready = open_core(&core, "user-private", false);
	check(ready, "private: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "fukuwokiru");
	check(ready, "private: convert");
	if (ready) {
		ime_output_clear(&out);
		ja_core_commit_focus(&core, &out);
		check(!core.left.present, "private: no context is kept");
		check(core.left.before == 0U, "private: no word before is kept");
	}

	ja_core_close(&core);
}

/* The word before the particle is the noun of the committed segment only. */
static void
case_engine_long(void)
{
	static struct ja_core core;
	static struct ime_output out;
	bool ready;

	/* Three segments; the first is committed. */
	ready = open_core(&core, "user-long", true);
	check(ready, "long: open");
	if (!ready)
		return;
	ready = convert_typed(&core, "fukuwofukuwokiru");
	check(ready, "long: convert");
	if (ready) {
		ime_output_clear(&out);
		ja_core_commit_focus(&core, &out);
		check(core.left.lexeme == LEXEME_WO, "long: the particle is kept");
		check(core.left.before == LEXEME_FUKU_LUCK, "long: the noun before it is kept");
	}

	ja_core_close(&core);
}
