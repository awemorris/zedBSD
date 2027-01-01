/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Text: the fonts, the glyphs of a code point at
 * a size, their advances and coverage bitmaps, and where a line may break.
 *
 * The first pass uses the fonts of the compositor image through libtruetype
 * at whole pixel sizes: a sans font (Inter), a monospace font (JetBrains
 * Mono) and a fallback for the characters the others lack (Droid Sans
 * Fallback, for Japanese).  Serif maps to the sans font until the image has
 * a serif font.  Bold is the regular glyph widened by a pixel.  Two glyphs of
 * one face that follow one another take the kerning of its file (kern.c),
 * which text_shaped_glyph adds to the first one's advance.  The only shaping
 * is a face's ligatures (text_ligature): a run
 * of characters its standard or required ligatures draw as one glyph (an
 * icon font's name of an icon), which the layout measures and the painting
 * draws by the glyph's number.  The layout, the painting and the caret take
 * a text's glyphs from one walk over it (text_shape_next).
 *
 * A page declares the faces its @font-face rules name, each with the
 * family, weights, style and unicode-range of its rule, and the faces that
 * share a family, weights and style (the rules that differ only in their
 * unicode-range) make up one composite face.  A declared face is not
 * fetched until a character in its range is measured or drawn: the text
 * system marks it wanted and the page fetches it, then opens it with
 * text_load_face_bytes.  Until it is open the character comes from the next
 * member of the composite that has it or from the fallback.  A style's
 * font-family finds a composite before the sans font.  Each face is
 * declared in the scope of the document whose sheet has it, and a style's
 * font-family finds only the composites of its document's scope.
 *
 * The files of the default fonts are read once for the process and every
 * text system opens its faces on the same bytes (a web font's file stays
 * with the page that loads it).  The fallback face is opened when a
 * character first needs it, and so is the face of a script (Arabic, Hebrew,
 * Thai, Hangul) or of signs and other scripts (libtruetype's truetype_script_of and
 * truetype_script_last).  The glyph cache is forgotten whole by
 * text_system_trim once it holds more than a limit.
 *
 * A text system is used by one thread at a time until it is shared
 * (text_system_share): then several threads may measure with it at once.
 * The glyph lookups, the choice of a font's families and the opening of the
 * faces they need go under the system's lock, a thread's own small cache of
 * glyphs (text_glyph_l1) answers the lookups it can without it, and the
 * calls that only read the faces (the metrics, the widths, the ligatures)
 * need nothing.  Declaring, loading and failing faces, trimming and closing
 * are not made while the system is shared.
 */

#ifndef KEILAND_BROWSER_TEXT_H
#define KEILAND_BROWSER_TEXT_H

#include "base/base.h"
#include "base/thread.h"
#include "text/palette.h"
#include "userland/desktop/paths.h"

#include <truetype/truetype.h>

/*
 * The faces a text system holds: sans, monospace, the fallback, the Japanese
 * fallback, the colour emoji font, the fonts of the other scripts and of signs
 * (the face of a script is TEXT_FACE_SCRIPT + enum truetype_script - 1), then
 * the page's web fonts.
 */
#define TEXT_FACE_SANS		0
#define TEXT_FACE_MONO		1
#define TEXT_FACE_FALLBACK	2
#define TEXT_FACE_FALLBACK_JA	3
#define TEXT_FACE_EMOJI		4
#define TEXT_FACE_SCRIPT	5
#define TEXT_FACE_WEB		(TEXT_FACE_SCRIPT + TRUETYPE_SCRIPTS)
#define TEXT_WEB_FACES		256
/* The most web faces the faces scripts made open (text_script_face): the rest are the style sheets'. */
#define TEXT_SCRIPT_WEB_FACES	192
/* The most web faces opened on the files of open faces for other weights: the rest are for the fonts still to arrive. */
#define TEXT_WEIGHT_FACES	128
#define TEXT_FACES		(TEXT_FACE_WEB + TEXT_WEB_FACES)

/* The most faces a text system holds declared (and composites, and chains): the glyph cache's key keeps a chain's number in 14 bits. */
#define TEXT_DECLARED_MAX	8192

/* The most composites a font draws from (the families of a font-family list the page has faces for, and its generic families). */
#define TEXT_CHAIN_MAX		8

/* The place of a chain a generic family of the list takes: the default face (the fallback faces stay after the chain). */
#define TEXT_CHAIN_DEFAULT	(-1)

/* The widest outline a glyph is drawn as, in 1/256 pixels (twice the most the glyph cache spreads it by). */
#define TEXT_STROKE_MAX		(64U << 8)

/* The default companions of the sans face (text_default_path): its bold face and the monospaced fallback of its signs. */
#define TEXT_PATH_BOLD		TEXT_FACE_WEB
#define TEXT_PATH_FALLBACK_MONO	(TEXT_FACE_WEB + 1)
#define TEXT_PATHS		(TEXT_FACE_WEB + 2)

_Static_assert(TEXT_FACES <= 512, "a face's number fits the 9 bits of a glyph's key");
_Static_assert(TRUETYPE_SCRIPTS < 64, "the scripts still to try fit the bits of one 64-bit word");

/*
 * The code points past Unicode's last from which text_glyph takes a glyph
 * of the font's face by its number (TEXT_GLYPH_NUMBERED + the glyph's
 * index): the glyph of a ligature, which no character maps to.  A glyph's
 * index is below a face's glyph count (a 16-bit value, which text_ligature
 * checks the glyph against), so these code points end below
 * TEXT_GLYPH_EMOJI's.
 */
#define TEXT_GLYPH_NUMBERED	0x110000U
#define TEXT_NUMBERED_LIMIT	0x10000U

/*
 * The code points from which text_glyph takes a glyph of the colour emoji
 * face by its number (TEXT_GLYPH_EMOJI + the glyph's index): the pictures of
 * the emoji sequences.  TEXT_GLYPH_EMOJI_UPRIGHT + the index is the same
 * picture standing unturned in vertical text.
 */
#define TEXT_GLYPH_EMOJI		0x120000U
#define TEXT_GLYPH_EMOJI_UPRIGHT	0x130000U

/*
 * The code points from which text_glyph takes the glyph of a code point
 * below TEXT_UPRIGHT_LIMIT standing upright in vertical text
 * (TEXT_GLYPH_UPRIGHT + the code point): its face's vertical form of it
 * (the 'vert', else 'vrt2', features) when the face has one, else its own
 * glyph.  They end below 0x200000 (a glyph's cache key keeps 21 bits of
 * the code point).
 */
#define TEXT_GLYPH_UPRIGHT	0x140000U
#define TEXT_UPRIGHT_LIMIT	0x40000U

/*
 * The code points from which text_glyph takes a character (below
 * TEXT_UPRIGHT_LIMIT) that is not drawn as an emoji's picture, asked for in
 * its text form: TEXT_GLYPH_PLAIN + the code point.
 */
#define TEXT_GLYPH_PLAIN	0x180000U

/*
 * The first of the code points text_glyph takes for a character (below
 * TEXT_UPRIGHT_LIMIT) drawn as a small capital: TEXT_GLYPH_SMALL + the code
 * point is that character at TEXT_SMALL_SCALE of the font's size.
 */
#define TEXT_GLYPH_SMALL	0x1c0000U
#define TEXT_GLYPH_IS_SMALL(code_point) \
	((code_point) >= TEXT_GLYPH_SMALL && (code_point) < TEXT_GLYPH_SMALL + TEXT_UPRIGHT_LIMIT)
#define TEXT_SMALL_SCALE	0.7f

/* text_font.caps: which characters are drawn as small capitals. */
#define TEXT_CAPS_LOWER		0x1U	/* the letters upper case changes, as their capitals */
#define TEXT_CAPS_OTHER		0x2U	/* every other character, as it is */

/* Tells whether a code point text_glyph takes is an upright glyph's (TEXT_GLYPH_UPRIGHT + a code point). */
#define TEXT_GLYPH_IS_UPRIGHT(code_point) \
	((code_point) >= TEXT_GLYPH_UPRIGHT && (code_point) < TEXT_GLYPH_UPRIGHT + TEXT_UPRIGHT_LIMIT)

/* Tells whether a code point text_glyph takes is an emoji face's glyph by its number, standing or not. */
#define TEXT_GLYPH_IS_EMOJI(code_point) \
	((code_point) >= TEXT_GLYPH_EMOJI && (code_point) < TEXT_GLYPH_EMOJI_UPRIGHT + TEXT_NUMBERED_LIMIT)

/* Tells whether a code point text_glyph takes is a character asked for in its text form. */
#define TEXT_GLYPH_IS_PLAIN(code_point) \
	((code_point) >= TEXT_GLYPH_PLAIN && (code_point) < TEXT_GLYPH_PLAIN + TEXT_UPRIGHT_LIMIT)

/* Tells whether a code point text_glyph takes stands unturned in a vertical line, a character's glyph or a picture. */
#define TEXT_GLYPH_STANDS(code_point) \
	(TEXT_GLYPH_IS_UPRIGHT(code_point) || \
	 ((code_point) >= TEXT_GLYPH_EMOJI_UPRIGHT && (code_point) < TEXT_GLYPH_EMOJI_UPRIGHT + TEXT_NUMBERED_LIMIT))

_Static_assert(TEXT_GLYPH_NUMBERED + TEXT_NUMBERED_LIMIT <= TEXT_GLYPH_EMOJI, "the glyphs by number end below the emoji glyphs");
_Static_assert(TEXT_GLYPH_EMOJI + TEXT_NUMBERED_LIMIT <= TEXT_GLYPH_EMOJI_UPRIGHT, "the emoji glyphs end below the upright emoji glyphs");
_Static_assert(TEXT_GLYPH_EMOJI_UPRIGHT + TEXT_NUMBERED_LIMIT <= TEXT_GLYPH_UPRIGHT, "the upright emoji glyphs end below the upright glyphs");
_Static_assert(TEXT_GLYPH_UPRIGHT + TEXT_UPRIGHT_LIMIT <= TEXT_GLYPH_PLAIN, "the upright glyphs end below the glyphs in text form");
_Static_assert(TEXT_GLYPH_PLAIN + TEXT_UPRIGHT_LIMIT <= TEXT_GLYPH_SMALL, "the glyphs in text form end below the small capitals");
_Static_assert(TEXT_GLYPH_SMALL + TEXT_UPRIGHT_LIMIT <= 0x200000U, "every glyph's code point fits the 21 bits of a glyph's key");

/* The most ligature subtables, and single substitution subtables, of a face that text_ligature reads. */
#define TEXT_LIGATURE_TABLES	16U

/* The most single substitution subtables of a face's vertical forms, and of its proportional ones. */
#define TEXT_VERTICAL_TABLES	8U

/* Whether text_glyph_at places glyphs on quarters of a pixel when BROWSER_TEXT_PHASE does not say (0: on whole pixels). */
#define TEXT_PHASE_DEFAULT	1

struct truetype_glyph_outline;
struct text_glyph_entry;

/*
 * The paths of the fonts to open (NULL leaves a face out; the sans face is
 * required).
 */
struct text_font_paths {
	const char *sans;
	const char *mono;
	const char *fallback;
};

/*
 * The paths of the sans face's companions: the font of its bold glyphs
 * and the monospaced fallback of the signs the sans and monospace faces
 * lack (NULL or empty for none).
 */
struct text_font_companions {
	const char *bold;
	const char *fallback_mono;
};

/*
 * The bytes of a font file, which never change once read, and how many
 * hold them: the face of each text system opened on them (the page's and
 * a drawing thread's), and each committed frame that draws with them.
 * The last to let go frees them; refs is changed atomically.
 */
struct text_bytes {
	unsigned refs;
	struct wb_buffer data;
	/* The bytes of the file counted as the process's font memory (given back when the last hold lets go). */
	size_t counted;
	/* Whether data is the file's read-only mapping (wb_os_file_map) rather than heap, which the release tells apart. */
	int mapped;
	/* The file's kerning (kern.c) once kern_read is set: NULL when it has none. */
	struct text_kern *kern;
	int kern_read;
};

/* The most variation axes a style or a rule gives values to, and a face is set to besides its weight. */
#define TEXT_AXES		8

/* The value given to one variation axis, by its tag (the four letters in one number, the first letter highest). */
struct text_axis {
	uint32_t tag;
	float value;
};

/* Values of variation axes, by tag from the least, each tag once; the places past count are zero. */
struct text_axes {
	int count;
	struct text_axis axis[TEXT_AXES];
};

/*
 * What a style asks of the variation axes besides its weight: its width in
 * percent (font-stretch, 100 for normal), its optical size in pixels
 * (font-optical-sizing: auto; 0: none asked) and the values its
 * font-variation-settings give.
 */
struct text_variation {
	float stretch;
	float optical;
	struct text_axes settings;
};

/*
 * The measures an @font-face rule overrides in its face: the ascent, the
 * descent and the line gap as a share of the font size (below zero: the
 * face's own), and the share its glyphs are scaled by (size-adjust, 1.0 for
 * none); and the instance a variable font's face is set to.
 */
struct text_adjust {
	float ascent;
	float descent;
	float line_gap;
	float size;
	/* The value of the file's wght axis (0: none, the file's own shapes). */
	float weight;
	/* The values of its other axes (only ones its file has, away from their defaults). */
	struct text_axes axes;
};

/* How many metrics a face's ratios are kept for (those of text_font_adjust). */
#define TEXT_FONT_ADJUSTS	5

/* The colour layers of a face (COLR version 0 and CPAL): offsets in its file, all checked against the tables' lengths. */
struct text_layers {
	/* The base glyph records (6 bytes each, sorted by glyph). */
	size_t bases;
	/* The layer records (4 bytes each). */
	size_t records;
	/* The colour index of each palette's first entry (2 bytes each). */
	size_t palettes;
	/* The colour records (4 bytes each: blue, green, red, alpha). */
	size_t colors;
	/* The type flags of each palette (4 bytes each: bit 0 for a light background, bit 1 for a dark one); 0: none. */
	size_t types;
	/* How many base glyphs there are (0: the face has no layers). */
	unsigned base_count;
	unsigned record_count;
	unsigned entry_count;
	unsigned palette_count;
	unsigned color_count;
	/* Whether a layer takes the text's colour. */
	int inks;
};

/*
 * One font file and its face.
 */
struct text_face {
	struct text_bytes *bytes;
	struct truetype_face *face;
	int open;
	/* The measures its rule overrides (none for a default face); set before the face is open. */
	struct text_adjust adjust;
	/* Whether a web face's file has variation axes, so that other instances of it may open; set before the face is open. */
	int varies;
	/*
	 * A web face's slot: whether a script's face opened it and whether it was opened for another weight of an open
	 * member's file (both counted against their limits), and, once no open member draws with it, the serial it was
	 * retired at (0: in use), after which text_close_retired closes it.
	 */
	int script;
	int extra;
	uint64_t retired;
	/* Whether the rule that draws with it declares it italic or oblique, so that its glyphs lean already. */
	int italic;
	/*
	 * The face's ligatures (text_ligature), read from bytes when first
	 * asked: the bytes they were read from (NULL: not read yet), and the
	 * offsets in them of the ligature subtables, then of the single
	 * substitution subtables that change a ligature's glyph, of the
	 * features it applies, in the order they apply, with the number of the
	 * lookup each belongs to (a single substitution changes the glyph of
	 * a ligature of an earlier lookup only), and how many glyphs
	 * the face has (a ligature's glyph must be one of them).
	 */
	const struct text_bytes *ligature_bytes;
	unsigned ligature_glyphs;
	/* The least and most glyph a ligature of the tables starts with. */
	unsigned ligature_first_least;
	unsigned ligature_first_most;
	uint32_t ligature_tables[TEXT_LIGATURE_TABLES];
	uint16_t ligature_table_lookups[TEXT_LIGATURE_TABLES];
	/* Whether each ligature subtable's lookup is only of an optional feature ('liga'). */
	uint8_t ligature_table_optional[TEXT_LIGATURE_TABLES];
	unsigned ligature_count;
	uint32_t ligature_singles[TEXT_LIGATURE_TABLES];
	uint16_t ligature_single_lookups[TEXT_LIGATURE_TABLES];
	uint8_t ligature_single_optional[TEXT_LIGATURE_TABLES];
	unsigned ligature_single_count;
	/*
	 * The single substitution subtables of its 'vert' (else 'vrt2')
	 * features, in the order they apply, and the lookup each belongs to
	 * (only the first subtable of a lookup that covers the glyph applies;
	 * read with the ligatures).
	 */
	uint32_t vertical_singles[TEXT_VERTICAL_TABLES];
	uint16_t vertical_single_lookups[TEXT_VERTICAL_TABLES];
	unsigned vertical_single_count;
	/* The single substitution subtables of its 'pwid' features, the same way. */
	uint32_t proportional_singles[TEXT_VERTICAL_TABLES];
	uint16_t proportional_single_lookups[TEXT_VERTICAL_TABLES];
	unsigned proportional_single_count;
	/* Those of its 'rvrn' features, the alternates its instance requires of every glyph, the same way. */
	uint32_t required_singles[TEXT_VERTICAL_TABLES];
	uint16_t required_single_lookups[TEXT_VERTICAL_TABLES];
	unsigned required_single_count;
	/* The font file its upright glyphs' top was found for (NULL before), and the face's typographic ascent and height in font units. */
	const struct text_bytes *upright_bytes;
	int upright_ascent;
	int upright_height;
	/* The font file its ratios of the metrics to the em were measured from (NULL before), and those ratios (text_face_aspect). */
	const struct text_bytes *aspect_bytes;
	float aspects[TEXT_FONT_ADJUSTS];
	/* The colour layers of a web face; set before the face is open, which other threads read. */
	struct text_layers layers;
};

/* A range of code points, first to last inclusive. */
struct text_range {
	uint32_t first;
	uint32_t last;
};

/* Where a declared web face is. */
enum text_declared_state {
	/* Known, not needed yet. */
	TEXT_DECLARED_UNLOADED,
	/* A character in its range needs it; the page fetches it. */
	TEXT_DECLARED_WANTED,
	/* The page took it and fetches it. */
	TEXT_DECLARED_LOADING,
	/* Open in its slot of faces. */
	TEXT_DECLARED_LOADED,
	TEXT_DECLARED_FAILED
};

/*
 * A declared web face (one @font-face rule): the family's key (an opaque
 * pointer the caller matches by identity, the page's atom of the name), the
 * composite it belongs to and the member declared before it in the same
 * composite (-1 for none), the code points it covers (sorted and joined,
 * owned; none for every code point), where it is, its slot of faces
 * once it is open (-1 until then), whether its text is hidden while it
 * loads, whether a display list drew some of that text as nothing
 * since it last stopped hiding, and the measures its rule overrides.
 */
struct text_family {
	int composite;
	int previous;
	struct text_range *ranges;
	size_t range_count;
	int state;
	int face;
	/* Whether the text it would draw is hidden while it loads (the block period of its font-display). */
	int hidden;
	/* Whether a display list drew a fragment as nothing because of it while hidden (text_glyph_hidden said so). */
	int drawn_hidden;
	/* The measures the rule overrides, which the face takes when it opens. */
	struct text_adjust adjust;
	/* The values the rule's font-variation-settings give the axes of a variable font. */
	struct text_axes settings;
	/* Whether a script made it (text_script_face), and whether a text was looked up in it once it was open (text_face_used). */
	int script;
	int used;
	/* Whether its rule gives no weight (font-weight: auto): a variable font takes the weight asked for. */
	int weight_auto;
	/* Whether the face is currently listed in its composite's member chain. */
	int listed;
};

/*
 * The declared faces that share a family, weights and widths (ranges) and
 * style: the composite face a style selects.  Its members are listed from
 * the last declared back (the rule defined last is looked at first), and
 * live counts the members that have not failed.
 */
struct text_composite {
	/* The number of the document whose rule declared it. */
	uint32_t scope;
	const void *family;
	int weight_min;
	int weight_max;
	/* The widths in percent (font-stretch; both 0 when the rules give none). */
	float stretch_min;
	float stretch_max;
	/* Whether a member's rule gives no weight (text_family.weight_auto). */
	int any_auto;
	int italic;
	int last;
	int live;
};

/*
 * The composites a font draws from, in the order of its font-family list
 * (the first that has a character draws it; TEXT_CHAIN_DEFAULT where the
 * list names a generic family before a later family), and which of them
 * are drawn bold (bit n for the nth: a bold weight asked of a composite
 * lighter than bold; a variable font set to a bold weight is not drawn bold
 * again), and the weight each one's faces are looked up at (a step of ten or
 * a bound of the composite's range; 0 in a generic family's place and past
 * the count).
 */
struct text_chain {
	int count;
	unsigned bold;
	int composites[TEXT_CHAIN_MAX];
	int weights[TEXT_CHAIN_MAX];
	/* The palette number (text/palette.h) of each family's colour glyphs (0 in a generic family's place and past the count). */
	int palettes[TEXT_CHAIN_MAX];
	/* The number of its variation in the system's table (0: none asked). */
	int variation;
};

/*
 * How well a face's descriptors fit what a style asks, as CSS font matching
 * orders them: the width's distance first, then whether the style differs,
 * then the weight's distance; less is better in each.
 */
struct text_fit {
	double width;
	int style;
	int weight;
};

/*
 * A font as a style selects it: a face (the one that gives its vertical
 * measures), the chain of composites whose members draw the characters
 * (the number of the chain in the text system plus one; 0 for none), its
 * size (in pixels, fractional: the layout measures with it), the whole
 * pixel size its glyphs are drawn at, whether a bold weight is asked for
 * (the glyphs of its default face and of a composite lighter than bold are
 * drawn bold), and whether the characters its
 * faces lack come from the Japanese fallback before the general one (the
 * text's language is Japanese: its kanji take the Japanese forms), the
 * width of the outline its glyphs are drawn as in place of their ink (in
 * 1/256 pixels; 0: the ink), the default face the style chose (the
 * sans or the monospaced face, text_select_font), which draws what no
 * member of the composite draws (yet) when the face is a member's, and
 * letter (the extra spacing after each grapheme cluster of a form control's
 * text, in 1/64 pixels; 0 for page text, ignored by shaping and the glyph
 * cache), and whether its glyphs lean (an italic or oblique style), which
 * those of a face declared as italic do not do again, and which of its pairs of
 * glyphs are not kerned (no_kern): none of them (TEXT_KERN_ALL), all, or those
 * whose second character stands upright in a vertical line, whose kerning
 * across the line says nothing of the room along it.  And which alternates of
 * its glyphs it asks for (alternates, TEXT_ALTERNATE_* bits), such as
 * full-width glyphs set in the room their ink needs, and which lines it sets
 * (line, TEXT_LINE_*): a horizontal one, where its glyphs lie, or a vertical
 * one, where the characters that stand upright take the alternates along the
 * line instead, and whether a run of its full-width punctuation closes up
 * (trims, text-spacing-trim).  With a size adjustment (font_adjust_metric, text_font_adjust),
 * each face draws at the size that makes its metric font_adjust times the
 * font's size, in place of its size-adjust.
 */
#define TEXT_KERN_ALL		0
#define TEXT_KERN_NONE		1
#define TEXT_KERN_TURNED	2

/* The alternates of glyphs a font asks for, by the OpenType feature that names them. */
#define TEXT_ALTERNATE_PALT	1U
#define TEXT_ALTERNATE_HALT	2U
#define TEXT_ALTERNATE_VPAL	4U
#define TEXT_ALTERNATE_VHAL	8U
#define TEXT_ALTERNATE_PWID	16U

/* The lines a font sets: horizontal ones (or all glyphs turned), vertical ones with mixed orientation, or all upright. */
#define TEXT_LINE_ACROSS	0
#define TEXT_LINE_MIXED		1
#define TEXT_LINE_UPRIGHT	2

/* The kinds of full-width marks a run of which closes up: an opening one, a closing one, a middle one, or a quotation mark. */
enum text_mark {
	TEXT_MARK_NONE,
	TEXT_MARK_OPEN,
	TEXT_MARK_CLOSE,
	TEXT_MARK_MIDDLE,
	TEXT_MARK_QUOTE_OPEN,
	TEXT_MARK_QUOTE_CLOSE
};

/* How the first character of a line stands (struct text_beside head). */
#define TEXT_HEAD_WHOLE		1U
#define TEXT_HEAD_HALF		2U

/*
 * What stands beside a walk's range in the text of other boxes, and how the
 * range stands in its line: the kind of mark (enum text_mark) before the first
 * character, used when the range starts the text, and after the last one,
 * used when it ends the text; head, when the first character heads its line,
 * keeps it whole (TEXT_HEAD_WHOLE) or makes it half wide (TEXT_HEAD_HALF)
 * whatever is before it; tail makes the last character half wide whatever
 * follows it, at the end of a line.
 */
struct text_beside {
	uint8_t before;
	uint8_t after;
	uint8_t head;
	uint8_t tail;
};

/* What of a face a size adjustment holds to a share of the font's size (font-size-adjust; the order of css_font_adjust). */
enum text_font_adjust {
	TEXT_FONT_ADJUST_NONE,
	TEXT_FONT_ADJUST_EX_HEIGHT,
	TEXT_FONT_ADJUST_CAP_HEIGHT,
	TEXT_FONT_ADJUST_CH_WIDTH,
	TEXT_FONT_ADJUST_IC_WIDTH,
	TEXT_FONT_ADJUST_IC_HEIGHT
};

struct text_font {
	int face;
	int composite;
	float size;
	unsigned pixels;
	int bold;
	int japanese;
	unsigned stroke;
	int default_face;
	int letter;
	int slant;
	int no_kern;
	unsigned alternates;
	int line;
	int trims;
	/* Which characters are drawn as small capitals (TEXT_CAPS_*; 0: none). */
	unsigned caps;
	int font_adjust_metric;
	float font_adjust;
	/* The text's colour as the layers of a colour face take it (0xFF000000 | 0xRRGGBB; 0: not decided, drawn black). */
	uint32_t ink;
	/* The palette number (text/palette.h) of a font without a chain, whose colour glyphs take it. */
	int palette;
};

/*
 * The vertical measures of a font, in pixels.
 */
struct text_metrics {
	int ascent;
	int descent;
	int line_height;
};

/* The values of a MATH table's MathConstants, one MathValueRecord each, from MathLeading at 0 (the OpenType order). */
#define TEXT_MATH_VALUES	51

/*
 * What a face's MATH table says of laying out formulas: the shares of the
 * size of scripts and of scripts of scripts and the share of a root's height
 * its index is raised to (1 is 100 %), and the values of MathConstants in
 * pixels at the font's size.
 */
struct text_math {
	float script;
	float script_script;
	float raise;
	/* The least height of a large operator in display style (displayOperatorMinHeight), in pixels. */
	float large;
	float value[TEXT_MATH_VALUES];
};

/* The most parts an assembly of a stretched glyph is made of. */
#define TEXT_MATH_PARTS		16

/* One part of a stretched glyph: its code point for text_glyph, whether it repeats, and its height in pixels. */
struct text_math_part {
	uint32_t glyph;
	int extender;
	float length;
};

/*
 * A glyph as tall or wide as asked (text_math_stretch): its parts from the
 * bottom up, or across from left to right (one when a single glyph does), how
 * often each extender is repeated, how far neighbours lie over each other,
 * and the whole height or width in pixels.
 */
struct text_math_shape {
	int count;
	int repeat;
	float overlap;
	float size;
	struct text_math_part part[TEXT_MATH_PARTS];
};

/*
 * One glyph as the layout and the painting use it: the face that has it,
 * its index, its advance (in whole pixels, and in 1/64 pixels from the
 * font's design units at the font's fractional size) and, once drawn, its
 * bitmap (width by height, placed left and top from the pen and baseline):
 * one byte of coverage a pixel, or, for a glyph of a colour font (colored),
 * one premultiplied 0xAARRGGBB word a pixel (rows of width words).  The box
 * (width, height, left and top) is known before the bitmap is drawn: width
 * is the bitmap's stride, a pixel wider than the ink (the outline, with the
 * margin of a bold glyph drawn without a bold face), and width and height
 * are zero for a glyph without ink.  A character a declared face covers and
 * draws once it is open is drawn from the next face until then, and the
 * glyph names that face (the number of the declared face plus one; 0 for
 * none).  bold tells whether the glyph is drawn bold (from its face's bold
 * companion, or emboldened), and slant whether it is drawn leaning.
 * place_units is how far along the line past the pen it is drawn, and
 * alternate_units what the font's alternates added to its advance (which a
 * glyph standing upright adds to its em), in 1/64 pixels; text_shaped_glyph
 * sets both (text_glyph: 0).
 */
struct text_glyph {
	int face;
	int waiting;
	int bold;
	int slant;
	unsigned index;
	int advance;
	int32_t advance_units;
	int32_t place_units;
	int32_t alternate_units;
	int width;
	int height;
	int left;
	int top;
	const uint8_t *bitmap;
	/* Whether bitmap holds colour words rather than coverage bytes (nothing is drawn without a bitmap either way). */
	int colored;
	/* The palette number (text/palette.h) its face's colour layers are drawn with (0: a face without layers). */
	int palette;
};

/* The glyphs a thread keeps of the shared text system it looks up in (text_glyph_l1), a power of two. */
#define TEXT_GLYPH_L1_SLOTS	512U

/*
 * What a cached glyph looks like past its key: the outline's width, a bit
 * when it leans and its size adjustment (font_look), and the text's colour it
 * is drawn with.
 */
struct text_look {
	uint64_t outline;
	uint32_t ink;
	unsigned palette;
};

/*
 * One place of a thread's glyph cache: the key and look of the
 * glyph it holds, and the glyph as the text system gave it (its bitmap, when
 * it had been drawn; the bitmap's memory is the text system's).
 */
struct text_glyph_l1_slot {
	uint64_t key;
	struct text_look look;
	int used;
	struct text_glyph glyph;
};

/*
 * The small cache a thread (a lane of the layout) keeps of the glyphs it
 * looked up in a shared text system, so that a lookup it has made before
 * takes no lock.  It belongs to one text system and one generation of its
 * glyphs: it is emptied when either is another, and by the owner when a
 * build starts.  A thread uses it once text_glyph_l1_enter made it the
 * thread's.
 */
struct text_glyph_l1 {
	const struct text_system *system;
	uint64_t generation;
	struct text_glyph_l1_slot slots[TEXT_GLYPH_L1_SLOTS];
};

/* The characters of the Basic Multilingual Plane text_want_faces asked for the faces of in a chain from a default face. */
struct text_want_seen {
	int composite;
	int default_face;
	uint32_t bits[0x10000 / 32];
};

/* For how many chains and default faces a text system remembers the characters it asked for. */
#define TEXT_WANT_SEEN	16

/*
 * The fonts of a page and the cache of the glyphs drawn from them.
 */
struct text_system {
	struct text_face faces[TEXT_FACES];
	/* The declared faces (family_count of them, in the order they were declared) and the composites they make up. */
	struct text_family *families;
	int family_count;
	int family_capacity;
	struct text_composite *composites;
	int composite_count;
	int composite_capacity;
	/* The chains of composites the fonts selected so far draw from (text_select_families); kept until the system closes. */
	struct text_chain *chains;
	int chain_count;
	int chain_capacity;
	/* The variations those chains ask of their faces (a chain's variation is the number plus one); kept the same way. */
	struct text_variation *variations;
	int variation_count;
	int variation_capacity;
	/* Whether a web face with an optical size axis was ever opened: until then a style's optical size changes nothing. */
	int optical_sizes;
	/*
	 * One past the highest web face slot in use (a slot closed below it is opened again first), how many open web
	 * faces script faces opened, and how many declared faces are wanted and not yet taken.
	 */
	int web_count;
	int script_web_count;
	int wanted;
	struct text_glyph_entry **cache;
	size_t cache_capacity;
	size_t cache_count;
	/* The bytes the cached glyphs hold (their records and bitmaps), which text_system_trim weighs. */
	size_t cache_bytes;
	/*
	 * A number no other text system had, taken when the system opens and
	 * each time its cached glyphs are forgotten: a renderer that keeps
	 * places of glyph bitmaps keeps them only while the number is the same.
	 */
	uint64_t generation;
	/* A number no other text system had, taken anew each time what text_select_families picks may change (a face declared, opened, reordered, reset or given up). */
	uint64_t select_serial;
	/* A number taken anew when a face is declared, given auto-weight, reordered, reset or failed (not when one opens, whose range's boxes are rebuilt and re-prepared). */
	uint64_t prepare_serial;
	/* The fallback font's path while it is not opened yet (NULL: none, or opened or tried). */
	char *fallback_path;
	/* Whether the Japanese fallback (text_default_path) is still to be tried when a character first needs it. */
	int fallback_ja_wanted;
	/* The scripts whose font (text_default_path) is still to be tried when a character first needs it (bit enum truetype_script - 1). */
	uint64_t scripts_wanted;
	/* Whether the colour emoji font (text_default_path) is still to be tried when a character first needs it. */
	int emoji_wanted;
	/* Whether a font text_select_font selects takes the Japanese fallback first (the user's language is Japanese). */
	int japanese;
	/* Tells whether two family keys that differ name one family (NULL: only the same key does); the owner sets it once the system is open. */
	int (*family_same)(const void *left, const void *right);
	/* Tells whether the system itself draws a family's text, with the default face, when no declared face has the name (NULL: no family's); the owner sets it once the system is open. */
	int (*family_drawn)(const void *family);
	/* Told when a declared face is first wanted, with owner (NULL: nobody); it may open the face at once (text_open_wanted). */
	void (*face_wanted)(void *owner, int entry);
	void *owner;
	/* How many declared faces nothing has asked for yet (TEXT_DECLARED_UNLOADED). */
	int unloaded;
	/* How many composites take more than one weight (a range or an auto member): a variable font of theirs opens a face a weight. */
	int varying;
	/* How many web faces were opened for a weight of an open member's file (at most TEXT_WEIGHT_FACES). */
	int weight_count;
	/* The characters text_want_faces asked for, for want_seen_count chains and default faces, under the select_serial want_seen_serial. */
	struct text_want_seen *want_seen[TEXT_WANT_SEEN];
	int want_seen_count;
	uint64_t want_seen_serial;
	/* Whether text_glyph_at places glyphs on quarters of a pixel (BROWSER_TEXT_PHASE when the system opens; 0: whole pixels). */
	int phases;
	/* Whether several threads use the system at once (text_system_share), and the lock they take then (made by the first sharing). */
	int shared;
	int lock_ready;
	struct wb_mutex lock;
};

/* Colour layers (layers.c). */
/* Reads a font file's layer tables; a file without them, or with broken ones, has no layers. */
void text_layers_read(const struct wb_buffer *data, struct text_layers *layers);
/* Finds the layers of a glyph: how many (0: it is not made of layers) and the number of the first. */
unsigned text_layers_of(const struct wb_buffer *data, const struct text_layers *layers, unsigned glyph, unsigned *first);
/* The face's own palette index a chosen palette names (0 when it names none). */
unsigned text_layers_palette(const struct wb_buffer *data, const struct text_layers *layers, const struct text_palette *palette);
/*
 * Reads one layer: its glyph and its colour as a straight 0xAARRGGBB, of the face's palette at index with the chosen
 * palette's colours changed (ink when the layer takes the text's colour or the palette has no such entry).
 */
uint32_t text_layer_color(const struct wb_buffer *data, const struct text_layers *layers, unsigned record, uint32_t ink, unsigned index, const struct text_palette *palette, unsigned *glyph);

/* Fonts (font.c). */
/* Finds a table of a font file by its tag, at least min_length bytes long, and reports its length within the file; NULL when there is none. */
const unsigned char *text_font_table(const struct wb_buffer *data, const char *tag, size_t min_length, size_t *table_length);
/* Tells whether a layer of a face takes the text's colour. */
int text_face_inks(const struct text_system *system, int face);
int text_system_open(struct text_system *system, const struct text_font_paths *paths);
int text_system_open_with(struct text_system *system, const struct text_font_paths *paths, const struct text_font_companions *companions);
const char *text_default_path(int face);
int text_local_font(const uint16_t *name, size_t length, const char **path);
int text_local_bytes(const char *path, struct text_bytes **bytes);
void text_system_close(struct text_system *system);
void text_small_font(const struct text_font *font, struct text_font *small);
uint32_t text_glyph_small(const struct text_font *font, uint32_t character);
uint32_t text_glyph_unsmall(uint32_t code_point);
int32_t text_kern_pair(struct text_system *system, const struct text_font *font, uint32_t code_point, const struct text_glyph *glyph, uint32_t next, struct text_glyph *other);
void text_select_font(const struct text_system *system, int monospace, float size, int weight, struct text_font *font);
int text_declare_face(struct text_system *system, uint32_t scope, const void *family, int weight_min, int weight_max, float stretch_min, float stretch_max, int italic, const struct text_range *ranges, size_t range_count, int *entry);
int text_face_settings(struct text_system *system, int entry, const struct text_axes *settings);
int text_restyle_face(struct text_system *system, int entry, float stretch_min, float stretch_max, const struct text_axes *settings);
int text_adjust_face(struct text_system *system, int entry, const struct text_adjust *adjust);
void text_script_face(struct text_system *system, int entry);
void text_auto_weight(struct text_system *system, int entry);
int text_face_used(const struct text_system *system, int entry);
void text_faces_declared(struct text_system *system);
/* Tells whether a code point is default ignorable (drawn as nothing, with no width). */
int text_ignorable(uint32_t code_point);
int text_order_faces(struct text_system *system, const int *entries, size_t count);
int text_load_face_bytes(struct text_system *system, int entry, struct text_bytes *bytes);
int text_open_wanted(struct text_system *system, int entry, struct text_bytes *bytes);
int text_bytes_make(struct wb_buffer *data, struct text_bytes **bytes);
void text_fail_face(struct text_system *system, int entry);
void text_reset_face(struct text_system *system, int entry);
void text_retire_face(struct text_system *system, int entry);
uint64_t text_retired_serial(const struct text_system *system);
void text_close_retired(struct text_system *system, uint64_t safe);
size_t text_face_file_size(const struct text_system *system, int entry);
int text_take_wanted(struct text_system *system, int entry);
int text_hide_face(struct text_system *system, int entry, int hidden);
int text_glyph_hidden(struct text_system *system, const struct text_glyph *glyph);
int text_weight_distance(int weight_min, int weight_max, int weight);
/* Measures how a face of these widths, style and weights fits what a style asks (font.c). */
void text_fit_of(float stretch_min, float stretch_max, int italic, int weight_min, int weight_max, float stretch, int italic_asked, int weight, struct text_fit *fit);
int text_fit_better(const struct text_fit *fit, const struct text_fit *best);
int text_select_families(struct text_system *system, uint32_t scope, const void *const *families, size_t family_count, const uint16_t *palettes, int weight, int italic, const struct text_variation *variation, struct text_font *font, uint64_t *serial);
/* Whether a web face with an optical size axis is open or was (font.c). */
int text_optical_sizes(const struct text_system *system);
/* Gives an axis a value in a list kept by tag, the latest value of a tag counting; a tag past the list's room is left out (font.c). */
void text_axes_put(struct text_axes *axes, uint32_t tag, float value);
struct text_bytes *text_face_bytes(const struct text_system *system, int face);
void text_bytes_release(struct text_bytes *bytes);
void text_face_adjust(const struct text_system *system, int face, struct text_adjust *adjust);
float text_face_size(const struct text_system *system, int face, const struct text_font *font);
/* Reports a face's ratio of a metric (text_font_adjust) to its em (always above 0). */
float text_face_aspect(const struct text_system *system, int face, int metric);
int text_system_use_face(struct text_system *system, int face, struct text_bytes *bytes, const struct text_adjust *adjust, int *changed);

/* The most bytes a text system's cached glyphs hold before text_system_trim forgets them all. */
#define TEXT_GLYPH_CACHE_BYTES	((size_t)4 * 1024 * 1024)

int text_system_trim(struct text_system *system, size_t limit);

/* Sharing a text system between threads, and the glyph caches they keep of it (font.c). */
int text_system_share(struct text_system *system, int on);
int text_ligature_lock_make(void);
void text_glyph_l1_clear(struct text_glyph_l1 *l1);
struct text_glyph_l1 *text_glyph_l1_enter(struct text_glyph_l1 *l1);

/* What the layout asks of a text system while other threads may change it: how many faces are declared, the number text_select_families' picks hold under, whether a face is open. */
int text_family_count(const struct text_system *system);
uint64_t text_select_serial(const struct text_system *system);
/* Reports the serial under which reused boxes need no font re-preparation (advances on face declare, auto-weight, reorder, reset, or fail). */
uint64_t text_prepare_serial(const struct text_system *system);
int text_face_open(const struct text_system *system, int face);

/* Asks for the declared faces that a text's characters need, as measuring it would (font.c). */
void text_want_faces(struct text_system *system, const struct text_font *font, const uint16_t *text, size_t length);

/* Web font files (woff.c). */
int text_font_file(const unsigned char *bytes, size_t length, struct wb_buffer *sfnt);
int text_font_packed(const unsigned char *bytes, size_t length);
int text_font_metrics(struct text_system *system, const struct text_font *font, struct text_metrics *metrics);
int text_glyph(struct text_system *system, const struct text_font *font, uint32_t code_point, int with_bitmap, struct text_glyph *glyph);
/*
 * Finds the glyph as text_glyph does for a pen at a place of its line (pen, in 1/64 pixels from the target's left edge):
 * *pixel is the whole pixel its box is placed from (the box starts at *pixel + glyph->left).  With the phases on
 * (text_system.phases) the glyph is drawn moved right by the quarters of a pixel the pen is past that pixel; a colour
 * glyph, and every glyph with them off, is placed on the nearest whole pixel.  Returns 0, or what text_glyph returns.
 */
int text_glyph_at(struct text_system *system, const struct text_font *font, uint32_t code_point, int64_t pen, int with_bitmap, struct text_glyph *glyph, int *pixel);
unsigned text_glyph_cached(struct text_system *system, const struct text_font *font, uint32_t code_point);
int text_glyph_advance(struct text_system *system, const struct text_font *font, uint32_t code_point, int *advance);
int text_glyph_outline(struct text_system *system, const struct text_font *font, uint32_t code_point, struct truetype_glyph_outline *outline, unsigned *units_per_em, int *face);
int text_font_char_widths(struct text_system *system, const struct text_font *font, float *average, int *maximum);
unsigned text_vertical_index(struct text_system *system, int face, unsigned index);
unsigned text_required_index(struct text_system *system, int face, unsigned index);
unsigned text_proportional_index(struct text_system *system, int face, unsigned index);
int32_t text_upright_top(struct text_system *system, const struct text_font *font, int face);
int text_ligature(struct text_system *system, const struct text_font *font, const uint16_t *text, size_t length, size_t offset, int required_only, uint32_t *glyph, size_t *units);
int text_emoji_ligature(struct text_system *system, const uint16_t *text, size_t length, size_t offset, uint32_t *glyph, size_t *units);
unsigned text_emoji_index(struct text_system *system, uint32_t code_point);
int text_emoji_draws(struct text_system *system, const struct text_font *font, uint32_t code_point, int selected);
int text_font_underline(struct text_system *system, const struct text_font *font, float *thickness);
/* Makes the system's mathematical font the default face of a font, when it opens (font-family: math). */
void text_select_math(struct text_system *system, struct text_font *font);
/* What the face's MATH table says; ENOENT when the face has none (font.c). */
int text_font_math(struct text_system *system, const struct text_font *font, struct text_math *math);
/* The mirror image of a character shown by text read from the right, or the character itself (font.c). */
uint32_t text_mirrored(uint32_t code_point);
int text_math_stretch(struct text_system *system, const struct text_font *font, uint32_t code_point, int across, float target,
    struct text_math_shape *shape);
int text_font_x_height(struct text_system *system, const struct text_font *font, float *x_height);
int text_font_baselines(struct text_system *system, const struct text_font *font, float *hanging, float *ideographic, int *has_hanging, int *has_ideographic);
/* The height of the capitals in pixels, from the OS/2 table; ENOENT when the face does not tell it (font.c). */
int text_font_cap_height(struct text_system *system, const struct text_font *font, float *cap_height);
/* How tall a letter of the font's own face stands above the baseline, in pixels; ENOENT when the face lacks it (font.c). */
int text_letter_height(struct text_system *system, const struct text_font *font, uint32_t letter, float *height);

/* Vertical orientation (orientation.c, orientation-table.c). */
#define TEXT_ORIENTATION_R	0
#define TEXT_ORIENTATION_U	1
#define TEXT_ORIENTATION_TU	2
#define TEXT_ORIENTATION_TR	3

/* The Vertical_Orientation (UAX #50) of the code points first to last (inclusive); the ranges are in order and do not overlap. */
struct text_orientation_range {
	uint32_t first;
	uint32_t last;
	int value;
};

extern const struct text_orientation_range text_orientation_ranges[];
extern const size_t text_orientation_range_count;

int text_orientation(uint32_t code_point);

/* Language and CSS line-break flags passed to text_break_* functions. */
enum text_break_flags {
	TEXT_BREAK_CHINESE = 1 << 0,
	TEXT_BREAK_JAPANESE = 1 << 1,
	TEXT_BREAK_LOOSE = 1 << 2,
	TEXT_BREAK_NORMAL = 1 << 3,
	TEXT_BREAK_STRICT = 1 << 4,
	TEXT_BREAK_ANYWHERE = 1 << 5,
	/* hyphens: none, which keeps a word whole at its soft hyphens. */
	TEXT_BREAK_NO_SOFT_HYPHEN = 1 << 6
};

/*
 * Line breaking (linebreak.c).
 *
 * text_break_previous returns an opaque state value that may carry internal
 * context flags or sentinel markers rather than a raw Unicode code point;
 * pass it only to text_break_* and text_justifies_beside.  text_break_next
 * likewise, for the second code point of text_break_between.
 */
int text_is_space(uint32_t code_point);
int text_break_between(uint32_t before, uint32_t after, int flags);
uint32_t text_break_previous(uint32_t before, uint32_t code_point);
uint32_t text_break_next(uint32_t code_point, const uint16_t *units, size_t count);
int text_break_keep_all(uint32_t before, uint32_t after, int flags);
int text_break_letters(uint32_t before, uint32_t after, int flags);
int text_justifies_beside(uint32_t code_point);

/*
 * A walk over a text's grapheme clusters (Unicode's extended grapheme
 * clusters): zeroed, it is before the first code point.
 */
struct text_cluster {
	unsigned property;
	unsigned flags;
};

/* Grapheme clusters (grapheme.c). */
int text_cluster_add(struct text_cluster *cluster, uint32_t code_point);
size_t text_cluster_end(const uint16_t *text, size_t length, size_t offset);
size_t text_cluster_start(const uint16_t *text, size_t length, size_t offset);

/* The forms of an Arabic letter (arabic-table.c): 0 where it has none. */
struct text_arabic_letter {
	uint16_t letter;
	uint16_t isolated;
	uint16_t final;
	uint16_t initial;
	uint16_t medial;
};

/* The ligature of lam and an alef. */
struct text_arabic_lam_alef {
	uint16_t alef;
	uint16_t isolated;
	uint16_t final;
};

/* The alefs lam makes a ligature with. */
#define TEXT_ARABIC_LAM_ALEFS	4

extern const struct text_arabic_letter text_arabic_letters[];
extern const size_t text_arabic_letter_count;
extern const struct text_arabic_lam_alef text_arabic_lam_alefs[TEXT_ARABIC_LAM_ALEFS];

/* The forms of Arabic letters (arabic.c). */
int text_arabic_form(const uint16_t *text, size_t length, size_t offset, size_t end, int ligate, uint32_t *form, size_t *units);

/*
 * One glyph of a walk over a text (text_shape_next): what text_glyph takes
 * for it (a character's code point, an Arabic letter's form or a ligature's glyph), the first
 * character it draws, where in the text it starts and how many units it
 * covers, and whether a grapheme cluster starts with it.  Where a vowel sign
 * is drawn before its consonant (truetype_indic_order), a glyph stands at the
 * place of one of the characters but draws another; a glyph that draws what
 * is left over covers no units.
 */
struct text_shaped {
	uint32_t code_point;
	uint32_t character;
	size_t offset;
	size_t units;
	int starts;
	/* Whether the next glyph is drawn for the same characters (it covers no units of its own). */
	int tail;
};

/*
 * A bit of text_shape_begin's joins: each character is drawn by its own glyph
 * and no emoji sequence is formed, for a caller that draws outlines (an
 * emoji's picture has none).
 */
#define TEXT_SHAPE_NO_EMOJI	0x100U

/*
 * A bit of text_shape_begin's joins: no ligature of the font's face is formed
 * and only an emoji sequence is one glyph for several characters, for a caller
 * that keeps the letters apart (a letterSpacing).
 */
#define TEXT_SHAPE_NO_LIGATURES	0x200U

/*
 * A bit of text_shape_begin's joins: the face's optional ligatures ('liga') are
 * not formed; its required ones ('rlig', 'rclt') and the composition of emoji
 * still are (CSS text with a letter-spacing).
 */
#define TEXT_SHAPE_NO_OPTIONAL_LIGATURES	0x400U

/*
 * A walk over a range of a text, one glyph at a time (text_shape_begin): it
 * is the caller's, on its stack, and holds the text, font and text system by
 * their pointers.
 */
struct text_shape_walk {
	struct text_system *system;
	const struct text_font *font;
	const uint16_t *text;
	/* The units of the text, which an Arabic letter's joining looks through. */
	size_t length;
	/* Where the next glyph starts and where the range ends, in units of the text. */
	size_t position;
	size_t end;
	/* Where the range starts, and what stands beside it past the text's ends (text_shape_begin: nothing). */
	size_t start;
	struct text_beside beside;
	/* The walk over the range's grapheme clusters up to the next glyph. */
	struct text_cluster cluster;
	/*
	 * The emoji sequence the walk is in (the colour emoji face draws it):
	 * where it starts and ends in units of the text (the end 0 before the
	 * first one) and its kind (TEXT_EMOJI_*).
	 */
	size_t emoji_start;
	size_t emoji_end;
	int emoji_kind;
	/* Where the last joined sequence read ends, drawn as pictures or not (0 before the first one). */
	size_t emoji_scanned;
	/* Whether emoji sequences are not looked for (TEXT_SHAPE_NO_EMOJI). */
	int no_emoji;
	/* Whether no ligature is formed (TEXT_SHAPE_NO_LIGATURES). */
	int no_ligatures;
	/* Whether only the face's required ligatures are formed (TEXT_SHAPE_NO_OPTIONAL_LIGATURES). */
	int required_only;
	/* The glyphs of a reordered syllable still to give: their characters, how many, the next one, and how many characters they stand for. */
	uint32_t order[TRUETYPE_INDIC_GLYPHS];
	unsigned order_count;
	unsigned order_at;
	unsigned order_covered;
	/* The glyph of the character after the last one measured, found for its kerning (text_shaped_glyph): its code point (0: none is kept). */
	uint32_t next_code_point;
	struct text_glyph next;
};

/* Reading a font file's layout tables: a number inside the data, a glyph's place in a coverage, the language system whose features apply, and a face's own once (ligature.c). */
int text_table_u16(const struct wb_buffer *data, size_t at, unsigned *value);
int text_table_u32(const struct wb_buffer *data, size_t at, uint32_t *value);
int text_table_coverage(const struct wb_buffer *data, size_t coverage, unsigned glyph, unsigned *index);
size_t text_table_lang_sys(const struct wb_buffer *data, size_t scripts);
void text_tables_read(const struct text_system *system, struct text_face *face);

/* The kerning of a font file (kern.c). */
void text_kern_read(struct text_bytes *bytes);
int32_t text_kern_units(const struct text_bytes *bytes, unsigned first, unsigned second, float size);
void text_alternate_units(const struct text_bytes *bytes, unsigned glyph, unsigned alternates, float size, int32_t *place, int32_t *advance);

/* The glyphs of a text (shape.c). */
void text_shape_begin(struct text_shape_walk *walk, struct text_system *system, const struct text_font *font, const uint16_t *text, size_t length, size_t start, size_t end, unsigned joins);
int text_shape_next(struct text_shape_walk *walk, struct text_shaped *shaped);
int text_shaped_glyph(struct text_shape_walk *walk, const struct text_shaped *shaped, struct text_glyph *glyph);
int32_t text_kern_before(struct text_system *system, const struct text_font *font, const struct text_glyph *glyph, uint32_t next, struct text_glyph *other);
enum text_mark text_mark_of(struct text_system *system, const struct text_font *font, uint32_t character, int *face);
size_t text_shape_room(const uint16_t *text, size_t length);

#endif
