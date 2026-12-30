/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Grapheme clusters: where one user-perceived character ends and the next
 * begins, by the rules of Unicode's extended grapheme clusters (UAX #29,
 * GB3 to GB13, with the conjunct rule GB9c).
 *
 * The rules look at the character before and the one that comes, and at
 * a little of what came earlier (how many regional indicators in a row, an
 * emoji before a joiner, a conjunct's linker), so a walk keeps a
 * struct text_cluster that text_cluster_add updates one code point at a
 * time.
 */

#include "text/grapheme.h"
#include "text/text.h"

/* What a walk remembers of the cluster so far (in text_cluster's flags). */
#define CLUSTER_OPEN	1U	/* A character has been added. */
#define CLUSTER_RI_ODD	2U	/* The regional indicators at the end of the cluster are an odd number. */
#define CLUSTER_PICT	4U	/* An emoji, then only Extend characters. */
#define CLUSTER_PICT_ZWJ	8U	/* An emoji, then Extend characters, then a zero width joiner. */
#define CLUSTER_INCB	16U	/* A consonant, then only Extend and Linker characters. */
#define CLUSTER_LINKED	32U	/* The consonant has been followed by a Linker. */

/*
 * The most units text_cluster_start goes back to find where a cluster surely
 * starts: a longer cluster (a page can give any number of marks) is cut there.
 */
#define CLUSTER_BACK_MAX	4096U

static unsigned grapheme_property(uint32_t c);
static int grapheme_sure_start(const uint16_t *text, size_t offset);
static uint32_t grapheme_before(const uint16_t *text, size_t offset, size_t *used);

/*
 * Tells whether a code point has the Extended_Pictographic property (an
 * emoji or a symbol that may be drawn as one).
 */
int
text_grapheme_pictographic(
	uint32_t code_point)
{
	unsigned property;

	property = grapheme_property(code_point);
	if ((property & TEXT_GCB_PICTOGRAPHIC) == 0U)
		return 0;

	/* Succeeded: the code point is pictographic. */
	return 1;
}

/*
 * Finds the property of a code point: its Grapheme_Cluster_Break and the
 * flags of the table.
 */
static unsigned
grapheme_property(
	uint32_t c)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The printable ASCII characters are all Other. */
	if (c >= 0x20U && c <= 0x7eU)
		return TEXT_GCB_OTHER;

	/* The Hangul syllables are computed: one in 28 has no final consonant. */
	if (c >= 0xac00U && c <= 0xd7a3U) {
		if ((c - 0xac00U) % 28U == 0)
			return TEXT_GCB_LV;
		return TEXT_GCB_LVT;
	}

	/* Anything else is in the table or is Other. */
	low = 0;
	high = text_grapheme_range_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (c < text_grapheme_ranges[middle].first) {
			high = middle;
		} else if (c > text_grapheme_ranges[middle].last) {
			low = middle + 1U;
		} else {
			return text_grapheme_ranges[middle].property;
		}
	}
	return TEXT_GCB_OTHER;
}

/*
 * Adds a code point to a walk and tells whether it continues the cluster
 * so far (1) or starts a new one (0).  A zeroed walk is before the first
 * code point, which starts a cluster.
 */
int
text_cluster_add(
	struct text_cluster *cluster,
	uint32_t code_point)
{
	unsigned next;
	unsigned a;
	unsigned b;
	unsigned flags;
	unsigned kept;
	int joins;

	/* A printable ASCII character after another starts a cluster of its own, whose state is the same: most text is this. */
	if (code_point >= 0x20U && code_point <= 0x7eU && cluster->property == TEXT_GCB_OTHER && cluster->flags == CLUSTER_OPEN)
		return 0;

	/* The property of the character that came and of the one before. */
	next = grapheme_property(code_point);
	a = cluster->property & TEXT_GCB_MASK;
	b = next & TEXT_GCB_MASK;
	flags = cluster->flags;

	/* Decides whether the character continues the cluster, by the rules in their order. */
	joins = 0;
	if ((flags & CLUSTER_OPEN) == 0) {
		/* The first character starts a cluster. */
		joins = 0;
	} else if (a == TEXT_GCB_CR && b == TEXT_GCB_LF) {
		/* GB3: a carriage return and a line feed are one. */
		joins = 1;
	} else if (a == TEXT_GCB_CR || a == TEXT_GCB_LF || a == TEXT_GCB_CONTROL ||
	    b == TEXT_GCB_CR || b == TEXT_GCB_LF || b == TEXT_GCB_CONTROL) {
		/* GB4 and GB5: a control character stands alone. */
		joins = 0;
	} else if (a == TEXT_GCB_L && (b == TEXT_GCB_L || b == TEXT_GCB_V || b == TEXT_GCB_LV || b == TEXT_GCB_LVT)) {
		/* GB6: a leading jamo takes what follows in a syllable. */
		joins = 1;
	} else if ((a == TEXT_GCB_LV || a == TEXT_GCB_V) && (b == TEXT_GCB_V || b == TEXT_GCB_T)) {
		/* GB7. */
		joins = 1;
	} else if ((a == TEXT_GCB_LVT || a == TEXT_GCB_T) && b == TEXT_GCB_T) {
		/* GB8. */
		joins = 1;
	} else if (b == TEXT_GCB_EXTEND || b == TEXT_GCB_ZWJ || b == TEXT_GCB_SPACING_MARK) {
		/* GB9 and GB9a: a mark or a joiner stays with the character before. */
		joins = 1;
	} else if (a == TEXT_GCB_PREPEND) {
		/* GB9b: a prepended character stays with the one after. */
		joins = 1;
	} else if ((next & TEXT_GCB_INCB_CONSONANT) != 0 && (flags & CLUSTER_INCB) != 0 && (flags & CLUSTER_LINKED) != 0) {
		/* GB9c: a consonant joins the conjunct that a linker has linked to it. */
		joins = 1;
	} else if ((flags & CLUSTER_PICT_ZWJ) != 0 && (next & TEXT_GCB_PICTOGRAPHIC) != 0) {
		/* GB11: an emoji joined by a zero width joiner continues the emoji sequence. */
		joins = 1;
	} else if (a == TEXT_GCB_RI && b == TEXT_GCB_RI && (flags & CLUSTER_RI_ODD) != 0) {
		/* GB12 and GB13: regional indicators pair up. */
		joins = 1;
	}

	/* A cluster that starts here remembers what this character begins. */
	if (!joins) {
		kept = CLUSTER_OPEN;
		if (b == TEXT_GCB_RI)
			kept |= CLUSTER_RI_ODD;
		if ((next & TEXT_GCB_PICTOGRAPHIC) != 0)
			kept |= CLUSTER_PICT;
		if ((next & TEXT_GCB_INCB_CONSONANT) != 0)
			kept |= CLUSTER_INCB;
		cluster->property = next;
		cluster->flags = kept;
		return 0;
	}

	/* One that goes on counts this character in. */
	kept = CLUSTER_OPEN;

	/* The regional indicators are odd in number again when this one is not paired. */
	if (b == TEXT_GCB_RI && (flags & CLUSTER_RI_ODD) == 0)
		kept |= CLUSTER_RI_ODD;

	/* An emoji, Extend characters and then a joiner. */
	if (b == TEXT_GCB_ZWJ && (flags & CLUSTER_PICT) != 0)
		kept |= CLUSTER_PICT_ZWJ;
	if ((next & TEXT_GCB_PICTOGRAPHIC) != 0)
		kept |= CLUSTER_PICT;
	if (b == TEXT_GCB_EXTEND && (flags & CLUSTER_PICT) != 0)
		kept |= CLUSTER_PICT;

	/* A consonant, and the Linker and Extend characters that follow it. */
	if ((next & TEXT_GCB_INCB_CONSONANT) != 0) {
		kept |= CLUSTER_INCB;
	} else if ((flags & CLUSTER_INCB) != 0 && (next & TEXT_GCB_INCB_LINKER) != 0) {
		kept |= CLUSTER_INCB | CLUSTER_LINKED;
	} else if ((flags & CLUSTER_INCB) != 0 && (next & TEXT_GCB_INCB_EXTEND) != 0) {
		kept |= CLUSTER_INCB;
		kept |= flags & CLUSTER_LINKED;
	}

	cluster->property = next;
	cluster->flags = kept;
	return 1;
}

/*
 * Finds where the cluster that starts at a UTF-16 offset of a text ends:
 * the offset of the next cluster, or the text's length.  The offset must be
 * inside the text.
 */
size_t
text_cluster_end(
	const uint16_t *text,
	size_t length,
	size_t offset)
{
	struct text_cluster cluster;
	uint32_t code_point;
	size_t end;
	size_t used;

	/* The first character begins the cluster. */
	cluster.property = 0;
	cluster.flags = 0;
	used = wb_utf16_decode(text + offset, length - offset, &code_point);
	text_cluster_add(&cluster, code_point);
	end = offset + used;

	/* The characters that continue it come after. */
	while (end < length) {
		used = wb_utf16_decode(text + end, length - end, &code_point);
		if (!text_cluster_add(&cluster, code_point))
			break;
		end += used;
	}
	return end;
}

/*
 * Finds where the cluster that holds the unit before a UTF-16 offset of a
 * text starts.  The walk begins at a place before it where a cluster surely
 * starts, or CLUSTER_BACK_MAX units back (which may be inside a long cluster:
 * then the answer is inside it too); a run of regional indicators is gone
 * back to its first, whatever its length, to pair them as a walk forward does.
 */
size_t
text_cluster_start(
	const uint16_t *text,
	size_t length,
	size_t offset)
{
	uint32_t code_point;
	size_t start;
	size_t used;
	size_t end;
	int sure;

	/* The start of the text has no cluster before it. */
	if (offset > length)
		offset = length;
	if (offset == 0)
		return 0;

	/* Back to where a cluster surely starts. */
	start = offset - 1U;
	while (start > 0 && offset - start < CLUSTER_BACK_MAX) {
		sure = grapheme_sure_start(text, start);
		if (sure)
			break;
		start--;
	}

	/* Not between the halves of a surrogate pair. */
	if (start > 0 && text[start] >= 0xdc00U && text[start] <= 0xdfffU &&
	    text[start - 1U] >= 0xd800U && text[start - 1U] <= 0xdbffU)
		start--;

	/* Regional indicators pair from the first of their run. */
	(void)wb_utf16_decode(text + start, length - start, &code_point);
	if ((grapheme_property(code_point) & TEXT_GCB_MASK) == TEXT_GCB_RI) {
		while (start > 0) {
			code_point = grapheme_before(text, start, &used);
			if ((grapheme_property(code_point) & TEXT_GCB_MASK) != TEXT_GCB_RI)
				break;
			start -= used;
		}
	}

	/* The clusters from there, up to the one that reaches the offset. */
	while (start < offset) {
		end = text_cluster_end(text, length, start);
		if (end >= offset)
			break;
		start = end;
	}

	/* Succeeded: where that cluster starts. */
	return start;
}

/*
 * Tells whether a cluster surely starts at an offset inside a text: a
 * character below U+0300 that is no line feed, that no prepended character
 * stands before, and that no joiner has joined to an emoji.
 */
static int
grapheme_sure_start(
	const uint16_t *text,
	size_t offset)
{
	uint32_t before;
	size_t used;
	int pictographic;

	/* A mark, a jamo, a surrogate or a line feed may go on with what came before. */
	if (text[offset] >= 0x300U || text[offset] == 0x0aU)
		return 0;
	if (offset == 0)
		return 1;

	/* A prepended character takes it. */
	before = grapheme_before(text, offset, &used);
	if ((grapheme_property(before) & TEXT_GCB_MASK) == TEXT_GCB_PREPEND)
		return 0;

	/* So does a joiner, when it is a picture after an emoji's joiner. */
	pictographic = text_grapheme_pictographic(text[offset]);
	if (before == 0x200dU && pictographic)
		return 0;

	/* Succeeded: a cluster starts here. */
	return 1;
}

/* Reads the code point that ends right before an offset (not 0) of a text, and gives the units it takes. */
static uint32_t
grapheme_before(
	const uint16_t *text,
	size_t offset,
	size_t *used)
{
	uint32_t code_point;

	/* A surrogate pair, or one unit. */
	*used = 1;
	if (offset >= 2U && text[offset - 1U] >= 0xdc00U && text[offset - 1U] <= 0xdfffU &&
	    text[offset - 2U] >= 0xd800U && text[offset - 2U] <= 0xdbffU)
		*used = 2;
	(void)wb_utf16_decode(text + offset - *used, *used, &code_point);

	/* Succeeded: the code point. */
	return code_point;
}
