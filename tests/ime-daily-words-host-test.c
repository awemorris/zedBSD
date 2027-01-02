/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of words of daily writing: what is made with the name of a
 * language (日本語入力, whose 語 is no honorific ご), 後 and 語 after a noun,
 * the words for lines, and words with a second reading (追従 read ついじゅう).
 * The dictionary and the table of words are those of the source tree, and
 * each case is converted as it is typed.
 */

#include "ja.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Room for one conversion. */
#define TEST_TEXT_MAX		256U

/* One case: what is typed, and the text its first candidates make. */
struct words_case {
	const char *letters;
	const char *expected;
};

static struct ja_core test_core;
static unsigned test_failures;

static const struct words_case test_cases[] = {
	/* The 語 of a language before a word that also takes the honorific ご. */
	{ "nihonngonyuuryoku", "日本語入力" },
	{ "nihonngonyuuryokuwotukau", "日本語入力を使う" },
	{ "nihonngotaiou", "日本語対応" },
	{ "nihonngohyouzi", "日本語表示" },
	{ "chuugokugonyuuryoku", "中国語入力" },
	{ "kannkokugonyuuryoku", "韓国語入力" },
	{ "nihonngobann", "日本語版" },
	{ "nihonngoyakuwoyomu", "日本語訳を読む" },

	/* The honorific itself, and a number. */
	{ "konngogorennrakusimasu", "今後ご連絡します" },
	{ "naiyougokakuninnkudasai", "内容ご確認ください" },
	{ "gonyuuryokukudasai", "ご入力ください" },
	{ "nihonngoninn", "日本五人" },
	{ "nihonnzinngoninn", "日本人五人" },

	/* 後 after a noun. */
	{ "kaigigonirennrakusuru", "会議後に連絡する" },
	{ "sagyougonihoukokusuru", "作業後に報告する" },
	{ "hennkougononaiyou", "変更後の内容" },
	{ "kousinngoha", "更新後は" },
	{ "innsuto-rugoni", "インストール後に" },
	{ "suuzitugoni", "数日後に" },

	/* 語 after the nouns it follows. */
	{ "gaikokugono", "外国語の" },
	{ "bokokugoha", "母国語は" },
	{ "sennmonngoni", "専門語に" },
	{ "ruizigono", "類似語の" },
	{ "yoyakugoha", "予約語は" },
	{ "itariagoha", "イタリア語は" },

	/* Lines and axes. */
	{ "tatesenn", "縦線" },
	{ "tatesennwohiku", "縦線を引く" },
	{ "yokosenn", "横線" },
	{ "tennsenndekakomu", "点線で囲む" },
	{ "hasenn", "破線" },
	{ "keisenn", "罫線" },
	{ "kasennwohiku", "下線を引く" },
	{ "oresenngurahu", "折れ線グラフ" },
	{ "tatezikutoyokoziku", "縦軸と横軸" },

	/* The words read alike with them. */
	{ "kasenngahannrannsuru", "河川が氾濫する" },
	{ "shasennwohennkousuru", "車線を変更する" },
	{ "haisennnohi", "敗戦の日" },
	{ "sekaikakutiwotennsennsuru", "世界各地を転戦する" },

	/* Words with a second reading. */
	{ "tuijuu", "追従" },
	{ "tuijuusuru", "追従する" },
	{ "hennkanituijuusuru", "変化に追従する" },
	{ "tuijuudekinai", "追従できない" },
	{ "chouhukuwonozoku", "重複を除く" },
	{ "isonnkannkei", "依存関係" },
	{ "sakkyuunitaiousuru", "早急に対応する" },
	{ "hassokusuru", "発足する" },
	{ "yoronn", "世論" },

	/* The words read alike with those. */
	{ "chouhunisunndeimasu", "調布に住んでいます" },
	{ "nitiginnsousai", "日銀総裁" },
	{ "mottosiroutoomou", "もっと知ろうと思う" },
	{ "naiyounakigasuru", "ないような気がする" }
};

static void convert_case(const struct words_case *example);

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
	const struct words_case *example)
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
