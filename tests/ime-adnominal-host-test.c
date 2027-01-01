/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of adnominal words: words that stand before a noun, never
 * change and take no particle (小さな, 大きな, おかしな).  The dictionary
 * annotates them 連体詞 and the table of words has a class for them; both are
 * those of the source tree, and each case is converted as it is typed.  The
 * adjectives those words resemble and the な that ends a sentence are here too.
 */

#include "ja.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Room for one conversion. */
#define TEST_TEXT_MAX		256U

/* One case: what is typed, and the text its first candidates make. */
struct adnominal_case {
	const char *letters;
	const char *expected;
};

static struct ja_core test_core;
static unsigned test_failures;

static const struct adnominal_case test_cases[] = {
	/* An adnominal word before a noun, or before an adjective and a noun. */
	{ "tiisanaotodekakenagasitekudasai", "小さな音でかけ流してください" },
	{ "ookinakoedehanasu", "大きな声で話す" },
	{ "okasinahito", "おかしな人" },
	{ "tiisanaie", "小さな家" },
	{ "ookinakinositade", "大きな木の下で" },
	{ "okasinasiroiinu", "おかしな白い犬" },
	{ "toarutiisanamura", "とある小さな村" },
	{ "taisitaryoudehanai", "大した量ではない" },
	{ "kakutarushouko", "確たる証拠" },
	{ "akuruhi", "明くる日" },

	/* The の that stands for a noun follows one all the same. */
	{ "ookinanogaaru", "大きなのがある" },

	/* No other particle does: the word is another one. */
	{ "okasinanodetabetekudasai", "お菓子なので食べてください" },
	{ "okasinadomokau", "お菓子なども買う" },
	{ "hitogaooinaruhodo", "人が多いなるほど" },

	/* The adjectives of the same stems still change. */
	{ "tiisaiie", "小さい家" },
	{ "tiisakukaku", "小さく書く" },
	{ "tiisakereba", "小さければ" },
	{ "ookikunaru", "大きくなる" },

	/* Every form of an adjective, those of おかしい among them, is a word of its own. */
	{ "okasiinatoomotta", "おかしいなと思った" },
	{ "okasikereba", "おかしければ" },
	{ "okasikutewaratta", "おかしくて笑った" },
	{ "okasikatta", "おかしかった" },
	{ "okasigaoisii", "お菓子がおいしい" },
	{ "okasidukuri", "お菓子づくり" },
	{ "kurusiinatoomotta", "苦しいなと思った" },
	{ "mazusiikuni", "貧しい国" },
	{ "osiisiai", "惜しい試合" },
	{ "arigataihanasi", "ありがたい話" },
	{ "omotainimotuwomotu", "重たい荷物を持つ" },

	/* The な that ends a sentence, after a word a sentence can end with. */
	{ "iinatoomotta", "いいなと思った" },
	{ "omosirokattanatoomou", "面白かったなと思う" },
	{ "ikunatoitta", "行くなと言った" },
	{ "samuina", "寒いな" },

	/* The な of a noun's own, and the nouns that begin with it. */
	{ "iinamae", "いい名前" },
	{ "hondana", "本棚" },
	{ "nagainatuyasumi", "長い夏休み" },

	/* A name that reads like the place under a tree. */
	{ "watasinonamaehakinositadesu", "私の名前は木下です" },

	/* The verb alone. */
	{ "kakenagasitekudasai", "かけ流してください" },
	{ "kakenagasi", "かけ流し" }
};

static void convert_case(const struct adnominal_case *example);

/*
 * Converts each case with the dictionary and the table the arguments name;
 * the exit status is 0 when all of them passed.
 */
int
main(
	int argc,
	char **argv)
{
	struct ja_config config;
	size_t index;
	int error;

	if (argc != 4) {
		fprintf(stderr, "usage: %s DICTIONARY TABLE USER-DICTIONARY\n", argv[0]);
		return EXIT_FAILURE;
	}

	/* The one dictionary of two parts, as the input method reads it; the user dictionary does not exist. */
	memset(&config, 0, sizeof(config));
	config.system_dictionary = argv[1];
	config.model = argv[2];
	config.user_dictionary = argv[3];

	error = ja_core_open(&test_core, &config);
	if (error != 0 || !test_core.has_supplement || test_core.convert == NULL) {
		fprintf(stderr, "the engine does not open: %d, table %d\n", error, test_core.model_error);
		return EXIT_FAILURE;
	}

	ja_core_set_learning(&test_core, false);

	for (index = 0; index < sizeof(test_cases) / sizeof(test_cases[0]); index++)
		convert_case(&test_cases[index]);

	ja_core_close(&test_core);

	/* Failed: some case has another conversion. */
	if (test_failures != 0U)
		return EXIT_FAILURE;

	/* Succeeded: every case is as expected. */
	return EXIT_SUCCESS;
}

/* Types the letters of a case, converts them and compares the first candidates. */
static void
convert_case(
	const struct adnominal_case *example)
{
	char text[TEST_TEXT_MAX];
	const struct ja_segment *segment;
	const char *letter;
	size_t index;
	size_t length;
	int differs;

	ja_core_clear(&test_core);
	for (letter = example->letters; *letter != '\0'; letter++)
		(void)ja_core_type(&test_core, *letter);

	(void)ja_core_convert(&test_core);

	/* The text of every clause. */
	text[0] = '\0';
	length = 0;
	for (index = 0; index < test_core.segment_count && length < sizeof(text); index++) {
		segment = &test_core.segments[index];
		length += (size_t)snprintf(text + length, sizeof(text) - length, "%s", segment->candidates[segment->selected]);
	}

	/* Counts a case that reads otherwise. */
	differs = strcmp(text, example->expected);
	if (differs != 0) {
		printf("FAIL %s: %s, not %s\n", example->letters, text, example->expected);
		test_failures++;
		return;
	}

	printf("ok %s\n", example->letters);
}
