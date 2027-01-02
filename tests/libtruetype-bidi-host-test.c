/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of libtruetype's order of a line with right-to-left text
 * (bidi.c) and its forms of Arabic letters (arabic.c).  The levels expected are
 * those of the Unicode Bidirectional Algorithm (UAX #9); the forms are
 * compared with libbrowser's, which come from a table made of the Unicode
 * Character Database.
 *
 *   sh tests/libtruetype-bidi-host-test.sh
 */

#include <truetype/truetype.h>

#include "text/text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A line, and its runs as "start-end:level" from the left (empty: drawn as written). */
struct line {
	const char *text;
	const char *runs;
};

static int failures;

static void
check_lines(void)
{
	static const struct line lines[] = {
		{ "", "" },
		{ "plain (text) 12", "" },
		{ "日本語 é", "" },
		{ "אב", "0-4:1" },
		{ "a אב b", "0-2:0 2-6:1 6-8:0" },
		{ "אב.txt", "5-8:2 0-5:1" },
		{ "אב (ab).cd", "10-12:2 8-10:1 6-8:2 0-6:1" },
		{ "a (אב) b", "0-3:0 3-7:1 7-10:0" },
		{ "אב 12.5%", "5-10:2 0-5:1" },
		{ "אב -5", "6-7:2 0-6:1" },
		{ "سل 1+2", "7-8:2 6-7:1 5-6:2 0-5:1" },
		{ "a סב 12 b", "0-2:0 7-9:2 2-7:1 9-11:0" },
		{ "אב  ", "0-6:1" },
		{ "a ב  ", "0-2:0 2-4:1 4-6:0" },
		{ "\u202eabc", "" },
		{ "\xd7", "" },
		{ "א\xff", "0-3:1" }
	};
	struct truetype_bidi_run runs[TRUETYPE_BIDI_RUNS];
	char got[256];
	size_t used;
	unsigned count;
	unsigned index;
	unsigned at;
	int base;

	for (index = 0; index < sizeof(lines) / sizeof(lines[0]); index++) {
		count = truetype_bidi_runs(lines[index].text, strlen(lines[index].text), runs, &base);
		got[0] = '\0';
		used = 0;
		for (at = 0; at < count; at++)
			used += (size_t)snprintf(got + used, sizeof(got) - used, "%s%zu-%zu:%d", at > 0U ? " " : "", runs[at].start, runs[at].end, runs[at].level);
		if (strcmp(got, lines[index].runs) != 0) {
			printf("FAIL \"%s\": %s, not %s\n", lines[index].text, got, lines[index].runs);
			failures++;
		}
	}
}

/* Writes a character of two or three bytes or of ASCII, and returns its size. */
static size_t
put(
	char *out,
	uint32_t code_point)
{
	if (code_point < 0x80U) {
		out[0] = (char)code_point;
		return 1U;
	}
	if (code_point < 0x800U) {
		out[0] = (char)(0xc0U | (code_point >> 6));
		out[1] = (char)(0x80U | (code_point & 0x3fU));
		return 2U;
	}
	out[0] = (char)(0xe0U | (code_point >> 12));
	out[1] = (char)(0x80U | ((code_point >> 6) & 0x3fU));
	out[2] = (char)(0x80U | (code_point & 0x3fU));
	return 3U;
}

/* The same forms as libbrowser's, in words made by chance. */
static void
check_forms(void)
{
	static const uint16_t often[] = { 0x200d, 0x20, 0x61, 0x640, 0x644, 0x627, 0x622, 0x623, 0x625, 0x64e, 0x628, 0x631, 0x621, 0x3042 };
	uint16_t units[8];
	size_t places[9];
	char bytes[32];
	uint32_t wanted;
	uint32_t form;
	size_t taken;
	size_t length;
	size_t end;
	int count;
	int round;
	int index;
	int found;

	srand(1);
	for (round = 0; round < 100000; round++) {
		count = 1 + rand() % 7;
		length = 0;
		for (index = 0; index < count; index++) {
			units[index] = (uint16_t)(0x600 + rand() % 0xf0);
			if (rand() % 3 != 0)
				units[index] = often[(size_t)rand() % (sizeof(often) / sizeof(often[0]))];
			places[index] = length;
			length += put(bytes + length, units[index]);
		}
		places[count] = length;
		for (index = 0; index < count; index++) {
			found = text_arabic_form(units, (size_t)count, (size_t)index, (size_t)count, 1, &wanted, &taken);
			if (!found) {
				wanted = units[index];
				taken = 1U;
			}
			end = places[index + 1];
			form = truetype_arabic_form(bytes, length, places[index], &end, units[index]);
			if (form != wanted || end != places[(size_t)index + taken]) {
				printf("FAIL U+%04X: U+%04X, not U+%04X\n", units[index], (unsigned)form, (unsigned)wanted);
				failures++;
				return;
			}
		}
	}
}

int
main(void)
{
	check_lines();
	check_forms();
	if (truetype_bidi_mirror('(') != ')' || truetype_bidi_mirror(0x300dU) != 0x300cU || truetype_bidi_mirror('a') != 'a') {
		printf("FAIL mirror\n");
		failures++;
	}
	if (failures != 0)
		return 1;
	return 0;
}
