/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fonts of a page: opening them, picking one for a style, the web
 * fonts the page declares (each one's family, weights, style and
 * unicode-range, the faces that share the first three making a composite
 * face), the fetching of the ones a character needs, and the glyph cache
 * that keeps every glyph's advance and coverage bitmap once it has been
 * measured or drawn.
 *
 * The files of the default fonts are read once for the process, into a
 * table that keeps them for the life of the program; every text system
 * opens its own faces on the same bytes.  The fallback font is opened by
 * the first character the page's fonts lack, and the font of a script or of
 * signs by the first character that needs it.  A text system's glyph cache
 * is forgotten whole by text_system_trim once it grows past a limit.
 *
 * A code point that is an emoji's picture by default (Emoji_Presentation)
 * is drawn from the colour emoji font, after the page's own faces and before
 * the default face, when that font has it; a pictograph no other face has is
 * drawn from it too.  Its file is mapped rather than read, and is opened by
 * the first character that needs it.  Its glyphs are PNG pictures, whose
 * bitmaps hold premultiplied colour words.
 */

#include "text/text.h"
#include "text/emoji.h"
#include "text/grapheme.h"
#include "userland/desktop/picture/color-glyph.h"
#include "base/os-system.h"
#include "base/os-file.h"
#include "base/stats.h"
#include "base/thread.h"
#include "base/os.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <truetype/truetype.h>

/* The smallest and largest pixel size a font is drawn at. */
#define FONT_PIXELS_MIN		1U
#define FONT_PIXELS_MAX		1024U
/* The largest size a font is laid out at (above any CSS size a page zoom can reach); past FONT_PIXELS_MAX the rasterizer refuses. */
#define FONT_SIZE_MAX		100000.0f
/* The size a letter is measured at to find its height in the face. */
#define FONT_PROBE_PIXELS	400U

/* How far a leaning glyph's points move right for each unit over the baseline (the tangent of 14 degrees, CSS Fonts 4). */
#define FONT_SLANT		0.249328f

/* The bit of a glyph's look (font_look) that says it leans, above every outline's width. */
#define FONT_LOOK_SLANT		0x80000000U

/*
 * Where a glyph's look holds its size adjustment: the ratio in 1/4096 (24 bits, the most held; a ratio past it draws
 * at the largest size anyway) above the low 32 bits, and the metric above the ratio.
 */
#define FONT_LOOK_ADJUST_SHIFT	32
#define FONT_LOOK_METRIC_SHIFT	56
#define FONT_LOOK_ADJUST_MAX	0xffffffU

/*
 * Where a glyph's look holds, in its palette, how many quarters of a pixel the glyph is drawn moved right (0 to 3, bits
 * 28 and 29): a palette's number is below TEXT_PALETTES_MAX, and bit 31 marks the mathematical default face.
 */
#define FONT_LOOK_PHASE_SHIFT	28

/*
 * The size a font with a size adjustment past the rasterizer's is measured at, so that a face whose adjusted size is
 * several times the font's is not cut by the rasterizer's bound.
 */
#define FONT_PROBE_ADJUSTED_PIXELS	128U

/* The widest and tallest picture a glyph's colour layers are drawn into. */
#define FONT_LAYERS_MAX		4096

/* The weight from which a font is drawn bold. */
#define FONT_BOLD_WEIGHT	600

/* The weight a web face is opened at before a text asks for another, and the tag of a variable font's weight axis. */
#define FONT_NORMAL_WEIGHT	400
#define FONT_WEIGHT_AXIS	0x77676874U	/* 'wght' */

/* The tags of the axes font-stretch and font-optical-sizing set. */
#define FONT_WIDTH_AXIS		0x77647468U	/* 'wdth' */
#define FONT_OPTICAL_AXIS	0x6f70737aU	/* 'opsz' */

/* What is added to a width's distance on the side a style's width looks at only after the other. */
#define FONT_WIDTH_OTHER_SIDE	1.0e9

/* The step a weight asked of a variable font is rounded to, so that a weight that moves takes only so many faces. */
#define FONT_WEIGHT_STEP	10

/* The widest half of a glyph's outline drawn, in 1/256 pixels (a wider one is drawn this wide). */
#define FONT_STROKE_RADIUS_MAX	(32 << 8)

/* The size of the glyph cache's table when the first glyph arrives. */
#define FONT_CACHE_MIN		1024U

/*
 * The most font files the process keeps by path (the ones after are read by
 * each text system as before).  Every default font and companion a text
 * system opens has a place among them, so that no system reads such a file
 * again.
 */
#define FONT_FILES		48U
_Static_assert((unsigned)TEXT_PATHS <= FONT_FILES, "every default path has a place among the kept files");

/*
 * One cached glyph: its key (face, bold, size and code point) and the
 * look it is drawn with (font_look: the outline's width and whether it
 * leans), the outline's width alone (the font's stroke), what the layout
 * needs, the bitmap once it is drawn, whether a bold glyph is its
 * face's bold companion's (drawn without the emboldening), and how many
 * quarters of a pixel it is drawn moved right.
 */
struct text_glyph_entry {
	uint64_t key;
	struct text_look look;
	unsigned stroke;
	unsigned phase;
	struct text_glyph glyph;
	uint8_t *pixels;
	int drawn;
	int bold_face;
	/* The bytes of the bitmap counted as the process's font memory. */
	size_t pixel_bytes;
};

/*
 * The file names of the default sans, monospace and fallback fonts (by
 * TEXT_FACE_* below TEXT_FACE_SCRIPT), under the directory of the system's
 * bundled data.  The scripts' fonts are named by truetype_script_font and the
 * sans font's companions by font_default_name.  The table is constant for the
 * life of the program.
 */
static const char *const font_default_names[TEXT_FACE_SCRIPT] = {
	"keiland.ttf",
	"keiland-mono.ttf",
	"keiland-fallback.ttf",
	"keiland-fallback-ja.ttf",
	"keiland-emoji.ttf"
};

/*
 * The paths of the default fonts, made once on the first request and kept
 * for the life of the program (an empty path when it could not be made).
 */
static struct wb_once font_defaults_once = WB_ONCE_INIT;
static struct wb_buffer font_defaults[TEXT_PATHS];

/* What a face no @font-face rule overrides has: its own measures, its glyphs not scaled. */
static const struct text_adjust font_unadjusted = { -1.0f, -1.0f, -1.0f, 1.0f, 0.0f, { 0, { { 0, 0.0f } } } };

/*
 * A font file read once for the process: its path (a copy) and its bytes,
 * which the table holds for the life of the program.
 */
struct font_file {
	char *path;
	struct text_bytes *bytes;
};

/* The font files the process has read, by path; font_files_lock guards the table and its count. */
static struct wb_static_mutex font_files_lock = WB_STATIC_MUTEX_INIT;
static struct font_file font_files[FONT_FILES];
static size_t font_file_count;

/*
 * The widths of the space characters a face may lack (Unicode's Zs): a
 * fraction of the em, or of the face's own space for the narrow no-break
 * space.  One no face has is drawn as the face's space at this width.
 */
struct font_space {
	uint32_t code_point;
	uint8_t numerator;
	uint8_t denominator;
	uint8_t of_space;
};

static const struct font_space font_spaces[] = {
	{ 0x2000U, 1U, 2U, 0U },
	{ 0x2001U, 1U, 1U, 0U },
	{ 0x2002U, 1U, 2U, 0U },
	{ 0x2003U, 1U, 1U, 0U },
	{ 0x2004U, 1U, 3U, 0U },
	{ 0x2005U, 1U, 4U, 0U },
	{ 0x2006U, 1U, 6U, 0U },
	{ 0x2007U, 1U, 2U, 0U },
	{ 0x2008U, 1U, 4U, 0U },
	{ 0x2009U, 1U, 5U, 0U },
	{ 0x200aU, 1U, 16U, 0U },
	{ 0x202fU, 1U, 2U, 1U },
	{ 0x205fU, 4U, 18U, 0U },
	{ 0x3000U, 1U, 1U, 0U }
};

/*
 * The default ignorable code points (Unicode's Default_Ignorable_Code_Point:
 * the soft hyphen, the zero widths, the joiners, the marks of direction, the
 * variation selectors, the tags), from first to last.  They are drawn as
 * nothing and take no width, as in Chromium, whatever glyph a face has for
 * them.
 */
struct font_ignorable {
	uint32_t first;
	uint32_t last;
};

static const struct font_ignorable font_ignorables[] = {
	{ 0x00adU, 0x00adU },
	{ 0x034fU, 0x034fU },
	{ 0x061cU, 0x061cU },
	{ 0x115fU, 0x1160U },
	{ 0x17b4U, 0x17b5U },
	{ 0x180bU, 0x180fU },
	{ 0x200bU, 0x200fU },
	{ 0x202aU, 0x202eU },
	{ 0x2060U, 0x206fU },
	{ 0x3164U, 0x3164U },
	{ 0xfe00U, 0xfe0fU },
	{ 0xfeffU, 0xfeffU },
	{ 0xffa0U, 0xffa0U },
	{ 0xfff0U, 0xfff8U },
	{ 0x1bca0U, 0x1bca3U },
	{ 0x1d173U, 0x1d17aU },
	{ 0xe0000U, 0xe0fffU }
};

/* The last number a text system took as its generation; changed atomically, so that no two systems share one. */
static uint64_t font_generations;

/* The glyph cache of the thread, when it uses a shared text system (text_glyph_l1_enter): each thread has its own. */
static PORTABLE_THREAD_LOCAL struct text_glyph_l1 *font_l1_current;

/* Guards the finding of a face's upright glyphs' top (once for a face's file), which any thread of a shared system may ask for. */
static struct wb_static_mutex font_upright_lock = WB_STATIC_MUTEX_INIT;

static void font_defaults_make(void *argument);
static const char *font_default_name(int path);
static unsigned font_script_find(struct text_system *system, enum truetype_script script, uint32_t code_point, int *face_index);
static void font_script_open(struct text_system *system, enum truetype_script script);
static void font_own_open(struct text_system *system, int face);
static uint64_t font_key(const struct text_font *font, uint32_t code_point);
static struct text_look font_look(const struct text_font *font);
static size_t font_hash(const struct text_system *system, uint64_t key, struct text_look look);
static struct text_glyph_entry **font_slot(struct text_system *system, uint64_t key, struct text_look look);
static int font_slants(const struct text_system *system, const struct text_font *font, int face);
static int font_set_slant(struct text_face *face, int slant, unsigned phase);
static int font_grow(struct text_system *system);
static void font_entry_free(struct text_glyph_entry *entry);
static void font_bytes_count(struct text_bytes *bytes);
static unsigned font_find(struct text_system *system, const struct text_font *font, uint32_t code_point, int color, int *face_index, int *waiting, int *bold, int *used);
static unsigned font_find_glyph(struct text_system *system, const struct text_font *font, uint32_t code_point, int color, int *face_index, int *waiting, int *bold, int *used);
static int font_glyph_palette(const struct text_system *system, const struct text_font *font, int face, int used);
static int font_face_entry(const struct text_system *system, const struct text_font *font);
static int font_measure(struct text_system *system, const struct text_font *font, uint32_t code_point, struct text_glyph_entry *entry);
static int font_draw(struct text_system *system, const struct text_font *font, struct text_glyph_entry *entry);
static int font_measure_color(struct text_system *system, const struct text_font *font, unsigned index, int face_index, int waiting, int bold, struct text_glyph_entry *entry);
static int font_draw_color(struct text_system *system, const struct text_font *font, struct text_glyph_entry *entry);
static int font_measure_layers(struct text_system *system, const struct text_font *font, uint32_t code_point, unsigned index, int face_index, int waiting, unsigned first, unsigned count, struct text_glyph_entry *entry);
static int font_draw_layers(struct text_system *system, const struct text_font *font, struct text_glyph_entry *entry);
static void font_layer_blend(uint32_t *words, size_t stride, const uint8_t *cover, unsigned width, unsigned height, uint32_t color);
static int font_design_advance(const struct text_face *face, unsigned index, float size, int32_t *units);
static void font_emoji_open(struct text_system *system);
static unsigned font_emoji_index(struct text_system *system, uint32_t code_point);
static int font_embolden(unsigned pixels, const struct text_glyph_entry *entry);
static unsigned font_face_pixels(const struct text_system *system, int face, const struct text_font *font);
static float font_probe(const struct text_font *font, struct text_font *probe);
static void font_glyph_enlarge(struct text_glyph *glyph, float ratio);
static void font_glyph_raise(struct text_system *system, const struct text_font *font, uint32_t mark, struct text_glyph *glyph);
static void font_spread(uint8_t *line, size_t step, int count, int radius, uint8_t *copy);
static void font_widen(uint8_t *line, size_t step, int count, int before, int after, uint8_t *copy);
static int font_stroke_radius(const struct text_glyph_entry *entry);
static int font_stroke(uint8_t *pixels, int width, int height, int radius);
static int font_open_face(struct text_face *face, const char *path, int mapped);
static int font_file_get(const char *path, int mapped, struct text_bytes **bytes);
static int font_file_read(const char *path, int mapped, struct text_bytes **bytes);
static void font_fallback_open(struct text_system *system);
static void font_fallback_ja_open(struct text_system *system);
static void font_cache_clear(struct text_system *system);
static uint64_t font_generation_next(void);
static const unsigned char *font_table(const struct wb_buffer *data, const char *tag, size_t length);
static unsigned font_math_u16(const unsigned char *table, size_t length, size_t at);
static int font_math_covered(const unsigned char *table, size_t length, size_t at, unsigned glyph, unsigned *place);
static void font_math_assemble(const unsigned char *table, size_t length, size_t parts, unsigned overlap, float scale, float target,
    struct text_math_shape *shape);
static int font_base_read_u16(const unsigned char *bytes, size_t length, size_t offset, unsigned *value);
static int font_base_coord(const unsigned char *values, size_t values_len, size_t coord_count, int index, int *coordinate);
static void font_typo_metrics(const struct text_face *face, struct truetype_design_metrics *design);
static void font_want(struct text_system *system, int entry);
static int font_open_member(struct text_system *system, int entry, struct text_bytes *bytes);
static int font_same_face(const struct text_system *system, const struct text_bytes *bytes, const struct text_adjust *adjust, int italic);
static const struct text_face *font_file_face(const struct text_system *system, const struct text_bytes *bytes);
static int font_open_slot(struct text_system *system, struct text_bytes *bytes, const struct text_adjust *instance, struct truetype_face *made, int script, int extra, int italic, int *slot);
static int font_set_axes(struct truetype_face *face, const struct text_adjust *instance);
static void font_instance(const struct truetype_face *file, const struct text_family *member, const struct text_composite *composite, const struct text_variation *variation, int weight, struct text_adjust *instance);
static void font_axis_put(struct text_axis *list, int *count, int room, uint32_t tag, float value);
static float font_axis_clamp(const struct truetype_axis *axis, float value);
static int font_variation_add(struct text_system *system, const struct text_variation *variation);
static void font_variation_of(const struct text_system *system, int number, struct text_variation *variation);
static int font_member_face(struct text_system *system, const struct text_family *member, int weight, const struct text_variation *variation);
static int font_nearest_slot(const struct text_system *system, const struct text_bytes *bytes, const struct text_adjust *instance, int italic);
static int font_slot_used(const struct text_system *system, int slot);
static int font_composite_weight(const struct text_composite *composite, int weight);
static int font_range_weight(const struct text_composite *composite, int weight);
static int font_composite_get(struct text_system *system, uint32_t scope, const void *family, int weight_min, int weight_max, float stretch_min, float stretch_max, int italic, int *composite);
static int font_chain_bold(const struct text_system *system, const struct text_chain *chain, int entry, int face);
static int font_range_contains(const struct text_family *family, uint32_t code_point);
static int font_family_is(const struct text_system *system, const void *key, const void *family);
static const struct text_composite *font_family_composite(struct text_system *system, uint32_t scope, const void *family, float stretch, int weight, int italic);
static int font_first_available(struct text_system *system, const struct text_composite *composite, int weight, const struct text_variation *variation, struct text_font *font, int *waiting);
static int font_chain_varies(const struct text_system *system, const struct text_font *font);
static int font_chain_add(struct text_system *system, const struct text_chain *chain);
static int font_face_bold(const struct text_system *system, const struct text_font *font);
static unsigned font_composite_find(struct text_system *system, int composite, int weight, const struct text_variation *variation, uint32_t code_point, int *face_index, int *waiting);
static unsigned font_face_find(struct text_system *system, int face, uint32_t code_point, int *face_index);
static const struct font_space *font_space_of(uint32_t code_point);
static void font_lock(struct text_system *system);
static void font_unlock(struct text_system *system);
static int64_t font_floor_divide(int64_t value, int64_t by);
static int font_glyph(struct text_system *system, const struct text_font *font, uint32_t code_point, unsigned phase, int with_bitmap, struct text_glyph *glyph);
static int font_glyph_find(struct text_system *system, const struct text_font *font, uint32_t code_point, unsigned phase, int with_bitmap, struct text_glyph *glyph);
static size_t font_l1_index(uint64_t key, struct text_look look);
static void font_measure_aspects(struct text_face *face);
static int font_outline_top(const struct truetype_face *face, uint32_t code_point, float *top);
static int font_advance_share(const struct truetype_face *face, uint32_t code_point, unsigned units_per_em, float *share);
static int font_select_families(struct text_system *system, uint32_t scope, const void *const *families, size_t family_count, const uint16_t *palettes, int weight, int italic, const struct text_variation *variation, struct text_font *font);
static int font_glyph_outline(struct text_system *system, const struct text_font *font, uint32_t code_point, struct truetype_glyph_outline *outline, unsigned *units_per_em, int *face);
static void font_want_point(struct text_system *system, const struct text_font *font, uint32_t code_point);
static struct text_want_seen *font_want_seen(struct text_system *system, const struct text_font *font);

/*
 * Opens the fonts of a text system with the default companions of the
 * sans font (the files of the data directory, text_default_path).
 */
int
text_system_open(
	struct text_system *system,
	const struct text_font_paths *paths)
{
	struct text_font_companions companions;
	int error;

	/* The default bold font and monospaced fallback. */
	companions.bold = text_default_path(TEXT_PATH_BOLD);
	companions.fallback_mono = text_default_path(TEXT_PATH_FALLBACK_MONO);
	error = text_system_open_with(system, paths, &companions);
	if (error != 0)
		return error;

	/* Succeeded: the fonts are open. */
	return 0;
}

/*
 * Opens the fonts of a text system with the sans font's companions.  The
 * sans font is required; the monospace and the fallback fonts and the
 * companions are used when they open.
 */
int
text_system_open_with(
	struct text_system *system,
	const struct text_font_paths *paths,
	const struct text_font_companions *companions)
{
	const char *bold;
	const char *fallback_mono;
	const char *phases;
	size_t length;
	int error;

	/* Starts with no faces and an empty cache, under a number of its own. */
	memset(system, 0, sizeof(*system));
	system->generation = font_generation_next();
	system->select_serial = font_generation_next();
	system->prepare_serial = system->select_serial;

	/* Glyphs stand on quarters of a pixel (TEXT_PHASE_DEFAULT) unless BROWSER_TEXT_PHASE is 0, which asks for whole ones. */
	phases = getenv("BROWSER_TEXT_PHASE");
	system->phases = TEXT_PHASE_DEFAULT;
	if (phases != NULL)
		system->phases = strcmp(phases, "0") != 0;

	/* The sans font must open. */
	error = font_open_face(&system->faces[TEXT_FACE_SANS], paths->sans, 0);
	if (error != 0)
		return error;

	/* Its companions: the bold font for its bold glyphs, the monospaced fallback for the signs it lacks (an empty path is none). */
	bold = companions->bold;
	if (bold != NULL && bold[0] == '\0')
		bold = NULL;
	fallback_mono = companions->fallback_mono;
	if (fallback_mono != NULL && fallback_mono[0] == '\0')
		fallback_mono = NULL;
	(void)truetype_open_companions(system->faces[TEXT_FACE_SANS].face, bold, fallback_mono);

	/* The others are optional; the monospace font has the same fallback. */
	if (paths->mono != NULL) {
		error = font_open_face(&system->faces[TEXT_FACE_MONO], paths->mono, 0);
		if (error == 0)
			(void)truetype_open_companions(system->faces[TEXT_FACE_MONO].face, NULL, fallback_mono);
	}

	/* The fallback opens when a character first needs it; for now only its path is kept. */
	if (paths->fallback != NULL && paths->fallback[0] != '\0') {
		length = strlen(paths->fallback);
		system->fallback_path = malloc(length + 1U);
		if (system->fallback_path == NULL) {
			text_system_close(system);
			return ENOMEM;
		}
		memcpy(system->fallback_path, paths->fallback, length + 1U);

		/* The Japanese fallback, the colour emoji font and the fonts of the other scripts are the bundled ones, opened the same way. */
		system->fallback_ja_wanted = 1;
		system->emoji_wanted = 1;
		system->scripts_wanted = ((uint64_t)1 << TRUETYPE_SCRIPTS) - 1U;
	}

	/* Succeeded: the fonts are open. */
	return 0;
}

/*
 * Reports the path of a default font (TEXT_FACE_SANS, TEXT_FACE_MONO,
 * TEXT_FACE_FALLBACK, TEXT_FACE_FALLBACK_JA, a script's face from
 * TEXT_FACE_SCRIPT, or a companion: TEXT_PATH_BOLD,
 * TEXT_PATH_FALLBACK_MONO) in the directory of the system's bundled data,
 * or NULL for another face.  The string lives as long as the program; any
 * thread may call this.
 */
const char *
text_default_path(
	int face)
{
	/* Only the default faces and companions have a path. */
	if (face < TEXT_FACE_SANS || face >= TEXT_PATHS)
		return NULL;

	/* The paths, made on the first call. */
	wb_once_run(&font_defaults_once, font_defaults_make, NULL);

	/* Succeeded: the face's path (empty when the system named no directory). */
	return wb_buffer_string(&font_defaults[face]);
}

/*
 * Closes the fonts and frees the glyph cache.
 */
void
text_system_close(
	struct text_system *system)
{
	int index;
	int face;

	/* Frees every cached glyph and the table. */
	font_cache_clear(system);

	/* The fallback's path, when it was never needed. */
	free(system->fallback_path);

	/* The declared faces' ranges, and the tables of faces and composites. */
	for (face = 0; face < system->family_count; face++)
		free(system->families[face].ranges);
	free(system->families);
	free(system->composites);
	free(system->chains);
	free(system->variations);
	for (index = 0; index < system->want_seen_count; index++)
		free(system->want_seen[index]);

	/* Closes the faces and frees their files. */
	for (face = 0; face < TEXT_FACES; face++) {
		if (system->faces[face].open)
			truetype_close(system->faces[face].face);
		text_bytes_release(system->faces[face].bytes);
	}

	/* The lock a shared system made. */
	if (system->lock_ready)
		wb_mutex_destroy(&system->lock);

	/* Nothing is left open. */
	memset(system, 0, sizeof(*system));
}

/*
 * Selects a style's face, logical size and positive rasterizer size.
 * A zero logical size stays distinct from the rasterizer's minimum pixel size.
 */
void
text_select_font(
	const struct text_system *system,
	int monospace,
	float size,
	int weight,
	struct text_font *font)
{
	float rounded;
	int empty;

	/* Monospace text uses its actual open face before later family selection. */
	font->face = TEXT_FACE_SANS;
	if (monospace && system->faces[TEXT_FACE_MONO].open)
		font->face = TEXT_FACE_MONO;
	font->default_face = font->face;

	/* The language the text system gives a text that declares none; the caller may set its own. */
	font->japanese = system->japanese;

	/* Logical zero must not become a one-pixel advance when rasterization is clamped. */
	empty = 0;
	if (size == 0.0f)
		empty = 1;

	/* Positive and fractional inputs retain their existing minimum-size behavior. */
	if (size < (float)FONT_PIXELS_MIN)
		size = (float)FONT_PIXELS_MIN;

	/* A layout measures a font larger than the rasterizer draws; its bound only keeps the arithmetic finite. */
	if (size > FONT_SIZE_MAX)
		size = FONT_SIZE_MAX;

	/* Layout and metrics observe true zero independently of the safe rasterizer size. */
	font->size = size;
	if (empty)
		font->size = 0.0f;

	/* Rounds the rasterizer's request while keeping its minimum strictly positive. */
	rounded = size + 0.5f;
	if (rounded < (float)FONT_PIXELS_MIN)
		rounded = (float)FONT_PIXELS_MIN;

	/* Rounded upper bounds cannot exceed the supported raster size. */
	if (rounded > (float)FONT_PIXELS_MAX)
		rounded = (float)FONT_PIXELS_MAX;

	/* Publishes the positive draw size separately from logical zero. */
	font->pixels = (unsigned)rounded;

	/* A family's composite face is selected after this (text_select_families). */
	font->composite = 0;

	/* Synthetic bold remains a style choice even when the selected font has no ink. */
	font->bold = 0;
	if (weight >= FONT_BOLD_WEIGHT)
		font->bold = 1;

	/* The glyphs' ink, not an outline (a text stroke sets its own), and upright (an italic style sets its own). */
	font->stroke = 0;
	font->slant = 0;

	/* The colour of a colour face's layers is decided where the text is drawn, and their palette by the style's. */
	font->ink = 0U;
	font->palette = 0;

	/* Page text applies letter-spacing separately; control paths set their own. */
	font->letter = 0;
	font->no_kern = TEXT_KERN_ALL;
	font->alternates = 0U;
	font->line = TEXT_LINE_ACROSS;
	font->trims = 0;
	font->caps = 0U;
	font->font_adjust_metric = TEXT_FONT_ADJUST_NONE;
	font->font_adjust = 0.0f;

	/* Succeeded: the selected face and independent logical/raster sizes are ready. */
	return;
}

/* Finds the composite of a scope, family, weights and style, or adds an empty one: 0, ENOSPC or ENOMEM. */
static int
font_composite_get(
	struct text_system *system,
	uint32_t scope,
	const void *family,
	int weight_min,
	int weight_max,
	float stretch_min,
	float stretch_max,
	int italic,
	int *composite)
{
	struct text_composite *composites;
	struct text_composite *entry;
	int capacity;
	int index;
	int same;

	/* The one there is. */
	for (index = 0; index < system->composite_count; index++) {
		entry = &system->composites[index];
		if (entry->scope != scope || entry->weight_min != weight_min || entry->weight_max != weight_max ||
		    entry->stretch_min != stretch_min || entry->stretch_max != stretch_max)
			continue;
		if (entry->italic != italic)
			continue;
		same = font_family_is(system, entry->family, family);
		if (!same)
			continue;
		*composite = index;
		return 0;
	}

	/* The table grows by doubling. */
	if (system->composite_count >= TEXT_DECLARED_MAX)
		return ENOSPC;
	if (system->composite_count >= system->composite_capacity) {
		capacity = system->composite_capacity * 2;
		if (capacity < 16)
			capacity = 16;
		composites = realloc(system->composites, (size_t)capacity * sizeof(*composites));
		if (composites == NULL)
			return ENOMEM;
		system->composites = composites;
		system->composite_capacity = capacity;
	}

	/* A new one with no member. */
	entry = &system->composites[system->composite_count];
	entry->scope = scope;
	entry->family = family;
	entry->weight_min = weight_min;
	entry->weight_max = weight_max;
	entry->stretch_min = stretch_min;
	entry->stretch_max = stretch_max;
	entry->any_auto = 0;
	entry->italic = italic;
	entry->last = -1;
	entry->live = 0;
	if (weight_max > weight_min)
		system->varying++;
	*composite = system->composite_count;
	system->composite_count++;

	/* Succeeded: the composite is added. */
	return 0;
}

/*
 * Declares a web face: one @font-face rule's family, weights, style and
 * unicode-range (ranges sorted and joined; none for every code point).  It
 * is not open and not fetched: a character in its range being measured or
 * drawn makes it wanted (text_take_wanted), and text_load_face_bytes opens it.
 * The face joins the composite of its scope (the document whose rule it is),
 * family, weights and style.  *entry is its number.  Returns ENOSPC at the most faces a system declares, ENOMEM.
 */
int
text_declare_face(
	struct text_system *system,
	uint32_t scope,
	const void *family,
	int weight_min,
	int weight_max,
	float stretch_min,
	float stretch_max,
	int italic,
	const struct text_range *ranges,
	size_t range_count,
	int *entry)
{
	struct text_family *families;
	struct text_family *member;
	struct text_composite *composite;
	struct text_range *kept;
	int capacity;
	int index;
	int error;

	/* The most it declares. */
	if (system->family_count >= TEXT_DECLARED_MAX)
		return ENOSPC;

	/* The table of faces grows by doubling. */
	if (system->family_count >= system->family_capacity) {
		capacity = system->family_capacity * 2;
		if (capacity < 16)
			capacity = 16;
		families = realloc(system->families, (size_t)capacity * sizeof(*families));
		if (families == NULL)
			return ENOMEM;
		system->families = families;
		system->family_capacity = capacity;
	}

	/* Its ranges are its own. */
	kept = NULL;
	if (range_count != 0) {
		kept = malloc(range_count * sizeof(*kept));
		if (kept == NULL)
			return ENOMEM;
		memcpy(kept, ranges, range_count * sizeof(*kept));
	}

	/* The composite of the same family, weights and style, or a new one. */
	error = font_composite_get(system, scope, family, weight_min, weight_max, stretch_min, stretch_max, italic, &index);
	if (error != 0) {
		free(kept);
		return error;
	}
	composite = &system->composites[index];

	/* The new face is the composite's last member. */
	member = &system->families[system->family_count];
	member->composite = (int)(composite - system->composites);
	member->previous = composite->last;
	member->ranges = kept;
	member->range_count = range_count;
	member->state = TEXT_DECLARED_UNLOADED;
	member->face = -1;
	member->script = 0;
	member->used = 0;
	member->hidden = 0;
	member->drawn_hidden = 0;
	member->weight_auto = 0;
	member->listed = 1;
	member->adjust = font_unadjusted;
	memset(&member->settings, 0, sizeof(member->settings));
	*entry = system->family_count;
	composite->last = system->family_count;
	composite->live++;
	system->unloaded++;
	portable_atomic_store(&system->family_count, system->family_count + 1, PORTABLE_RELEASE);
	portable_atomic_store(&system->select_serial, font_generation_next(), PORTABLE_RELEASE);
	portable_atomic_store(&system->prepare_serial, font_generation_next(), PORTABLE_RELEASE);

	/* Succeeded: the face is declared (text_faces_declared forgets the glyphs it may change). */
	return 0;
}

/*
 * Gives a declared face the measures its @font-face rule overrides, which it
 * takes when it opens.  EINVAL for a face that is not declared or is open.
 */
int
text_adjust_face(
	struct text_system *system,
	int entry,
	const struct text_adjust *adjust)
{
	/* Only a declared face whose glyphs were not measured yet. */
	if (entry < 0 || entry >= system->family_count || system->families[entry].state == TEXT_DECLARED_LOADED)
		return EINVAL;
	system->families[entry].adjust = *adjust;

	/* Succeeded: the face opens with them. */
	return 0;
}

/*
 * Gives a declared face the values its @font-face rule's
 * font-variation-settings give the axes, which it takes when it opens.
 * EINVAL for a face that is not declared or is open.
 */
int
text_face_settings(
	struct text_system *system,
	int entry,
	const struct text_axes *settings)
{
	/* Only a declared face whose glyphs were not measured yet. */
	if (entry < 0 || entry >= system->family_count || system->families[entry].state == TEXT_DECLARED_LOADED)
		return EINVAL;
	system->families[entry].settings = *settings;

	/* Succeeded: the face opens with them. */
	return 0;
}

/*
 * Says a declared face is one a script made.  Script faces open at most
 * TEXT_SCRIPT_WEB_FACES web faces of their own, so that the style sheets'
 * faces keep the rest.
 */
void
text_script_face(
	struct text_system *system,
	int entry)
{
	/* Only a declared face. */
	if (entry >= 0 && entry < system->family_count)
		system->families[entry].script = 1;
}

/*
 * Gives a declared face the widths and the axis values its rule has now, as a
 * rule edited through the CSSOM asks without its file being read again.  The
 * face moves to the composite of its new widths and is listed there; its
 * glyphs are picked and measured again from now on.
 */
int
text_restyle_face(
	struct text_system *system,
	int entry,
	float stretch_min,
	float stretch_max,
	const struct text_axes *settings)
{
	struct text_family *member;
	struct text_composite *composite;
	struct text_composite kept;
	int *link;
	int index;
	int error;

	/* Only a declared face. */
	if (entry < 0 || entry >= system->family_count)
		return EINVAL;
	member = &system->families[entry];

	/* The composite of the new widths (the table may move, so the old one is copied first). */
	kept = system->composites[member->composite];
	error = font_composite_get(system, kept.scope, kept.family, kept.weight_min, kept.weight_max, stretch_min, stretch_max, kept.italic, &index);
	if (error != 0)
		return error;

	/* A listed face leaves its composite's list and becomes the last of the new one. */
	if (index != member->composite && member->listed) {
		composite = &system->composites[member->composite];
		for (link = &composite->last; *link >= 0; link = &system->families[*link].previous) {
			if (*link == entry) {
				*link = member->previous;
				break;
			}
		}
		if (member->state != TEXT_DECLARED_FAILED)
			composite->live--;
		composite = &system->composites[index];
		member->previous = composite->last;
		composite->last = entry;
		if (member->state != TEXT_DECLARED_FAILED)
			composite->live++;
	}
	member->composite = index;

	/* A face whose rule gives no weight keeps its composite varying. */
	composite = &system->composites[index];
	if (member->weight_auto && !composite->any_auto) {
		if (composite->weight_max == composite->weight_min)
			system->varying++;
		composite->any_auto = 1;
	}
	member->settings = *settings;

	/* Fonts are picked again from now on. */
	portable_atomic_store(&system->select_serial, font_generation_next(), PORTABLE_RELEASE);
	portable_atomic_store(&system->prepare_serial, font_generation_next(), PORTABLE_RELEASE);
	font_cache_clear(system);

	/* Succeeded: the face answers for its new widths. */
	return 0;
}

/*
 * Says a face just declared has no weight of its own (font-weight: auto): its
 * variable font takes the weight asked for, while the other faces of its
 * composite keep theirs.  Only a face not yet asked for is marked.
 */
void
text_auto_weight(
	struct text_system *system,
	int entry)
{
	struct text_family *member;
	struct text_composite *composite;

	/* Only a face just declared. */
	if (entry < 0 || entry >= system->family_count)
		return;
	member = &system->families[entry];
	if (member->state != TEXT_DECLARED_UNLOADED || member->weight_auto)
		return;

	/* Its composite takes more than one weight from now on. */
	composite = &system->composites[member->composite];
	if (!composite->any_auto && composite->weight_max == composite->weight_min)
		system->varying++;
	composite->any_auto = 1;
	member->weight_auto = 1;
	portable_atomic_store(&system->select_serial, font_generation_next(), PORTABLE_RELEASE);
	portable_atomic_store(&system->prepare_serial, font_generation_next(), PORTABLE_RELEASE);
}

/*
 * Tells whether a text was looked up in an open declared face.  A face may
 * open before any text asks for it (on the bytes another face has).
 */
int
text_face_used(
	const struct text_system *system,
	int entry)
{
	/* A number that is no declared face was never looked up. */
	if (entry < 0 || entry >= system->family_count)
		return 0;

	/* Succeeded: whether a text met it. */
	return system->families[entry].used;
}

/*
 * Tells the system that faces were declared: a character may now be drawn
 * from a new member instead of what it was, so every cached glyph goes.
 * One call after a run of text_declare_face does what each of them would.
 */
void
text_faces_declared(
	struct text_system *system)
{
	/* The cached glyphs. */
	font_cache_clear(system);

	/* Nothing to report: the cache is empty. */
	return;
}

/*
 * Rebuilds every composite's member list in the order given by entries:
 * faces not named in entries are left unlisted, while listed faces are
 * linked so that later entries win over earlier ones within their composite.
 * Advances both selection and preparation serials and clears cached glyphs.
 */
int
text_order_faces(
	struct text_system *system,
	const int *entries,
	size_t count)
{
	struct text_family *member;
	struct text_composite *composite;
	size_t index;
	int entry;

	/* Refuses a missing entry array when entries were supplied. */
	if (count > 0U && entries == NULL)
		return EINVAL;

	/* Validates every entry index before modifying any composite chain. */
	for (index = 0U; index < count; index++) {
		entry = entries[index];
		if (entry < 0 || entry >= system->family_count)
			return EINVAL;
	}

	/* Resets every composite to an empty member list with no live faces. */
	for (index = 0U; index < (size_t)system->composite_count; index++) {
		system->composites[index].last = -1;
		system->composites[index].live = 0;
	}

	/* Marks every declared face unlisted until linked below. */
	for (index = 0U; index < (size_t)system->family_count; index++) {
		system->families[index].listed = 0;
		system->families[index].previous = -1;
	}

	/* Links listed faces in order so later entries take precedence in each composite. */
	for (index = 0U; index < count; index++) {
		entry = entries[index];
		member = &system->families[entry];

		/* Ignores duplicate entries so a composite chain never forms a cycle. */
		if (member->listed)
			continue;

		/* Prepends the face onto its composite's reverse-order member list. */
		composite = &system->composites[member->composite];
		member->previous = composite->last;
		composite->last = entry;
		member->listed = 1;

		/* Counts non-failed listed members toward composite availability. */
		if (member->state != TEXT_DECLARED_FAILED)
			composite->live++;
	}

	/* Invalidates cached font selections, box font preparation, and glyph bitmaps. */
	portable_atomic_store(&system->select_serial, font_generation_next(), PORTABLE_RELEASE);
	portable_atomic_store(&system->prepare_serial, font_generation_next(), PORTABLE_RELEASE);
	font_cache_clear(system);

	/* Succeeded: composites now reflect the requested face list and order. */
	return 0;
}

/*
 * Opens a declared face on a font file's bytes, which the caller holds (the
 * face takes a hold of its own).  A face on the same bytes with the same
 * measures as an open web face is that web face.  Returns ENOSPC when the
 * system holds as many open web faces as it can (or script faces as many as
 * they may), EINVAL for a face that is open or failed, or the error of a
 * file that does not open (the face stays as it was, for the page to try
 * another file or free slots).
 */
int
text_load_face_bytes(
	struct text_system *system,
	int entry,
	struct text_bytes *bytes)
{
	int error;

	error = font_open_member(system, entry, bytes);
	if (error != 0)
		return error;

	/* A character drawn from another face while it was awaited may be drawn from it now. */
	font_cache_clear(system);
	return 0;
}

/*
 * Opens a face on bytes the caller holds while it is being made wanted
 * (from face_wanted): no glyph was looked up in it before, so the cached
 * ones stay.  Returns ENOSPC (the face stays wanted) or what
 * text_load_face_bytes does.
 */
int
text_open_wanted(
	struct text_system *system,
	int entry,
	struct text_bytes *bytes)
{
	if (entry < 0 || entry >= system->family_count || system->families[entry].state != TEXT_DECLARED_WANTED)
		return EINVAL;
	return font_open_member(system, entry, bytes);
}

/* Makes a font file's bytes held once from data (left empty); 0 or ENOMEM. */
int
text_bytes_make(
	struct wb_buffer *data,
	struct text_bytes **bytes)
{
	struct text_bytes *made;

	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->refs = 1U;
	made->data = *data;
	wb_buffer_init(data);
	font_bytes_count(made);
	*bytes = made;
	return 0;
}

/* Opens a declared face on held bytes (taking a hold), without forgetting the cached glyphs; ENOSPC leaves the face as it was. */
static int
font_open_member(
	struct text_system *system,
	int entry,
	struct text_bytes *bytes)
{
	const struct text_face *open;
	const struct truetype_face *file;
	struct truetype_face *made;
	struct text_adjust instance;
	struct text_family *member;
	int index;
	int error;

	/* Only a declared face that is neither open nor failed. */
	if (entry < 0 || entry >= system->family_count)
		return EINVAL;
	member = &system->families[entry];
	if (member->state == TEXT_DECLARED_LOADED || member->state == TEXT_DECLARED_FAILED)
		return EINVAL;

	/* The axes the file has are read from a face open on it, else from one opened now, which the slot takes. */
	made = NULL;
	open = font_file_face(system, bytes);
	if (open == NULL) {
		error = truetype_open(bytes->data.data, bytes->data.length, 0, &made);
		if (error != 0)
			return error;
		file = made;
	} else {
		file = open->face;
	}

	/* A variable font opens at the normal weight and width, as its rule says; texts that ask otherwise open their own. */
	instance = member->adjust;
	if (open == NULL || open->varies)
		font_instance(file, member, &system->composites[member->composite], NULL, FONT_NORMAL_WEIGHT, &instance);
	error = font_open_slot(system, bytes, &instance, made, member->script, 0, system->composites[member->composite].italic, &index);
	if (error != 0)
		return error;

	/* The declared face is open, and a character may now be drawn from it (prepare_serial stays: boxes covering its range are rebuilt). */
	if (member->state == TEXT_DECLARED_WANTED)
		system->wanted--;
	if (member->state == TEXT_DECLARED_UNLOADED)
		system->unloaded--;
	member->state = TEXT_DECLARED_LOADED;
	member->face = index;
	portable_atomic_store(&system->select_serial, font_generation_next(), PORTABLE_RELEASE);
	return 0;
}

/* The open web face on these bytes with these measures and instance, or -1. */
static int
font_same_face(
	const struct text_system *system,
	const struct text_bytes *bytes,
	const struct text_adjust *adjust,
	int italic)
{
	const struct text_face *face;
	int index;

	/* Each web face opened so far, declared italic or not as asked (one file may serve rules of both). */
	for (index = TEXT_FACE_WEB; index < TEXT_FACE_WEB + system->web_count; index++) {
		face = &system->faces[index];
		if (face->bytes == bytes && face->italic == italic && memcmp(&face->adjust, adjust, sizeof(*adjust)) == 0)
			return index;
	}

	/* None. */
	return -1;
}

/* An open web face on these bytes, whatever its instance, whose file tells the axes; NULL when there is none. */
static const struct text_face *
font_file_face(
	const struct text_system *system,
	const struct text_bytes *bytes)
{
	const struct text_face *face;
	int index;

	/* The first web face opened on the file. */
	for (index = TEXT_FACE_WEB; index < TEXT_FACE_WEB + system->web_count; index++) {
		face = &system->faces[index];
		if (face->open && face->bytes == bytes)
			return face;
	}

	/* The file has none. */
	return NULL;
}

/*
 * Finds the open web face on these bytes with these measures at an instance,
 * or opens one and sets its axes; made is a face already opened on the bytes
 * for it (NULL: none), which it takes or closes.  An extra face, one for
 * another instance of an open member's file, counts against
 * TEXT_WEIGHT_FACES.  ENOSPC when no more open, or the error of a file that
 * does not open.
 */
static int
font_open_slot(
	struct text_system *system,
	struct text_bytes *bytes,
	const struct text_adjust *instance,
	struct truetype_face *made,
	int script,
	int extra,
	int italic,
	int *slot)
{
	struct truetype_axis axis;
	struct text_adjust wanted;
	struct text_face *face;
	const unsigned char *table;
	size_t length;
	int index;
	int error;

	/* The one open at the instance already (a retired one is in use again). */
	wanted = *instance;
	index = font_same_face(system, bytes, &wanted, italic);
	if (index >= 0) {
		if (made != NULL)
			truetype_close(made);
		system->faces[index].retired = 0U;
		*slot = index;
		return 0;
	}

	/* The first closed web face slot, or the one after the last (script faces and instances take only their share of them). */
	for (index = TEXT_FACE_WEB; index < TEXT_FACE_WEB + system->web_count; index++) {
		if (!system->faces[index].open && system->faces[index].bytes == NULL)
			break;
	}
	if ((script && system->script_web_count >= TEXT_SCRIPT_WEB_FACES) ||
	    (extra && system->weight_count >= TEXT_WEIGHT_FACES) || index >= TEXT_FACE_WEB + TEXT_WEB_FACES) {
		if (made != NULL)
			truetype_close(made);
		return ENOSPC;
	}
	face = &system->faces[index];

	/* The face opens on the bytes, which it holds until the system closes (the faces that share it take no hold). */
	if (made == NULL) {
		error = truetype_open(bytes->data.data, bytes->data.length, 0, &made);
		if (error != 0)
			return error;
	}
	face->face = made;

	/* The axes are set before any other thread sees the face; a file whose outlines are not varied keeps its own shapes. */
	table = text_font_table(&bytes->data, "fvar", 16U, &length);
	face->varies = table != NULL;
	error = font_set_axes(face->face, &wanted);
	if (error == ENOENT || error == ENOTSUP) {
		face->varies = 0;
		wanted.weight = 0.0f;
		memset(&wanted.axes, 0, sizeof(wanted.axes));
		error = 0;
	}
	if (error != 0) {
		truetype_close(face->face);
		face->face = NULL;
		return error;
	}

	/* From a font with an optical size axis on, a style's optical size is part of what a chain asks. */
	error = truetype_find_axis(face->face, FONT_OPTICAL_AXIS, &axis);
	if (error == 0 && face->varies)
		portable_atomic_store(&system->optical_sizes, 1, PORTABLE_RELEASE);

	/* Reads the colour layers before any other thread sees the face. */
	text_layers_read(&bytes->data, &face->layers);

	/* Publishes it. */
	portable_atomic_fetch_add(&bytes->refs, 1U, PORTABLE_RELAXED);
	face->bytes = bytes;
	face->adjust = wanted;
	face->script = script;
	face->extra = extra;
	face->italic = italic;
	face->retired = 0U;
	portable_atomic_store(&face->open, 1, PORTABLE_RELEASE);
	if (index - TEXT_FACE_WEB + 1 > system->web_count)
		system->web_count = index - TEXT_FACE_WEB + 1;
	if (script)
		system->script_web_count++;
	if (extra)
		system->weight_count++;
	*slot = index;

	/* Succeeded: the face is open. */
	return 0;
}

/* Sets a face just opened to an instance's weight and other axes: 0, or what setting one reported. */
static int
font_set_axes(
	struct truetype_face *face,
	const struct text_adjust *instance)
{
	int index;
	int error;

	/* The weight, when the instance has one. */
	if (instance->weight != 0.0f) {
		error = truetype_set_axis(face, FONT_WEIGHT_AXIS, instance->weight);
		if (error != 0)
			return error;
	}

	/* Each other axis away from its default. */
	for (index = 0; index < instance->axes.count; index++) {
		error = truetype_set_axis(face, instance->axes.axis[index].tag, instance->axes.axis[index].value);
		if (error != 0)
			return error;
	}

	/* Succeeded: the face is at the instance. */
	return 0;
}

/*
 * The instance of a member's variable font that a weight and what a style
 * asks (variation, NULL for nothing) take: the member's measures, the value
 * of the wght axis (0: the file has none) and of the other axes the file has
 * whose value is away from the default, in the order of their tags.  The
 * weight and the width come first, kept within the ranges its rule gives,
 * then the optical size, the rule's font-variation-settings and the style's,
 * which are kept within the axes' ranges alone.
 */
static void
font_instance(
	const struct truetype_face *file,
	const struct text_family *member,
	const struct text_composite *composite,
	const struct text_variation *variation,
	int weight,
	struct text_adjust *instance)
{
	struct text_axis asked[2 + TEXT_AXES * 2];
	struct truetype_axis axis;
	float value;
	int count;
	int index;
	int error;

	/* The member's measures, with no axis set yet. */
	*instance = member->adjust;
	instance->weight = 0.0f;
	memset(&instance->axes, 0, sizeof(instance->axes));

	/* What is asked of the axes, the later of two values of a tag counting. */
	count = 0;
	value = 100.0f;
	if (variation != NULL)
		value = variation->stretch;
	if (composite->stretch_min > 0.0f && value < composite->stretch_min)
		value = composite->stretch_min;
	if (composite->stretch_min > 0.0f && value > composite->stretch_max)
		value = composite->stretch_max;
	font_axis_put(asked, &count, 2 + TEXT_AXES * 2, FONT_WIDTH_AXIS, value);
	if (variation != NULL && variation->optical > 0.0f)
		font_axis_put(asked, &count, 2 + TEXT_AXES * 2, FONT_OPTICAL_AXIS, variation->optical);
	for (index = 0; index < member->settings.count; index++)
		font_axis_put(asked, &count, 2 + TEXT_AXES * 2, member->settings.axis[index].tag, member->settings.axis[index].value);
	if (variation != NULL) {
		for (index = 0; index < variation->settings.count; index++)
			font_axis_put(asked, &count, 2 + TEXT_AXES * 2, variation->settings.axis[index].tag, variation->settings.axis[index].value);
	}

	/* The weight: within the rule's range (unless it gives none), then the settings' value, within the axis. */
	error = truetype_find_axis(file, FONT_WEIGHT_AXIS, &axis);
	if (error == 0) {
		if (!member->weight_auto)
			weight = font_range_weight(composite, weight);
		value = (float)weight;
		for (index = 0; index < count; index++) {
			if (asked[index].tag == FONT_WEIGHT_AXIS)
				value = asked[index].value;
		}
		instance->weight = font_axis_clamp(&axis, value);
	}

	/* The other axes the file has, those at their default left out so that one shape opens one face. */
	for (index = 0; index < count; index++) {
		if (asked[index].tag == FONT_WEIGHT_AXIS)
			continue;
		error = truetype_find_axis(file, asked[index].tag, &axis);
		if (error != 0)
			continue;
		value = font_axis_clamp(&axis, asked[index].value);
		if (value != axis.normal)
			font_axis_put(instance->axes.axis, &instance->axes.count, TEXT_AXES, asked[index].tag, value);
	}
}

/* Gives a tag a value in a list kept by tag, replacing the value it had; a new tag past the list's room is left out. */
static void
font_axis_put(
	struct text_axis *list,
	int *count,
	int room,
	uint32_t tag,
	float value)
{
	int at;

	/* The tag's place, or where it goes. */
	for (at = 0; at < *count && list[at].tag < tag; at++)
		continue;
	if (at < *count && list[at].tag == tag) {
		list[at].value = value;
		return;
	}

	/* A new tag moves those past it up. */
	if (*count >= room)
		return;
	memmove(&list[at + 1], &list[at], (size_t)(*count - at) * sizeof(*list));
	list[at].tag = tag;
	list[at].value = value;
	(*count)++;
}

/* Keeps a value within an axis's range (a value that is no number takes the default). */
static float
font_axis_clamp(
	const struct truetype_axis *axis,
	float value)
{
	if (value != value)
		return axis->normal;
	if (value < axis->minimum)
		return axis->minimum;
	if (value > axis->maximum)
		return axis->maximum;

	/* The value is on the axis. */
	return value;
}

/*
 * The face of an open member at a weight and variation: its own face when that
 * is a static font's or already at the instance, else another on the same
 * file.  When no more open, the open one of the file nearest the instance
 * draws.
 */
static int
font_member_face(
	struct text_system *system,
	const struct text_family *member,
	int weight,
	const struct text_variation *variation)
{
	const struct text_face *face;
	struct text_adjust instance;
	int differs;
	int slot;
	int error;

	/* A static font is its own face at every instance. */
	face = &system->faces[member->face];
	if (!face->varies)
		return member->face;

	/* The member's own face may be at the instance already. */
	font_instance(face->face, member, &system->composites[member->composite], variation, weight, &instance);
	differs = memcmp(&face->adjust, &instance, sizeof(instance));
	if (differs == 0)
		return member->face;
	error = font_open_slot(system, face->bytes, &instance, NULL, member->script, 1, face->italic, &slot);
	if (error == 0)
		return slot;

	/* No face at the instance: the nearest there is (the member's own at least). */
	slot = font_nearest_slot(system, face->bytes, &instance, face->italic);
	if (slot < 0)
		return member->face;

	/* The nearest one is in use again if it was retired. */
	system->faces[slot].retired = 0U;
	return slot;
}

/*
 * The open variable web face on these bytes with these measures that is
 * nearest an instance, or -1: one with the same axes besides the weight if
 * there is one, then the nearest weight, the lighter of two as near.
 */
static int
font_nearest_slot(
	const struct text_system *system,
	const struct text_bytes *bytes,
	const struct text_adjust *instance,
	int italic)
{
	struct text_adjust other;
	float distance;
	float best_distance;
	float best_weight;
	int best_same;
	int same;
	int best;
	int index;
	int differs;

	/* Each web face of the file opened so far. */
	best = -1;
	best_same = 0;
	best_distance = 0.0f;
	best_weight = 0.0f;
	for (index = TEXT_FACE_WEB; index < TEXT_FACE_WEB + system->web_count; index++) {
		if (system->faces[index].bytes != bytes || !system->faces[index].varies)
			continue;
		if (system->faces[index].italic != italic)
			continue;

		/* The same measures, whatever the instance. */
		other = system->faces[index].adjust;
		other.weight = instance->weight;
		other.axes = instance->axes;
		differs = memcmp(&other, instance, sizeof(other));
		if (differs != 0)
			continue;

		/* The same axes first, then the nearer weight, the lighter of two as near. */
		differs = memcmp(&system->faces[index].adjust.axes, &instance->axes, sizeof(instance->axes));
		same = differs == 0;
		distance = fabsf(system->faces[index].adjust.weight - instance->weight);
		if (best < 0 || same > best_same || (same == best_same && (distance < best_distance ||
		    (distance == best_distance && system->faces[index].adjust.weight < best_weight)))) {
			best = index;
			best_same = same;
			best_distance = distance;
			best_weight = system->faces[index].adjust.weight;
		}
	}
	return best;
}

/*
 * The weight a composite's faces are looked up at for a weight asked, which is
 * first rounded to the nearest step (halves up, and never to 0, which is no
 * weight): that one when a member is auto (each other member keeps its own
 * range), else the nearest of the composite's range, whose bounds stay as they
 * are.
 */
static int
font_composite_weight(
	const struct text_composite *composite,
	int weight)
{
	weight = (weight + FONT_WEIGHT_STEP / 2) / FONT_WEIGHT_STEP * FONT_WEIGHT_STEP;
	if (weight < FONT_WEIGHT_STEP)
		weight = FONT_WEIGHT_STEP;

	/* An auto member takes the weight as it is. */
	if (composite->any_auto)
		return weight;

	/* Within the composite's range. */
	return font_range_weight(composite, weight);
}

/* The weight of a composite's range nearest a weight. */
static int
font_range_weight(
	const struct text_composite *composite,
	int weight)
{
	if (weight < composite->weight_min)
		return composite->weight_min;
	if (weight > composite->weight_max)
		return composite->weight_max;

	/* The weight is in the range. */
	return weight;
}

/*
 * Gives a declared face up: it is not used again, and a composite whose
 * every member failed is not a font.  Failing a failed face does nothing.
 * The glyph cache is cleared when fonts have chains: a character resolved
 * while the face was awaited may be drawn from the next composite now.
 */
void
text_fail_face(
	struct text_system *system,
	int entry)
{
	struct text_family *member;

	/* A face that is not declared, or already failed, changes nothing. */
	if (entry < 0 || entry >= system->family_count)
		return;
	member = &system->families[entry];
	if (member->state == TEXT_DECLARED_FAILED)
		return;

	/* It no longer waits to be fetched. */
	if (member->state == TEXT_DECLARED_WANTED)
		system->wanted--;
	if (member->state == TEXT_DECLARED_UNLOADED)
		system->unloaded--;

	/* Only a currently listed face contributes to its composite's live count. */
	if (member->listed)
		system->composites[member->composite].live--;
	member->state = TEXT_DECLARED_FAILED;
	portable_atomic_store(&system->select_serial, font_generation_next(), PORTABLE_RELEASE);
	portable_atomic_store(&system->prepare_serial, font_generation_next(), PORTABLE_RELEASE);

	/* A glyph cached while the member was awaited came from another face, and the font may now be drawn from the next composite. */
	if (system->chain_count > 0)
		font_cache_clear(system);
}

/*
 * Resets a declared face that has not opened a font slot back to unloaded,
 * so a returning rule can reuse the entry without allocating a new slot.
 * Restores composite availability when the face is currently listed,
 * advances the selection and preparation serials, and clears cached glyphs.
 */
void
text_reset_face(
	struct text_system *system,
	int entry)
{
	struct text_family *member;
	int was_failed;

	/* Only a declared face that has not opened a font slot can be reset. */
	if (entry < 0 || entry >= system->family_count)
		return;
	member = &system->families[entry];
	if (member->state == TEXT_DECLARED_LOADED)
		return;

	/* Adjusts the system's wanted count and remembers whether live must be restored. */
	was_failed = 0;
	if (member->state == TEXT_DECLARED_FAILED) {
		was_failed = 1;
	} else if (member->state == TEXT_DECLARED_WANTED) {
		system->wanted--;
	}

	/* Counts the entry as unloaded again whenever it had moved past unloaded. */
	if (member->state != TEXT_DECLARED_UNLOADED)
		system->unloaded++;

	/* Restores the member to a clean unloaded state. */
	member->state = TEXT_DECLARED_UNLOADED;
	member->used = 0;
	member->hidden = 0;
	member->drawn_hidden = 0;

	/* Restores composite availability when a previously failed face is still listed. */
	if (was_failed && member->listed)
		system->composites[member->composite].live++;

	/* Invalidates cached font selections, box font preparation, and glyph bitmaps. */
	portable_atomic_store(&system->select_serial, font_generation_next(), PORTABLE_RELEASE);
	portable_atomic_store(&system->prepare_serial, font_generation_next(), PORTABLE_RELEASE);
	if (system->chain_count > 0)
		font_cache_clear(system);
}

/*
 * Gives up a declared face's open file: an open member is unloaded again (a
 * failed one stays failed), and each web face slot no open member draws with
 * is retired at this moment's serial, to be closed by text_close_retired
 * once no layout made before now is left to name it.  Layouts made after it
 * pick their fonts again.
 */
void
text_retire_face(
	struct text_system *system,
	int entry)
{
	struct text_family *member;
	struct text_face *face;
	uint64_t serial;
	int index;
	int used;

	/* A face that is not declared has no slot. */
	if (entry < 0 || entry >= system->family_count)
		return;
	member = &system->families[entry];

	/* An open member waits to be asked for again. */
	if (member->state == TEXT_DECLARED_LOADED) {
		member->state = TEXT_DECLARED_UNLOADED;
		member->used = 0;
		member->hidden = 0;
		member->drawn_hidden = 0;
		system->unloaded++;
	}
	member->face = -1;

	/* The slots left without an open member (the face's own and those of other weights of its file). */
	serial = font_generation_next();
	for (index = TEXT_FACE_WEB; index < TEXT_FACE_WEB + system->web_count; index++) {
		face = &system->faces[index];
		if (!face->open || face->retired != 0U)
			continue;
		used = font_slot_used(system, index);
		if (!used)
			face->retired = serial;
	}

	/* Fonts are picked again from now on. */
	portable_atomic_store(&system->select_serial, serial, PORTABLE_RELEASE);
	portable_atomic_store(&system->prepare_serial, serial, PORTABLE_RELEASE);
}

/* The serial of the latest retired slot not closed yet (0: none). */
uint64_t
text_retired_serial(
	const struct text_system *system)
{
	const struct text_face *face;
	uint64_t latest;
	int index;

	/* The latest of the open web faces' retirements. */
	latest = 0U;
	for (index = TEXT_FACE_WEB; index < TEXT_FACE_WEB + system->web_count; index++) {
		face = &system->faces[index];
		if (face->open && face->retired > latest)
			latest = face->retired;
	}

	/* Succeeded: the serial, or none. */
	return latest;
}

/*
 * Closes the retired web face slots whose serial is at most safe (the oldest
 * select serial a layout still left was prepared under): their files are
 * released and the cached glyphs forgotten, as a slot is used again for
 * another face.
 */
void
text_close_retired(
	struct text_system *system,
	uint64_t safe)
{
	struct text_face *face;
	int index;
	int top;
	int closed;

	/* Each retired slot no layout names. */
	closed = 0;
	top = 0;
	for (index = TEXT_FACE_WEB; index < TEXT_FACE_WEB + system->web_count; index++) {
		face = &system->faces[index];
		if (face->open && face->retired != 0U && face->retired <= safe) {
			truetype_close(face->face);
			text_bytes_release(face->bytes);
			if (face->script)
				system->script_web_count--;
			if (face->extra)
				system->weight_count--;
			memset(face, 0, sizeof(*face));
			closed = 1;
			continue;
		}
		if (face->open || face->bytes != NULL)
			top = index - TEXT_FACE_WEB + 1;
	}

	/* Nothing went. */
	if (!closed)
		return;
	system->web_count = top;

	/* The glyphs of the closed faces go, and fonts are picked anew. */
	font_cache_clear(system);
	portable_atomic_store(&system->select_serial, font_generation_next(), PORTABLE_RELEASE);
}

/* The size of the font file a declared face's open slot holds (0: it has none). */
size_t
text_face_file_size(
	const struct text_system *system,
	int entry)
{
	const struct text_face *face;
	int index;

	/* A face that is not declared, or never opened. */
	if (entry < 0 || entry >= system->family_count)
		return 0U;
	index = system->families[entry].face;
	if (index < TEXT_FACE_WEB || index >= TEXT_FACES)
		return 0U;
	face = &system->faces[index];
	if (!face->open || face->bytes == NULL)
		return 0U;

	/* Succeeded: the bytes of the file. */
	return face->bytes->data.length;
}

/* Whether an open member draws with a web face slot: its own, or one of another weight of its file and measures. */
static int
font_slot_used(
	const struct text_system *system,
	int slot)
{
	const struct text_family *member;
	const struct text_face *face;
	struct text_adjust mine;
	struct text_adjust other;
	int entry;

	face = &system->faces[slot];
	for (entry = 0; entry < system->family_count; entry++) {
		member = &system->families[entry];
		if (member->state != TEXT_DECLARED_LOADED)
			continue;
		if (member->face == slot)
			return 1;
		if (system->faces[member->face].bytes != face->bytes)
			continue;

		/* The same measures, whatever the instance. */
		mine = system->faces[member->face].adjust;
		other = face->adjust;
		mine.weight = 0.0f;
		other.weight = 0.0f;
		memset(&mine.axes, 0, sizeof(mine.axes));
		memset(&other.axes, 0, sizeof(other.axes));
		if (memcmp(&mine, &other, sizeof(mine)) == 0)
			return 1;
	}

	/* None draws with it. */
	return 0;
}

/*
 * Takes a wanted face for the page to fetch: reports 1 and marks it as
 * being loaded when it was wanted, 0 otherwise.
 */
int
text_take_wanted(
	struct text_system *system,
	int entry)
{
	struct text_family *member;

	/* Only a wanted face. */
	if (entry < 0 || entry >= system->family_count)
		return 0;
	member = &system->families[entry];
	if (member->state != TEXT_DECLARED_WANTED)
		return 0;

	/* The page has it from now on. */
	member->state = TEXT_DECLARED_LOADING;
	system->wanted--;
	return 1;
}

/*
 * Says whether the text a declared face would draw is hidden while the
 * face is wanted or loading (the block period of its font-display).  The
 * glyphs are the same either way: only the painting asks.  Reports
 * whether a display list made before may now draw differently: one that
 * starts hiding may hide what was drawn, and one that stops shows only
 * what a list drew as nothing because of it.
 */
int
text_hide_face(
	struct text_system *system,
	int entry,
	int hidden)
{
	struct text_family *member;
	int drawn;

	/* A face that is not declared, or that stays as it was, changes nothing. */
	if (entry < 0 || entry >= system->family_count)
		return 0;
	member = &system->families[entry];
	if (member->hidden == hidden)
		return 0;
	member->hidden = hidden;
	if (hidden)
		return 1;

	/* Stopped hiding: the text drawn as nothing shows (and none is hidden by it from now on). */
	drawn = member->drawn_hidden;
	member->drawn_hidden = 0;
	return drawn;
}

/*
 * Tells whether a glyph is drawn as nothing for now: the declared face its
 * character waits for is wanted or loading and hides its text meanwhile.
 * The glyph keeps the width it is measured with.  The face notes that its
 * text was drawn so (text_hide_face).
 */
int
text_glyph_hidden(
	struct text_system *system,
	const struct text_glyph *glyph)
{
	struct text_family *member;

	/* Only a character that waits for a declared face. */
	if (glyph->waiting <= 0 || glyph->waiting > system->family_count)
		return 0;
	member = &system->families[glyph->waiting - 1];
	if (!member->hidden || (member->state != TEXT_DECLARED_WANTED && member->state != TEXT_DECLARED_LOADING))
		return 0;
	member->drawn_hidden = 1;
	return 1;
}

/*
 * Picks the composites a font draws from for the families of a font-family
 * list, a weight and a style: for each family, the composite CSS font
 * matching picks in short (font_family_composite), in the order of the
 * list (a family named again keeps its first place).  A generic family
 * (NULL in the list), and one of no declared face that the system has a face
 * for (family_drawn), has the default face in its place: what the families
 * before it lack is drawn from the default face before the families after
 * it are asked (one that ends the list is left out: the default face is
 * next anyway).  The font draws a character from the first of them that
 * has it, then from its default face.  A composite is drawn bold when a
 * bold weight is asked of it and it is lighter than bold.  Reports whether
 * a family has a composite.
 *
 * The font's face becomes the first available face: the first member, from
 * the last declared back, that covers U+0020 and has not failed, of the
 * first composite that has one; when it is not open yet it is made wanted
 * and the face the caller selected (text_select_font, which must come
 * first) stays.  It stays too when a generic family comes before them.
 * A shared system is used under its lock (picking may open a face, which
 * the owner's callback may do at once).  *serial (when serial is not NULL)
 * is the system's select_serial the pick was made under, read under the
 * same lock: the pick holds while the system's select_serial is that one,
 * whatever another thread opens after.
 */
int
text_select_families(
	struct text_system *system,
	uint32_t scope,
	const void *const *families,
	size_t family_count,
	const uint16_t *palettes,
	int weight,
	int italic,
	const struct text_variation *variation,
	struct text_font *font,
	uint64_t *serial)
{
	int picked;

	font_lock(system);
	picked = font_select_families(system, scope, families, family_count, palettes, weight, italic, variation, font);
	if (serial != NULL)
		*serial = portable_atomic_load(&system->select_serial, PORTABLE_ACQUIRE);
	font_unlock(system);
	return picked;
}

/* Picks the composites of a font for text_select_families, with the system's lock held when it is shared. */
static int
font_select_families(
	struct text_system *system,
	uint32_t scope,
	const void *const *families,
	size_t family_count,
	const uint16_t *palettes,
	int weight,
	int italic,
	const struct text_variation *variation,
	struct text_font *font)
{
	const struct text_composite *best;
	struct text_chain chain;
	float stretch;
	size_t index;
	int composite;
	int entry;
	int chosen;
	int waiting;
	int added;
	int drawn;

	/* The width asked, which picks among a family's composites before style and weight. */
	stretch = 100.0f;
	if (variation != NULL)
		stretch = variation->stretch;

	/* Each family's composite, once, in the order of the list. */
	memset(&chain, 0, sizeof(chain));
	for (index = 0; index < family_count && chain.count < TEXT_CHAIN_MAX; index++) {
		best = NULL;
		composite = TEXT_CHAIN_DEFAULT;
		if (families[index] != NULL) {
			best = font_family_composite(system, scope, families[index], stretch, weight, italic);
			drawn = 0;
			if (best == NULL && system->family_drawn != NULL)
				drawn = system->family_drawn(families[index]);
			if (best == NULL && !drawn)
				continue;
			if (best != NULL)
				composite = (int)(best - system->composites);
		}
		for (entry = 0; entry < chain.count; entry++) {
			if (chain.composites[entry] == composite)
				break;
		}
		if (entry < chain.count)
			continue;
		if (best != NULL && weight >= FONT_BOLD_WEIGHT && best->weight_max < FONT_BOLD_WEIGHT)
			chain.bold |= 1U << chain.count;
		chain.composites[chain.count] = composite;
		if (best != NULL)
			chain.weights[chain.count] = font_composite_weight(best, weight);
		if (best != NULL && palettes != NULL)
			chain.palettes[chain.count] = (int)palettes[index];
		chain.count++;
	}

	/* The default face is next after the chain anyway: a generic family at its end is left out (its place zero, as unused places are). */
	while (chain.count > 0 && chain.composites[chain.count - 1] == TEXT_CHAIN_DEFAULT) {
		chain.count--;
		chain.composites[chain.count] = 0;
		chain.palettes[chain.count] = 0;
	}

	/* No family has one: the font is the default face. */
	if (chain.count == 0)
		return 0;

	/* The first available face, from the first composite that has an open member for the space; a generic family before it keeps the default face. */
	chosen = 0;
	waiting = 0;
	for (entry = 0; entry < chain.count && !chosen; entry++) {
		if (chain.composites[entry] == TEXT_CHAIN_DEFAULT)
			break;
		chosen = font_first_available(system, &system->composites[chain.composites[entry]], chain.weights[entry], variation, font, &waiting);
	}

	/* What the style asks of the axes, after the faces it opened told whether an optical size counts. */
	chain.variation = font_variation_add(system, variation);

	/* The chain, the one the system has or a new one; without room, the font stays its default face. */
	added = font_chain_add(system, &chain);
	if (added < 0) {
		font->face = font->default_face;
		return 1;
	}
	font->composite = added + 1;
	return 1;
}

/*
 * Picks a family's composite for a width, a weight and a style, as CSS font
 * matching does in short: the nearest width first, then the composites of the
 * style asked for (or of the other style when the family has none), then the
 * weight nearest the one asked for (text_weight_distance).  A composite whose
 * every member failed is not the family's.  NULL when the family has none.
 */
static const struct text_composite *
font_family_composite(
	struct text_system *system,
	uint32_t scope,
	const void *family,
	float stretch,
	int weight,
	int italic)
{
	const struct text_composite *entry;
	const struct text_composite *best;
	struct text_fit fit;
	struct text_fit best_fit;
	int better;
	int index;

	/* The family's composites, the best fit first declared winning a tie. */
	best = NULL;
	memset(&best_fit, 0, sizeof(best_fit));
	for (index = 0; index < system->composite_count; index++) {
		entry = &system->composites[index];
		if (entry->scope != scope || entry->live == 0 || !font_family_is(system, entry->family, family))
			continue;
		text_fit_of(entry->stretch_min, entry->stretch_max, entry->italic, entry->weight_min, entry->weight_max, stretch, italic, weight, &fit);
		better = 1;
		if (best != NULL)
			better = text_fit_better(&fit, &best_fit);
		if (better) {
			best = entry;
			best_fit = fit;
		}
	}
	return best;
}

/*
 * Makes a composite's first open face the font's face: the last declared
 * member that has the space and is open.  When an earlier member is not open
 * yet and nothing is awaited yet, that member is made wanted and *waiting is
 * set so later composites are not fetched while it loads, while still allowing
 * an already-open later composite to supply fallback metrics.  Reports whether
 * an open face was chosen.
 */
static int
font_first_available(
	struct text_system *system,
	const struct text_composite *composite,
	int weight,
	const struct text_variation *variation,
	struct text_font *font,
	int *waiting)
{
	struct text_family *member;
	int index;

	/* From the member declared last back. */
	index = composite->last;
	while (index >= 0) {
		member = &system->families[index];
		index = member->previous;
		if (member->state == TEXT_DECLARED_FAILED)
			continue;
		if (!font_range_contains(member, 0x20U))
			continue;

		/* An open member gives the font's face; an unloaded one is wanted only when no earlier member is awaited. */
		if (member->state == TEXT_DECLARED_LOADED) {
			font->face = font_member_face(system, member, weight, variation);
			member->used = 1;
			return 1;
		}
		if (*waiting == 0) {
			font_want(system, (int)(member - system->families));
			*waiting = 1;
		}
	}

	/* No open member has the space. */
	return 0;
}

/*
 * Finds a chain in the system's table, or adds it: its number, or -1 when
 * the table is full or cannot grow.
 */
static int
font_chain_add(
	struct text_system *system,
	const struct text_chain *chain)
{
	struct text_chain *chains;
	int capacity;
	int index;

	/* The same chain (the unused places are zero in both). */
	for (index = 0; index < system->chain_count; index++) {
		if (memcmp(&system->chains[index], chain, sizeof(*chain)) == 0)
			return index;
	}

	/* A new one, in a table that grows by doubling. */
	if (system->chain_count >= TEXT_DECLARED_MAX)
		return -1;
	if (system->chain_count >= system->chain_capacity) {
		capacity = system->chain_capacity * 2;
		if (capacity == 0)
			capacity = 8;
		chains = realloc(system->chains, (size_t)capacity * sizeof(*chains));
		if (chains == NULL)
			return -1;
		system->chains = chains;
		system->chain_capacity = capacity;
	}
	system->chains[system->chain_count] = *chain;
	system->chain_count++;
	return system->chain_count - 1;
}

/* Tells whether a composite's family key is the family asked for (the same key, or one the owner says names it). */
static int
font_family_is(
	const struct text_system *system,
	const void *key,
	const void *family)
{
	if (key == family)
		return 1;
	if (system->family_same == NULL)
		return 0;
	return system->family_same(key, family);
}

/* Makes a declared face wanted when nothing has asked for it yet. */
static void
font_want(
	struct text_system *system,
	int entry)
{
	struct text_family *member;

	member = &system->families[entry];
	if (member->state != TEXT_DECLARED_UNLOADED)
		return;
	member->state = TEXT_DECLARED_WANTED;
	system->wanted++;
	system->unloaded--;

	/* Its owner may open it at once (a file it keeps). */
	if (system->face_wanted != NULL)
		system->face_wanted(system->owner, entry);
}

/*
 * Asks for the declared faces the characters of a text need, as measuring
 * the text with the font would (font_find): for each character, the members
 * of the font's composites that cover it are made wanted, the last declared
 * first, up to the one that is open and has its glyph or is awaited.  The
 * layout does it once for the text of a tree, in the order of the tree,
 * before threads measure, so that the order the faces are wanted (and opened,
 * when the owner opens them at once) does not depend on theirs; the faces a
 * variable font opens at the text's weight open in that order too.  Nothing
 * is asked when the font has no composites, or when every declared face has
 * been and no composite of its chain takes more than one weight.
 * A shared system is used under its lock.
 *
 * A character asked for in the same chain from the same default face under
 * the same select_serial asks for nothing more (making a face wanted
 * changes nothing another character asks for, since a chain is followed past
 * every member that is not open): the system remembers the characters of the
 * Basic Multilingual Plane it asked for, and forgets them all when a face is
 * declared, opened or given up.
 */
void
text_want_faces(
	struct text_system *system,
	const struct text_font *font,
	const uint16_t *text,
	size_t length)
{
	struct text_want_seen *seen;
	uint32_t code_point;
	uint32_t before;
	uint32_t bit;
	size_t offset;
	size_t used;
	int varies;

	/* The font draws from no declared face, or nothing is left to ask for. */
	if (font->composite <= 0)
		return;
	font_lock(system);
	varies = 0;
	if (system->varying > 0 || system->variation_count > 0)
		varies = font_chain_varies(system, font);
	if (system->unloaded <= 0 && !varies) {
		font_unlock(system);
		return;
	}

	/* The characters asked for in the chain from the default face under the faces there are (NULL: they are not remembered). */
	seen = font_want_seen(system, font);

	/* Each character, but a run of the same one once, and one asked for before under the same faces not again. */
	before = UINT32_MAX;
	for (offset = 0; offset < length && (system->unloaded > 0 || varies); offset += used) {
		used = wb_utf16_decode(text + offset, length - offset, &code_point);
		if (code_point == before)
			continue;
		before = code_point;

		/* A tab, a line feed, a form feed or a carriage return is white space the lines make into spaces or breaks: no face draws it, so it asks for none. */
		if (code_point == 0x09U || code_point == 0x0aU || code_point == 0x0cU || code_point == 0x0dU)
			continue;
		bit = 0;
		if (seen != NULL && code_point < 0x10000U) {
			bit = 1U << (code_point & 31U);
			if ((seen->bits[code_point >> 5] & bit) != 0U)
				continue;
		}
		font_want_point(system, font, code_point);

		/* Remembered, unless asking opened a face (the owner may open one at once): then what was remembered is forgotten. */
		if (seen != NULL && portable_atomic_load(&system->select_serial, PORTABLE_ACQUIRE) != system->want_seen_serial) {
			seen = font_want_seen(system, font);
			continue;
		}
		if (bit != 0U)
			seen->bits[code_point >> 5] |= bit;
	}
	font_unlock(system);
}

/* Whether a composite of a font's chain takes more than one weight, so that its variable fonts may open faces. */
static int
font_chain_varies(
	const struct text_system *system,
	const struct text_font *font)
{
	const struct text_composite *composite;
	const struct text_chain *chain;
	int entry;

	/* A font without a chain draws from no composite. */
	if (font->composite <= 0 || font->composite - 1 >= system->chain_count)
		return 0;

	/* A chain that asks something of the axes may open faces. */
	chain = &system->chains[font->composite - 1];
	if (chain->variation != 0)
		return 1;

	/* Each composite of the chain, not the generic families' places. */
	for (entry = 0; entry < chain->count; entry++) {
		if (chain->composites[entry] == TEXT_CHAIN_DEFAULT)
			continue;
		composite = &system->composites[chain->composites[entry]];
		if (composite->any_auto || composite->weight_max > composite->weight_min)
			return 1;
	}

	/* Every composite keeps one weight. */
	return 0;
}

/*
 * Finds what text_want_faces remembers asking for in a font's chain from its
 * default face, forgetting everything remembered under other faces first,
 * and the chain remembered longest when there is no more room; NULL when
 * memory for a new one is lacking.
 */
static struct text_want_seen *
font_want_seen(
	struct text_system *system,
	const struct text_font *font)
{
	struct text_want_seen *seen;
	uint64_t serial;
	int index;

	/* Under other faces: nothing is remembered. */
	serial = portable_atomic_load(&system->select_serial, PORTABLE_ACQUIRE);
	if (system->want_seen_serial != serial) {
		for (index = 0; index < system->want_seen_count; index++)
			memset(system->want_seen[index]->bits, 0, sizeof(system->want_seen[index]->bits));
		system->want_seen_serial = serial;
	}

	/* The chain's and the default face's, or a new one while there is room. */
	for (index = 0; index < system->want_seen_count; index++) {
		seen = system->want_seen[index];
		if (seen->composite == font->composite && seen->default_face == font->default_face)
			return seen;
	}
	if (system->want_seen_count >= TEXT_WANT_SEEN) {
		/* The oldest gives its place: the others move down and it is remembered last. */
		seen = system->want_seen[0];
		memmove(&system->want_seen[0], &system->want_seen[1], (TEXT_WANT_SEEN - 1) * sizeof(system->want_seen[0]));
		memset(seen->bits, 0, sizeof(seen->bits));
		seen->composite = font->composite;
		seen->default_face = font->default_face;
		system->want_seen[TEXT_WANT_SEEN - 1] = seen;
		return seen;
	}
	seen = calloc(1, sizeof(*seen));
	if (seen == NULL)
		return NULL;
	seen->composite = font->composite;
	seen->default_face = font->default_face;
	system->want_seen[system->want_seen_count] = seen;
	system->want_seen_count++;
	return seen;
}

/* Asks for the declared faces a code point needs in a font's chain, as font_find does before it looks at the default and fallback faces. */
static void
font_want_point(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point)
{
	const struct text_chain *chain;
	struct text_variation variation;
	unsigned index;
	unsigned emoji;
	int presentation;
	int face_index;
	int waiting;
	int entry;

	/* A font without a chain, and a character drawn as nothing, look at no member. */
	if (font->composite <= 0 || font->composite - 1 >= system->chain_count || text_ignorable(code_point))
		return;

	/* The emoji font's glyph of an emoji's picture, which a generic family's place gives way to. */
	emoji = 0;
	presentation = text_emoji_default(code_point);
	if (presentation)
		emoji = font_emoji_index(system, code_point);

	/* The composites in order, up to the one that has the character or whose member is awaited for it. */
	chain = &system->chains[font->composite - 1];
	font_variation_of(system, chain->variation, &variation);
	waiting = 0;
	for (entry = 0; entry < chain->count; entry++) {
		if (chain->composites[entry] == TEXT_CHAIN_DEFAULT) {
			if (emoji != 0U)
				continue;
			index = font_face_find(system, font->default_face, code_point, &face_index);
			if (index != 0)
				return;
			continue;
		}
		index = font_composite_find(system, chain->composites[entry], chain->weights[entry], &variation, code_point, &face_index, &waiting);
		if (index != 0 || waiting != 0)
			return;
	}
}

/* Tells whether a declared face covers a code point by its unicode-range (one without ranges covers all). */
static int
font_range_contains(
	const struct text_family *family,
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* No ranges: every code point. */
	if (family->range_count == 0)
		return 1;

	/* The ranges are sorted and apart: a binary search for the one that may hold it. */
	low = 0;
	high = family->range_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < family->ranges[middle].first) {
			high = middle;
		} else if (code_point > family->ranges[middle].last) {
			low = middle + 1U;
		} else {
			return 1;
		}
	}
	return 0;
}

/*
 * Reports the overrides of an open face, for another text system to open the
 * face with (text_system_use_face); all zero for a face that is not open.
 */
void
text_face_adjust(
	const struct text_system *system,
	int face,
	struct text_adjust *adjust)
{
	/* A face that is not open has none. */
	memset(adjust, 0, sizeof(*adjust));
	if (face < 0 || face >= TEXT_FACES || !system->faces[face].open)
		return;
	*adjust = system->faces[face].adjust;
}

/*
 * Reports the size a face's glyphs of a font are measured and drawn at: the
 * font's size scaled by the face's size-adjust, or, with a size adjustment,
 * the size that makes the face's metric the adjustment's share of the font's
 * size; no larger than the largest size the rasterizer draws.  A face that is
 * not open has the font's.
 */
float
text_face_size(
	const struct text_system *system,
	int face,
	const struct text_font *font)
{
	float size;
	float aspect;
	int open;

	/* A face that is not open is at the font's size. */
	if (face < 0 || face >= TEXT_FACES)
		return font->size;
	open = text_face_open(system, face);
	if (!open)
		return font->size;

	/* The adjustment takes the place of size-adjust; without it a face that scales nothing is at the font's size. */
	if (font->font_adjust_metric != TEXT_FONT_ADJUST_NONE) {
		aspect = text_face_aspect(system, face, font->font_adjust_metric);
		size = font->size * font->font_adjust / aspect;
	} else if (system->faces[face].adjust.size == 1.0f) {
		return font->size;
	} else {
		size = font->size * system->faces[face].adjust.size;
	}

	/* Within the raster's bound; a font larger than that bound is drawn enlarged, so its size is not cut. */
	if (font->size <= (float)FONT_PIXELS_MAX && size > (float)FONT_PIXELS_MAX)
		size = (float)FONT_PIXELS_MAX;
	return size;
}

/*
 * Reports a face's ratio of a metric (text_font_adjust) to its em, always above 0.  A face's ratios are measured once
 * for its file; a face that is not open has the ratio that stands where none can be measured.
 */
float
text_face_aspect(
	const struct text_system *system,
	int face_index,
	int metric)
{
	struct text_face *face;
	int locked;
	int open;

	/* A metric that is none of them, and a face with no file, have the stand-in of an x-height. */
	if (metric <= TEXT_FONT_ADJUST_NONE || metric > TEXT_FONT_ADJUSTS || face_index < 0 || face_index >= TEXT_FACES)
		return 0.5f;
	open = text_face_open(system, face_index);
	if (!open || system->faces[face_index].bytes == NULL) {
		if (metric == TEXT_FONT_ADJUST_IC_WIDTH || metric == TEXT_FONT_ADJUST_IC_HEIGHT)
			return 1.0f;
		return 0.5f;
	}

	/*
	 * The ratios are a record of the face kept in the system, filled once per file under a lock and published with the
	 * file they are of (a thread that sees that finds them).  The lock cannot be had only before the program gave its
	 * threads or when it could not be made; a shared system made sure it could be (text_system_share).
	 */
	face = (struct text_face *)&system->faces[face_index];
	locked = 0;
	if (portable_atomic_load(&face->aspect_bytes, PORTABLE_ACQUIRE) != face->bytes) {
		if (wb_static_mutex_lock(&font_upright_lock) == 0)
			locked = 1;
		assert(locked || !system->shared);
	}
	if (portable_atomic_load(&face->aspect_bytes, PORTABLE_ACQUIRE) != face->bytes) {
		font_measure_aspects(face);
		portable_atomic_store(&face->aspect_bytes, face->bytes, PORTABLE_RELEASE);
	}
	if (locked)
		wb_static_mutex_unlock(&font_upright_lock);

	/* Succeeded: the ratio. */
	return face->aspects[metric - 1];
}

/*
 * Holds the bytes a face of a text system was opened on (NULL when the
 * face is not open), for another text system to open the same face on
 * (text_system_use_face) or a committed frame to keep.
 */
struct text_bytes *
text_face_bytes(
	const struct text_system *system,
	int face)
{
	struct text_bytes *bytes;

	/* A face that is not open has no bytes. */
	if (face < 0 || face >= TEXT_FACES || !system->faces[face].open)
		return NULL;
	bytes = system->faces[face].bytes;
	if (bytes == NULL)
		return NULL;

	/* One hold more. */
	portable_atomic_fetch_add(&bytes->refs, 1U, PORTABLE_RELAXED);
	return bytes;
}

/* Lets go of a hold on a font file's bytes (NULL is nothing); the last frees them. */
void
text_bytes_release(
	struct text_bytes *bytes)
{
	unsigned refs;

	/* Nothing held. */
	if (bytes == NULL)
		return;

	/* One hold less; others still hold them. */
	refs = portable_atomic_sub_fetch(&bytes->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The last: the file goes. */
	wb_stats_memory_add(WB_MEMORY_FONT, -(int64_t)bytes->counted);
	if (bytes->mapped) {
		wb_os_file_unmap(bytes->data.data, bytes->data.length);
	} else {
		wb_buffer_release(&bytes->data);
	}
	free(bytes->kern);
	free(bytes);
}

/*
 * Makes a face of a text system the one opened on bytes another system's
 * face holds (text_face_bytes; NULL closes the face), so that a drawing
 * thread draws a page's web fonts with faces of its own.  When an open face
 * changes the glyphs cached so far are forgotten (their bitmaps freed) and
 * *changed is set; a face opened where there was none keeps them, since no
 * glyph was looked up in it.  Reports 0, or an error (the face is then
 * closed).
 */
int
text_system_use_face(
	struct text_system *system,
	int face,
	struct text_bytes *bytes,
	const struct text_adjust *adjust,
	int *changed)
{
	struct text_face *slot;
	int same;
	int error;
	const unsigned char *table;
	size_t length;

	/* The face it is already. */
	*changed = 0;
	if (face < 0 || face >= TEXT_FACES)
		return EINVAL;
	slot = &system->faces[face];
	same = slot->bytes == bytes && (bytes == NULL || slot->open);
	if (same && bytes != NULL)
		same = memcmp(&slot->adjust, adjust, sizeof(*adjust)) == 0;
	if (same)
		return 0;

	/*
	 * The old face goes, and every glyph cached (the old face's among them).
	 * A place that had no face holds no glyph: an item names a web face only
	 * while the drawing has its file.
	 */
	if (slot->open || slot->bytes != NULL) {
		*changed = 1;
		font_cache_clear(system);
	}
	if (slot->open)
		truetype_close(slot->face);
	text_bytes_release(slot->bytes);
	memset(slot, 0, sizeof(*slot));

	/* No face from now on. */
	if (bytes == NULL)
		return 0;

	/* The face on the same bytes, held. */
	error = truetype_open(bytes->data.data, bytes->data.length, 0, &slot->face);
	if (error != 0)
		return error;

	/* A variable font's face takes the other system's instance. */
	error = font_set_axes(slot->face, adjust);
	if (error != 0) {
		truetype_close(slot->face);
		slot->face = NULL;
		return error;
	}
	portable_atomic_fetch_add(&bytes->refs, 1U, PORTABLE_RELAXED);
	slot->bytes = bytes;
	slot->adjust = *adjust;
	table = text_font_table(&bytes->data, "fvar", 16U, &length);
	slot->varies = table != NULL;
	text_layers_read(&bytes->data, &slot->layers);
	slot->open = 1;

	/* Succeeded: the face is the other system's, its glyphs drawn anew. */
	return 0;
}

/*
 * Forgets every cached glyph when they hold more than limit bytes (their
 * bitmaps are freed: a caller must hold none of them, and a renderer that
 * keeps places of glyph bitmaps starts over when generation changes).
 * Reports 1 when it forgot them, 0 otherwise.
 */
int
text_system_trim(
	struct text_system *system,
	size_t limit)
{
	/* Under the limit: nothing is forgotten and the generation stays. */
	if (system->cache_bytes <= limit)
		return 0;

	/* Over it: all of them go, counted. */
	font_cache_clear(system);
	wb_stats_add(WB_STAT_FONT_FLUSHES_COUNT, 1);

	/* Succeeded: the cache is empty. */
	return 1;
}

/*
 * Makes a text system shared between threads (on) or the use of one thread
 * again (off).  A shared system takes its lock for what only one thread may
 * do at a time (text_glyph on a glyph the thread's cache lacks,
 * text_glyph_cached, text_select_families, text_glyph_outline; opening the
 * faces they need follows).  The call is made while no other thread uses the
 * system.  Returns the error of making the lock (the system is then not
 * shared).
 */
int
text_system_share(
	struct text_system *system,
	int on)
{
	int error;

	/* Not shared again. */
	if (!on) {
		system->shared = 0;
		return 0;
	}

	/* The locks that read a face's tables once must be had while it is shared (the threads exist, so only a failure to make one keeps it). */
	error = text_ligature_lock_make();
	if (error != 0)
		return error;
	error = wb_static_mutex_lock(&font_upright_lock);
	if (error != 0)
		return error;
	wb_static_mutex_unlock(&font_upright_lock);

	/* The lock is made once, with the first sharing. */
	if (!system->lock_ready) {
		error = wb_mutex_init(&system->lock);
		if (error != 0)
			return error;
		system->lock_ready = 1;
	}

	/* Succeeded: the threads may use the system. */
	system->shared = 1;
	return 0;
}

/* Takes the lock of a shared system (one that is not shared has none to take). */
static void
font_lock(
	struct text_system *system)
{
	if (system->shared)
		wb_mutex_lock(&system->lock);
}

/* Gives the lock of a shared system back. */
static void
font_unlock(
	struct text_system *system)
{
	if (system->shared)
		wb_mutex_unlock(&system->lock);
}

/* Forgets what a thread's cache of glyphs holds (its owner does it when a build starts; text_glyph does when the system's glyphs are another's). */
void
text_glyph_l1_clear(
	struct text_glyph_l1 *l1)
{
	memset(l1, 0, sizeof(*l1));
}

/*
 * Makes a cache of glyphs the calling thread's, which text_glyph looks in
 * (NULL: the thread has none), and reports the thread's cache before, to be
 * put back when the thread is done.
 */
struct text_glyph_l1 *
text_glyph_l1_enter(
	struct text_glyph_l1 *l1)
{
	struct text_glyph_l1 *before;

	before = font_l1_current;
	font_l1_current = l1;
	return before;
}

/* The place of a thread's cache of glyphs a key and an outline's width go to. */
static size_t
font_l1_index(
	uint64_t key,
	struct text_look look)
{
	/* The key's bits mixed with the look's (no colour adds nothing). */
	key += look.outline * 0xff51afd7ed558ccdULL;
	key += (uint64_t)look.ink * 0x9e3779b1ULL;
	key += (uint64_t)look.palette * 0xc2b2ae3d27d4eb4fULL;
	return (size_t)((key * 0x9e3779b97f4a7c15ULL) >> 32) & (TEXT_GLYPH_L1_SLOTS - 1U);
}

/* Reports how many faces are declared (the layout asks while a thread may declare more). */
int
text_family_count(
	const struct text_system *system)
{
	return portable_atomic_load(&system->family_count, PORTABLE_ACQUIRE);
}

/* Whether a web face with an optical size axis was ever opened, so that a style's optical size picks a face. */
int
text_optical_sizes(
	const struct text_system *system)
{
	return portable_atomic_load(&system->optical_sizes, PORTABLE_ACQUIRE);
}

/* Gives an axis a value in a list kept by tag, the latest value of a tag counting; a tag past the list's room is left out. */
void
text_axes_put(
	struct text_axes *axes,
	uint32_t tag,
	float value)
{
	font_axis_put(axes->axis, &axes->count, TEXT_AXES, tag, value);
}

/*
 * Finds what a style asks of the axes in the system's table, or adds it: its
 * number plus one, or 0 when it asks nothing (or the table cannot grow, and
 * the faces stay at their rules' instances).  An optical size asks nothing
 * until a font with that axis was opened.
 */
static int
font_variation_add(
	struct text_system *system,
	const struct text_variation *variation)
{
	struct text_variation kept;
	struct text_variation *variations;
	int capacity;
	int index;
	int differs;

	/* Nothing asked. */
	if (variation == NULL)
		return 0;
	kept = *variation;
	if (!system->optical_sizes)
		kept.optical = 0.0f;
	if (kept.stretch == 100.0f && kept.optical == 0.0f && kept.settings.count == 0)
		return 0;

	/* The same one (the unused places are zero in both). */
	for (index = 0; index < system->variation_count; index++) {
		differs = memcmp(&system->variations[index], &kept, sizeof(kept));
		if (differs == 0)
			return index + 1;
	}

	/* A new one, in a table that grows by doubling. */
	if (system->variation_count >= TEXT_DECLARED_MAX)
		return 0;
	if (system->variation_count >= system->variation_capacity) {
		capacity = system->variation_capacity * 2;
		if (capacity == 0)
			capacity = 8;
		variations = realloc(system->variations, (size_t)capacity * sizeof(*variations));
		if (variations == NULL)
			return 0;
		system->variations = variations;
		system->variation_capacity = capacity;
	}
	system->variations[system->variation_count] = kept;
	system->variation_count++;
	return system->variation_count;
}

/* Copies what a chain's variation number asks of the axes: the defaults for none. */
static void
font_variation_of(
	const struct text_system *system,
	int number,
	struct text_variation *variation)
{
	/* The defaults: the normal width, no optical size and no settings. */
	memset(variation, 0, sizeof(*variation));
	variation->stretch = 100.0f;
	if (number <= 0 || number > system->variation_count)
		return;
	*variation = system->variations[number - 1];
}

/* Reports the number the picks of text_select_families hold under: another when what they pick may change. */
uint64_t
text_select_serial(
	const struct text_system *system)
{
	return portable_atomic_load(&system->select_serial, PORTABLE_ACQUIRE);
}

/* Reports the serial under which reused boxes need no font re-preparation (advances on declare, auto-weight, or fail). */
uint64_t
text_prepare_serial(
	const struct text_system *system)
{
	return portable_atomic_load(&system->prepare_serial, PORTABLE_ACQUIRE);
}

/* Tells whether a face of the system is open (another thread may be opening it). */
int
text_face_open(
	const struct text_system *system,
	int face)
{
	if (face < 0 || face >= TEXT_FACES)
		return 0;
	return portable_atomic_load(&system->faces[face].open, PORTABLE_ACQUIRE);
}

/*
 * Measures how far a face that covers the weights weight_min to weight_max
 * is from a weight asked for, the way CSS prefers: none inside its range;
 * for a weight from 400 to 500, the heavier faces up to 500, then the lighter
 * ones, then those past 500; for a lighter weight, lighter faces before
 * heavier ones; for a heavier weight, heavier faces before lighter ones.
 */
int
text_weight_distance(
	int weight_min,
	int weight_max,
	int weight)
{
	/* A face covering the weight fits exactly. */
	if (weight >= weight_min && weight <= weight_max)
		return 0;

	/* A heavier face: near a weight past 500 and, up to 500, a weight from 400; after every lighter one otherwise. */
	if (weight_min > weight) {
		if (weight > 500 || (weight >= 400 && weight_min <= 500))
			return weight_min - weight;
		return 2000 + weight_min - weight;
	}

	/* A lighter face comes between the two. */
	return 1000 + weight - weight_max;
}

/*
 * Measures how a face whose rule covers the widths stretch_min to stretch_max
 * (both 0: normal), is italic or not, and covers the weights weight_min to
 * weight_max, fits a style of a width, style and weight.  A width within the
 * range fits exactly; else, up to 100%, narrower faces come before wider ones,
 * and past 100% wider ones before narrower ones, each the nearer first.
 */
void
text_fit_of(
	float stretch_min,
	float stretch_max,
	int italic,
	int weight_min,
	int weight_max,
	float stretch,
	int italic_asked,
	int weight,
	struct text_fit *fit)
{
	/* A face without widths is of the normal one. */
	if (stretch_min <= 0.0f) {
		stretch_min = 100.0f;
		stretch_max = 100.0f;
	}

	/* The width: the distance on the side looked at first, or past it on the other side. */
	fit->width = 0.0;
	if (stretch > stretch_max && stretch <= 100.0f)
		fit->width = (double)(stretch - stretch_max);
	else if (stretch > stretch_max)
		fit->width = FONT_WIDTH_OTHER_SIDE + (double)(stretch - stretch_max);
	else if (stretch < stretch_min && stretch > 100.0f)
		fit->width = (double)(stretch_min - stretch);
	else if (stretch < stretch_min)
		fit->width = FONT_WIDTH_OTHER_SIDE + (double)(stretch_min - stretch);

	/* The style, then the weight. */
	fit->style = italic != italic_asked;
	fit->weight = text_weight_distance(weight_min, weight_max, weight);
}

/* Tells whether a face fits strictly better than the best so far: by the width, then the style, then the weight. */
int
text_fit_better(
	const struct text_fit *fit,
	const struct text_fit *best)
{
	/* The width decides first. */
	if (fit->width != best->width)
		return fit->width < best->width;

	/* Then the style. */
	if (fit->style != best->style)
		return fit->style < best->style;

	/* Then the weight. */
	return fit->weight < best->weight;
}

/*
 * Reports a font's ascent, descent and line height in pixels.
 */
int
text_font_metrics(
	struct text_system *system,
	const struct text_font *font,
	struct text_metrics *metrics)
{
	struct truetype_design_metrics design;
	struct text_face *face;
	float size;
	float scale;
	int line_gap;
	int error;

	/* The face's design measures. */
	face = &system->faces[font->face];
	error = truetype_design_metrics(face->face, &design);
	if (error != 0)
		return error;
	if (design.units_per_em == 0)
		return EINVAL;
	font_typo_metrics(face, &design);

	/*
	 * Scales each to the fractional size and rounds each to whole pixels, the
	 * way Chromium's font code does, so lines are as tall as in Chromium.
	 */
	size = text_face_size(system, font->face, font);
	scale = size / (float)design.units_per_em;
	metrics->ascent = (int)((float)design.ascent * scale + 0.5f);
	metrics->descent = (int)((float)(-design.descent) * scale + 0.5f);
	line_gap = (int)((float)design.line_gap * scale + 0.5f);

	/* An @font-face override is a share of the size, in place of the face's own measure. */
	if (face->adjust.ascent >= 0.0f)
		metrics->ascent = (int)(face->adjust.ascent * size + 0.5f);
	if (face->adjust.descent >= 0.0f)
		metrics->descent = (int)(face->adjust.descent * size + 0.5f);
	if (face->adjust.line_gap >= 0.0f)
		line_gap = (int)(face->adjust.line_gap * size + 0.5f);
	metrics->line_height = metrics->ascent + metrics->descent + line_gap;

	/* Succeeded: the measures are filled. */
	return 0;
}

/*
 * Takes the OS/2 table's typographic ascent, descent and line gap in place
 * of the hhea table's when the OS/2 table asks for them (bit 7 of
 * fsSelection, USE_TYPO_METRICS), as Chromium's font code does, and when
 * the hhea table's ascent and descent are both zero, which would leave the
 * lines without any height.  The hhea values stay when the face has no whole
 * OS/2 table or its typographic ascent is not above its descent.
 */
static void
font_typo_metrics(
	const struct text_face *face,
	struct truetype_design_metrics *design)
{
	const unsigned char *os2;
	unsigned selection;
	int ascent;
	int descent;

	/* The OS/2 table, as long as its first version's (78 bytes). */
	if (face->bytes == NULL)
		return;
	os2 = font_table(&face->bytes->data, "OS/2", 78U);
	if (os2 == NULL)
		return;

	/* fsSelection, sTypoAscender and sTypoDescender (big-endian). */
	selection = ((unsigned)os2[62] << 8) | (unsigned)os2[63];
	ascent = (int)(int16_t)(((unsigned)os2[68] << 8) | (unsigned)os2[69]);
	descent = (int)(int16_t)(((unsigned)os2[70] << 8) | (unsigned)os2[71]);
	if ((selection & 0x80U) == 0 && (design->ascent != 0 || design->descent != 0))
		return;
	if (ascent - descent <= 0)
		return;

	/* The typographic measures, with sTypoLineGap. */
	design->ascent = ascent;
	design->descent = descent;
	design->line_gap = (int)(int16_t)(((unsigned)os2[72] << 8) | (unsigned)os2[73]);
}

/*
 * Reports a font's average and largest character widths in pixels, as
 * Chromium's font code takes them: the OS/2 table's xAvgCharWidth and the
 * width of the head table's bounding box, scaled to the font's size, the
 * largest rounded.  A form control's natural width is measured with them.
 * Returns ENOENT when the face lacks either table.
 */
int
text_font_char_widths(
	struct text_system *system,
	const struct text_font *font,
	float *average,
	int *maximum)
{
	const unsigned char *head;
	const unsigned char *os2;
	struct text_face *face;
	unsigned units_per_em;
	float scale;
	int average_units;
	int x_min;
	int x_max;

	/* The two tables of the face's file. */
	face = &system->faces[font->face];
	if (face->bytes == NULL)
		return ENOENT;
	head = font_table(&face->bytes->data, "head", 44U);
	os2 = font_table(&face->bytes->data, "OS/2", 4U);
	if (head == NULL || os2 == NULL)
		return ENOENT;

	/* unitsPerEm and the bounding box's left and right from head, xAvgCharWidth from OS/2 (big-endian). */
	units_per_em = ((unsigned)head[18] << 8) | (unsigned)head[19];
	x_min = (int)(int16_t)(((unsigned)head[36] << 8) | (unsigned)head[37]);
	x_max = (int)(int16_t)(((unsigned)head[40] << 8) | (unsigned)head[41]);
	average_units = (int)(int16_t)(((unsigned)os2[2] << 8) | (unsigned)os2[3]);
	if (units_per_em == 0 || average_units <= 0)
		return ENOENT;

	/* Scaled to the size. */
	scale = text_face_size(system, font->face, font) / (float)units_per_em;
	*average = (float)average_units * scale;
	*maximum = (int)((float)(x_max - x_min) * scale + 0.5f);

	/* Succeeded: the widths are reported. */
	return 0;
}

/*
 * Reports a font's x-height in pixels, unrounded, as Chromium's font code
 * takes it: the OS/2 table's sxHeight scaled to the font's size.  Returns
 * ENOENT when the face lacks the tables or the OS/2 table is too old to
 * carry the value.
 */
int
text_font_x_height(
	struct text_system *system,
	const struct text_font *font,
	float *x_height)
{
	const unsigned char *head;
	const unsigned char *os2;
	struct text_face *face;
	unsigned units_per_em;
	unsigned version;
	int x_height_units;

	/* The two tables of the face's file. */
	face = &system->faces[font->face];
	if (face->bytes == NULL)
		return ENOENT;
	head = font_table(&face->bytes->data, "head", 44U);
	os2 = font_table(&face->bytes->data, "OS/2", 88U);
	if (head == NULL || os2 == NULL)
		return ENOENT;

	/* unitsPerEm from head, version and sxHeight from OS/2 (big-endian); version 2 is the first with sxHeight. */
	units_per_em = ((unsigned)head[18] << 8) | (unsigned)head[19];
	version = ((unsigned)os2[0] << 8) | (unsigned)os2[1];
	x_height_units = (int)(int16_t)(((unsigned)os2[86] << 8) | (unsigned)os2[87]);
	if (version < 2U || units_per_em == 0 || x_height_units <= 0)
		return ENOENT;

	/* Scaled to the size and left fractional. */
	*x_height = (float)x_height_units * text_face_size(system, font->face, font) / (float)units_per_em;

	/* Succeeded: the x-height is reported. */
	return 0;
}

/*
 * Reports the thickness of a font's underline in pixels, unrounded: the post
 * table's underlineThickness scaled to the font's size.  Returns ENOENT when
 * the face lacks the tables or gives no thickness.
 */
int
text_font_underline(
	struct text_system *system,
	const struct text_font *font,
	float *thickness)
{
	const unsigned char *head;
	const unsigned char *post;
	struct text_face *face;
	unsigned units_per_em;
	int thickness_units;

	/* The two tables of the face's file. */
	face = &system->faces[font->face];
	if (face->bytes == NULL)
		return ENOENT;
	head = font_table(&face->bytes->data, "head", 44U);
	post = font_table(&face->bytes->data, "post", 32U);
	if (head == NULL || post == NULL)
		return ENOENT;

	/* unitsPerEm from head and underlineThickness from post (big-endian). */
	units_per_em = ((unsigned)head[18] << 8) | (unsigned)head[19];
	thickness_units = (int)(int16_t)(((unsigned)post[10] << 8) | (unsigned)post[11]);
	if (units_per_em == 0 || thickness_units <= 0)
		return ENOENT;

	/* Scaled to the size and left fractional. */
	*thickness = (float)thickness_units * text_face_size(system, font->face, font) / (float)units_per_em;

	/* Succeeded: the thickness is reported. */
	return 0;
}

/*
 * Makes the system's mathematical font (Noto Sans Math) the font's face and
 * default face, opening it when it is first asked for.  A system without it
 * leaves the font as it is.
 */
void
text_select_math(
	struct text_system *system,
	struct text_font *font)
{
	int face;
	int open;

	/* The face of the mathematical script, which is also the fallback of its characters. */
	face = TEXT_FACE_SCRIPT + (int)TRUETYPE_SCRIPT_MATH - 1;
	font_lock(system);
	font_script_open(system, TRUETYPE_SCRIPT_MATH);
	font_unlock(system);
	open = portable_atomic_load(&system->faces[face].open, PORTABLE_ACQUIRE);
	if (!open)
		return;

	/* The characters it lacks are looked for where those of any face are. */
	font->face = face;
	font->default_face = face;
}

/*
 * Reads the MathConstants of the font face's MATH table: the script shares
 * and the raise of a root's index, and every value scaled to the font's size.
 * The bytes may be a page's web font, so every length is checked.  Returns
 * ENOENT when the face lacks the tables or they are too short.
 */
int
text_font_math(
	struct text_system *system,
	const struct text_font *font,
	struct text_math *math)
{
	const unsigned char *head;
	const unsigned char *table;
	const unsigned char *constants;
	const unsigned char *record;
	struct text_face *face;
	unsigned units_per_em;
	size_t length;
	size_t offset;
	float scale;
	int index;

	/* The head table and the MATH table of the face's file. */
	face = &system->faces[font->face];
	if (face->bytes == NULL)
		return ENOENT;
	head = font_table(&face->bytes->data, "head", 44U);
	table = text_font_table(&face->bytes->data, "MATH", 10U, &length);
	if (head == NULL || table == NULL)
		return ENOENT;

	/* MathConstants, 214 bytes from its offset in the MATH header. */
	units_per_em = ((unsigned)head[18] << 8) | (unsigned)head[19];
	offset = ((size_t)table[4] << 8) | (size_t)table[5];
	if (units_per_em == 0 || offset == 0 || offset + 214U > length)
		return ENOENT;
	constants = table + offset;

	/* The percentages, at the start and at the end (big-endian, signed). */
	math->script = (float)(int16_t)(((unsigned)constants[0] << 8) | (unsigned)constants[1]) / 100.0f;
	math->script_script = (float)(int16_t)(((unsigned)constants[2] << 8) | (unsigned)constants[3]) / 100.0f;
	math->raise = (float)(int16_t)(((unsigned)constants[212] << 8) | (unsigned)constants[213]) / 100.0f;

	/* The values: each record is a signed value in font units and the offset of a device table, which is not read. */
	scale = text_face_size(system, font->face, font) / (float)units_per_em;
	math->large = (float)(((unsigned)constants[6] << 8) | (unsigned)constants[7]) * scale;
	for (index = 0; index < TEXT_MATH_VALUES; index++) {
		record = constants + 8 + 4 * index;
		math->value[index] = (float)(int16_t)(((unsigned)record[0] << 8) | (unsigned)record[1]) * scale;
	}

	/* Succeeded: the constants are read. */
	return 0;
}

/*
 * Gives the mirror image a character is shown by in text read from the right
 * (brackets, comparisons and set relations of Unicode's Bidi_Mirrored), or the
 * character itself.
 */
uint32_t
text_mirrored(
	uint32_t code_point)
{
	/* The pairs, each character followed by its mirror image; the table is read and never written. */
	static const uint32_t pairs[] = {
		0x0028U, 0x0029U, 0x003cU, 0x003eU, 0x005bU, 0x005dU, 0x007bU, 0x007dU,
		0x00abU, 0x00bbU, 0x2039U, 0x203aU, 0x2045U, 0x2046U, 0x207dU, 0x207eU,
		0x208dU, 0x208eU, 0x2208U, 0x220bU, 0x2209U, 0x220cU, 0x2264U, 0x2265U,
		0x226aU, 0x226bU, 0x227aU, 0x227bU, 0x2282U, 0x2283U, 0x2286U, 0x2287U,
		0x22a2U, 0x22a3U, 0x2308U, 0x2309U, 0x230aU, 0x230bU, 0x27e6U, 0x27e7U,
		0x27e8U, 0x27e9U, 0x27eaU, 0x27ebU, 0x3008U, 0x3009U, 0x300aU, 0x300bU,
		0x300cU, 0x300dU, 0x300eU, 0x300fU, 0x3010U, 0x3011U
	};
	size_t index;

	/* The other of its pair. */
	for (index = 0; index < sizeof(pairs) / sizeof(pairs[0]); index++) {
		if (pairs[index] == code_point)
			return pairs[index ^ 1U];
	}
	return code_point;
}

/*
 * Finds the glyph of a character stretched upwards to at least target pixels,
 * or across to about target pixels, from the MATH table's MathVariants (target
 * 0 asks for the smallest): the first size variant as large (across, the one
 * before it when that is nearer), else an assembly of parts, else the largest
 * variant.  The bytes may be a page's web font, so every offset and count is
 * checked.  Returns ENOENT when the face has no table or no construction for
 * the character.
 */
int
text_math_stretch(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	int across,
	float target,
	struct text_math_shape *shape)
{
	const unsigned char *head;
	const unsigned char *table;
	struct text_face *face;
	size_t length;
	size_t variants;
	size_t coverage;
	size_t construction;
	size_t parts;
	unsigned units_per_em;
	unsigned glyph;
	unsigned place;
	unsigned count;
	unsigned overlap;
	unsigned index;
	unsigned growing;
	float scale;
	float shorter;
	int covered;

	/* The head table and the MATH table of the face's file. */
	memset(shape, 0, sizeof(*shape));
	face = &system->faces[font->face];
	if (face->bytes == NULL || face->face == NULL)
		return ENOENT;
	head = font_table(&face->bytes->data, "head", 44U);
	table = text_font_table(&face->bytes->data, "MATH", 10U, &length);
	if (head == NULL || table == NULL)
		return ENOENT;

	/* MathVariants, and the character's construction by its place in the coverage of those that grow that way. */
	units_per_em = ((unsigned)head[18] << 8) | (unsigned)head[19];
	variants = font_math_u16(table, length, 8U);
	if (units_per_em == 0U || variants == 0U)
		return ENOENT;
	coverage = font_math_u16(table, length, variants + (across ? 4U : 2U));
	growing = font_math_u16(table, length, variants + (across ? 8U : 6U));
	glyph = truetype_glyph_index(face->face, code_point);
	if (coverage == 0U || glyph == 0U)
		return ENOENT;
	covered = font_math_covered(table, length, variants + coverage, glyph, &place);
	if (!covered || place >= growing)
		return ENOENT;

	/* The constructions of those that grow across follow those that grow upwards. */
	if (across)
		place += font_math_u16(table, length, variants + 6U);
	construction = font_math_u16(table, length, variants + 10U + 2U * (size_t)place);
	if (construction == 0U)
		return ENOENT;
	construction += variants;
	overlap = font_math_u16(table, length, variants);
	scale = text_face_size(system, font->face, font) / (float)units_per_em;

	/* The size variants, from the smallest; the character's own glyph when there is none. */
	shape->count = 1;
	shape->repeat = 1;
	shape->part[0].glyph = TEXT_GLYPH_NUMBERED + glyph;
	count = font_math_u16(table, length, construction + 2U);
	for (index = 0; index < count; index++) {
		shorter = shape->size;
		shape->part[0].glyph = TEXT_GLYPH_NUMBERED + font_math_u16(table, length, construction + 4U + 4U * (size_t)index);
		shape->part[0].length = (float)font_math_u16(table, length, construction + 6U + 4U * (size_t)index) * scale;
		shape->size = shape->part[0].length;
		if (shape->size < target)
			continue;

		/* Across, the nearer of the two sizes around the target. */
		if (across && index > 0U && target - shorter < shape->size - target) {
			shape->part[0].glyph = TEXT_GLYPH_NUMBERED + font_math_u16(table, length, construction + 4U * (size_t)index);
			shape->part[0].length = shorter;
			shape->size = shorter;
		}
		return 0;
	}

	/* None is as tall: parts put together, when the font has them. */
	parts = font_math_u16(table, length, construction);
	if (parts != 0U)
		font_math_assemble(table, length, construction + parts, overlap, scale, target, shape);

	/* Succeeded: the shape is the assembly, or the largest variant. */
	return 0;
}

/*
 * Reports a font's hanging and ideographic baselines in pixels relative to
 * the alphabetic (romn) baseline (up positive), read from the OpenType
 * BASE table's horizontal axis.  Each baseline found sets its presence flag
 * and scaled value.  Returns 0 when at least one baseline is present, or
 * ENOENT when the table or both tags are absent or malformed.
 */
int
text_font_baselines(
	struct text_system *system,
	const struct text_font *font,
	float *hanging,
	float *ideographic,
	int *has_hanging,
	int *has_ideographic)
{
	const unsigned char *head;
	const unsigned char *base;
	const unsigned char *axis;
	const unsigned char *tag_list;
	const unsigned char *script_list;
	const unsigned char *record;
	const unsigned char *chosen_rec;
	const unsigned char *script;
	const unsigned char *values;
	struct text_face *face;
	size_t base_len;
	size_t axis_len;
	size_t tag_list_len;
	size_t script_list_len;
	size_t script_len;
	size_t values_len;
	size_t index;
	unsigned horiz_off;
	unsigned tag_list_off;
	unsigned script_list_off;
	unsigned tag_count;
	unsigned script_count;
	unsigned script_off;
	unsigned values_off;
	unsigned coord_count;
	unsigned units_per_em;
	float scale;
	int hang_idx;
	int ideo_idx;
	int romn_idx;
	int romn_units;
	int coord_units;
	int found_hang;
	int found_ideo;
	int error;

	/* Clears outputs so callers see absence cleanly. */
	*hanging = 0.0f;
	*ideographic = 0.0f;
	*has_hanging = 0;
	*has_ideographic = 0;
	if (font->face < 0 || font->face >= TEXT_FACES)
		return ENOENT;
	face = &system->faces[font->face];
	if (!face->open || face->bytes == NULL)
		return ENOENT;

	/* Reads unitsPerEm from head and the bounded BASE table. */
	head = font_table(&face->bytes->data, "head", 44U);
	base = text_font_table(&face->bytes->data, "BASE", 8U, &base_len);
	if (head == NULL || base == NULL)
		return ENOENT;
	units_per_em = ((unsigned)head[18] << 8) | (unsigned)head[19];
	if (units_per_em == 0U)
		return ENOENT;

	/* Resolves horizAxisOffset inside the BASE table. */
	error = font_base_read_u16(base, base_len, 4U, &horiz_off);
	if (error != 0 || horiz_off == 0U || (size_t)horiz_off > base_len || base_len - (size_t)horiz_off < 4U)
		return ENOENT;
	axis = base + horiz_off;
	axis_len = base_len - (size_t)horiz_off;

	/* Reads BaseTagList and BaseScriptList offsets from Axis. */
	error = font_base_read_u16(axis, axis_len, 0U, &tag_list_off);
	if (error != 0 || tag_list_off == 0U || (size_t)tag_list_off > axis_len || axis_len - (size_t)tag_list_off < 2U)
		return ENOENT;
	error = font_base_read_u16(axis, axis_len, 2U, &script_list_off);
	if (error != 0 || script_list_off == 0U || (size_t)script_list_off > axis_len || axis_len - (size_t)script_list_off < 2U)
		return ENOENT;

	/* Scans BaseTagList for hang, ideo, and romn indices. */
	tag_list = axis + tag_list_off;
	tag_list_len = axis_len - (size_t)tag_list_off;
	error = font_base_read_u16(tag_list, tag_list_len, 0U, &tag_count);
	if (error != 0 || (size_t)tag_count > (tag_list_len - 2U) / 4U)
		return ENOENT;
	hang_idx = -1;
	ideo_idx = -1;
	romn_idx = -1;
	for (index = 0U; index < (size_t)tag_count; index++) {
		record = tag_list + 2U + index * 4U;
		if (memcmp(record, "hang", 4U) == 0 && hang_idx < 0)
			hang_idx = (int)index;
		else if (memcmp(record, "ideo", 4U) == 0 && ideo_idx < 0)
			ideo_idx = (int)index;
		else if (memcmp(record, "romn", 4U) == 0 && romn_idx < 0)
			romn_idx = (int)index;
	}
	if (hang_idx < 0 && ideo_idx < 0)
		return ENOENT;

	/* Scans BaseScriptList, preferring DFLT, then latn, then the first script. */
	script_list = axis + script_list_off;
	script_list_len = axis_len - (size_t)script_list_off;
	error = font_base_read_u16(script_list, script_list_len, 0U, &script_count);
	if (error != 0 || script_count == 0U || (size_t)script_count > (script_list_len - 2U) / 6U)
		return ENOENT;
	chosen_rec = script_list + 2U;
	for (index = 0U; index < (size_t)script_count; index++) {
		record = script_list + 2U + index * 6U;
		if (memcmp(record, "DFLT", 4U) == 0) {
			chosen_rec = record;
			break;
		}
		if (memcmp(record, "latn", 4U) == 0 && memcmp(chosen_rec, "latn", 4U) != 0)
			chosen_rec = record;
	}

	/* Resolves the chosen BaseScript and its BaseValues table. */
	error = font_base_read_u16(chosen_rec, 6U, 4U, &script_off);
	if (error != 0 || script_off == 0U || (size_t)script_off > script_list_len || script_list_len - (size_t)script_off < 4U)
		return ENOENT;
	script = script_list + script_off;
	script_len = script_list_len - (size_t)script_off;
	error = font_base_read_u16(script, script_len, 0U, &values_off);
	if (error != 0 || values_off == 0U || (size_t)values_off > script_len || script_len - (size_t)values_off < 4U)
		return ENOENT;
	values = script + values_off;
	values_len = script_len - (size_t)values_off;
	error = font_base_read_u16(values, values_len, 2U, &coord_count);
	if (error != 0 || (size_t)coord_count > (values_len - 4U) / 2U)
		return ENOENT;

	/* Computes coordinates relative to romn (defaulting to 0 if absent). */
	romn_units = 0;
	if (romn_idx >= 0) {
		error = font_base_coord(values, values_len, (size_t)coord_count, romn_idx, &coord_units);
		if (error == 0)
			romn_units = coord_units;
	}
	scale = text_face_size(system, font->face, font) / (float)units_per_em;
	found_hang = 0;
	found_ideo = 0;
	if (hang_idx >= 0) {
		error = font_base_coord(values, values_len, (size_t)coord_count, hang_idx, &coord_units);
		if (error == 0) {
			*hanging = (float)(coord_units - romn_units) * scale;
			*has_hanging = 1;
			found_hang = 1;
		}
	}
	if (ideo_idx >= 0) {
		error = font_base_coord(values, values_len, (size_t)coord_count, ideo_idx, &coord_units);
		if (error == 0) {
			*ideographic = (float)(coord_units - romn_units) * scale;
			*has_ideographic = 1;
			found_ideo = 1;
		}
	}
	if (!found_hang && !found_ideo)
		return ENOENT;

	/* Succeeded: at least one BASE baseline was read. */
	return 0;
}

/* Reads an unsigned 16-bit big-endian field from a bounded table slice. */
static int
font_base_read_u16(
	const unsigned char *bytes,
	size_t length,
	size_t offset,
	unsigned *value)
{
	/* Refuses reads past the slice end. */
	if (offset > length || length - offset < 2U)
		return ENOENT;
	*value = ((unsigned)bytes[offset] << 8) | (unsigned)bytes[offset + 1U];
	return 0;
}

/* Reads a BaseCoord format 1..3 signed coordinate from BaseValues, checking all bounds. */
static int
font_base_coord(
	const unsigned char *values,
	size_t values_len,
	size_t coord_count,
	int index,
	int *coordinate)
{
	const unsigned char *coord;
	size_t coord_len;
	unsigned coord_off;
	unsigned format;
	unsigned raw;
	size_t min_bytes;
	int error;

	/* Checks the index and reads its BaseCoord offset. */
	if (index < 0 || (size_t)index >= coord_count)
		return ENOENT;
	error = font_base_read_u16(values, values_len, 4U + (size_t)index * 2U, &coord_off);
	if (error != 0 || coord_off == 0U || (size_t)coord_off > values_len || values_len - (size_t)coord_off < 4U)
		return ENOENT;
	coord = values + coord_off;
	coord_len = values_len - (size_t)coord_off;

	/* Validates BaseCoord format (1, 2, or 3) and its minimum record size. */
	error = font_base_read_u16(coord, coord_len, 0U, &format);
	if (error != 0)
		return ENOENT;
	if (format == 1U)
		min_bytes = 4U;
	else if (format == 2U)
		min_bytes = 8U;
	else if (format == 3U)
		min_bytes = 6U;
	else
		return ENOENT;
	if (coord_len < min_bytes)
		return ENOENT;

	/* Reads the signed 16-bit design-unit coordinate. */
	error = font_base_read_u16(coord, coord_len, 2U, &raw);
	if (error != 0)
		return ENOENT;
	*coordinate = (int)(int16_t)raw;
	return 0;
}

/*
 * Reports the height of a font's capitals in pixels, unrounded: the OS/2
 * table's sCapHeight scaled to the font's size.  Returns ENOENT when the face
 * lacks the tables or the OS/2 table is too old to carry the value.
 */
int
text_font_cap_height(
	struct text_system *system,
	const struct text_font *font,
	float *cap_height)
{
	const unsigned char *head;
	const unsigned char *os2;
	struct text_face *face;
	unsigned units_per_em;
	unsigned version;
	int cap_height_units;

	/* The two tables of the face's file. */
	face = &system->faces[font->face];
	if (face->bytes == NULL)
		return ENOENT;
	head = font_table(&face->bytes->data, "head", 44U);
	os2 = font_table(&face->bytes->data, "OS/2", 90U);
	if (head == NULL || os2 == NULL)
		return ENOENT;

	/* unitsPerEm from head, version and sCapHeight from OS/2 (big-endian); version 2 is the first with sCapHeight. */
	units_per_em = ((unsigned)head[18] << 8) | (unsigned)head[19];
	version = ((unsigned)os2[0] << 8) | (unsigned)os2[1];
	cap_height_units = (int)(int16_t)(((unsigned)os2[88] << 8) | (unsigned)os2[89]);
	if (version < 2U || units_per_em == 0 || cap_height_units <= 0)
		return ENOENT;

	/* Scaled to the size and left fractional. */
	*cap_height = (float)cap_height_units * text_face_size(system, font->face, font) / (float)units_per_em;

	/* Succeeded: the cap height is reported. */
	return 0;
}

/*
 * Reports how tall a letter of a font's own face stands above the baseline,
 * in pixels at the font's size.  The letter is measured at the largest size
 * the rasterizer draws, for a glyph's box is in whole pixels.  Returns ENOENT
 * when the face does not have the letter or it has no ink.
 */
int
text_letter_height(
	struct text_system *system,
	const struct text_font *font,
	uint32_t letter,
	float *height)
{
	struct text_font probe;
	struct text_glyph glyph;
	int error;

	/* The font at the measuring size, without bold, stroke or slant, which would widen the box. */
	probe = *font;
	probe.size = (float)FONT_PROBE_PIXELS;
	probe.pixels = FONT_PROBE_PIXELS;
	probe.bold = 0;
	probe.stroke = 0U;
	probe.slant = 0;

	/* The letter's box. */
	error = text_glyph(system, &probe, letter, 0, &glyph);
	if (error != 0)
		return error;

	/* A letter of another face, or one with no ink above the baseline, tells nothing of this face. */
	if (glyph.index == 0U || glyph.face != font->face || glyph.top <= 0)
		return ENOENT;

	/* Scaled back to the font's size. */
	*height = (float)glyph.top * font->size / (float)FONT_PROBE_PIXELS;

	/* Succeeded: the letter's height is reported. */
	return 0;
}

/*
 * Finds the glyph of a code point in a font (or, when the font lacks it,
 * in the fallback), with its advance and, when asked, its bitmap.
 *
 * The glyph's box (width, height, left and top) is the same whether or not
 * the bitmap is asked for: a glyph with ink has a positive width and height
 * (the width a pixel wider than the outline) and one without has neither,
 * so a caller can place the box before it asks for the bitmap.
 *
 * The glyph's bitmap stays valid until the text system is closed or trimmed
 * (text_system_trim) or one of its faces changes (text_system_use_face).
 *
 * A glyph of a font larger than 1024px has only its measures, no bitmap (what
 * draws sees the glyphs of 1024px that the display list has made a group of).
 */
int
text_glyph(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	int with_bitmap,
	struct text_glyph *glyph)
{
	int error;

	/* The glyph on a whole pixel. */
	error = font_glyph(system, font, code_point, 0U, with_bitmap, glyph);
	if (error != 0)
		return error;

	/* Succeeded: the glyph. */
	return 0;
}

/*
 * Finds the glyph as text_glyph does for a pen at a place of its line, and the whole pixel its box is placed from.
 */
int
text_glyph_at(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	int64_t pen,
	int with_bitmap,
	struct text_glyph *glyph,
	int *pixel)
{
	int64_t whole;
	int64_t quarter;
	int64_t column;
	unsigned phase;
	int error;

	/* On whole pixels, the pen rounded to the nearest. */
	whole = font_floor_divide(pen + 32, 64);
	*pixel = (int)whole;
	if (!system->phases) {
		error = text_glyph(system, font, code_point, with_bitmap, glyph);
		if (error != 0)
			return error;

		/* Succeeded: the glyph on a whole pixel. */
		return 0;
	}

	/* The nearest quarter of a pixel: the pixel it lies in, and how many quarters past that pixel's left edge. */
	quarter = font_floor_divide(pen + 8, 16);
	column = font_floor_divide(quarter, 4);
	phase = (unsigned)(quarter - column * 4);
	error = font_glyph(system, font, code_point, phase, with_bitmap, glyph);
	if (error != 0)
		return error;

	/* A picture of colors is not moved: it stands on the nearest whole pixel. */
	if (phase != 0U && glyph->colored) {
		error = text_glyph(system, font, code_point, with_bitmap, glyph);
		if (error != 0)
			return error;

		/* Succeeded: the colour glyph on a whole pixel. */
		return 0;
	}

	/* Succeeded: the glyph drawn past its pixel by its phase. */
	*pixel = (int)column;
	return 0;
}

/* Divides, rounding toward negative infinity (by is positive). */
static int64_t
font_floor_divide(
	int64_t value,
	int64_t by)
{
	int64_t quotient;

	quotient = value / by;
	if (value % by < 0)
		quotient--;

	/* Succeeded: the floor of the quotient. */
	return quotient;
}

/* Finds a glyph as text_glyph does, drawn moved right by phase quarters of a pixel. */
static int
font_glyph(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	unsigned phase,
	int with_bitmap,
	struct text_glyph *glyph)
{
	struct text_glyph_l1 *l1;
	struct text_glyph_l1_slot *place;
	struct text_font probe;
	uint64_t generation;
	uint64_t key;
	struct text_look look;
	float ratio;
	int error;

	/* Zero logical size, or a size adjustment to nothing, has neither advance nor coverage, including bold and fallback glyphs. */
	if (font->size == 0.0f || (font->font_adjust_metric != TEXT_FONT_ADJUST_NONE && font->font_adjust == 0.0f)) {
		memset(glyph, 0, sizeof(*glyph));
		glyph->face = font->face;

		/* Succeeded: callers receive the ordinary empty-ink glyph contract. */
		return 0;
	}

	/* A small capital is its character at a smaller size of the same font. */
	if (TEXT_GLYPH_IS_SMALL(code_point)) {
		text_small_font(font, &probe);
		error = font_glyph(system, &probe, code_point - TEXT_GLYPH_SMALL, phase, with_bitmap, glyph);
		if (error != 0)
			return error;

		/* Succeeded: the small capital's glyph. */
		return 0;
	}

	/* A raised tone mark is the mark's own glyph, standing higher. */
	if (TRUETYPE_IS_RAISED(code_point)) {
		error = font_glyph(system, font, code_point - TRUETYPE_RAISED, phase, with_bitmap, glyph);
		if (error != 0)
			return error;
		font_glyph_raise(system, font, code_point - TRUETYPE_RAISED, glyph);

		/* Succeeded: the mark, clear of the one under it. */
		return 0;
	}

	/* A size the rasterizer does not draw is measured at the largest it does and enlarged. */
	ratio = font_probe(font, &probe);
	if (ratio > 1.0f) {
		error = font_glyph(system, &probe, code_point, 0U, 0, glyph);
		if (error != 0)
			return error;
		font_glyph_enlarge(glyph, ratio);

		/* Succeeded: the glyph's measures at the font's size. */
		return 0;
	}

	/* A system no other thread uses finds the glyph in its cache directly. */
	if (!system->shared)
		return font_glyph_find(system, font, code_point, phase, with_bitmap, glyph);

	/* A shared system: the thread's own cache of glyphs answers what it has looked up before (it belongs to one generation of one system). */
	key = font_key(font, code_point);
	look = font_look(font);
	look.palette |= phase << FONT_LOOK_PHASE_SHIFT;
	l1 = font_l1_current;
	place = NULL;
	if (l1 != NULL) {
		generation = portable_atomic_load(&system->generation, PORTABLE_ACQUIRE);
		if (l1->system != system || l1->generation != generation) {
			text_glyph_l1_clear(l1);
			l1->system = system;
			l1->generation = generation;
		}
		place = &l1->slots[font_l1_index(key, look)];
		if (place->used && place->key == key && place->look.outline == look.outline && place->look.ink == look.ink && place->look.palette == look.palette &&
		    (!with_bitmap || place->glyph.bitmap != NULL || place->glyph.width <= 0 || place->glyph.height <= 0)) {
			*glyph = place->glyph;
			return 0;
		}
	}

	/* Not in it: the system's cache is looked at under the lock, and the cache of the thread keeps what is found. */
	font_lock(system);
	error = font_glyph_find(system, font, code_point, phase, with_bitmap, glyph);
	generation = portable_atomic_load(&system->generation, PORTABLE_RELAXED);
	font_unlock(system);
	if (error == 0 && place != NULL && l1->generation == generation) {
		place->key = key;
		place->look = look;
		place->glyph = *glyph;
		place->used = 1;
	}
	return error;
}

/*
 * Finds a glyph in the text system's cache as text_glyph does, measuring and
 * drawing it when it is not there (under the system's lock when it is shared).
 */
static int
font_glyph_find(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	unsigned phase,
	int with_bitmap,
	struct text_glyph *glyph)
{
	struct text_glyph_entry **slot;
	struct text_glyph_entry *entry;
	uint64_t key;
	struct text_look look;
	int error;

	/* Grows the cache before publishing an entry that would exceed its load bound. */
	if ((system->cache_count + 1U) * 2U > system->cache_capacity) {
		error = font_grow(system);
		if (error != 0)
			return error;
	}

	/* Looks up the exact selected face, size, weight and code point. */
	key = font_key(font, code_point);
	look = font_look(font);
	look.palette |= phase << FONT_LOOK_PHASE_SHIFT;
	slot = font_slot(system, key, look);
	entry = *slot;

	/* A missing key must be fully measured before the cache can own it. */
	if (entry == NULL) {
		/* Allocates one unpublished glyph record. */
		entry = calloc(1, sizeof(*entry));
		if (entry == NULL)
			return ENOMEM;

		/* Measures the complete record before any shared cache slot points to it. */
		entry->key = key;
		entry->look = look;
		entry->stroke = font->stroke;
		entry->phase = phase;
		error = font_measure(system, font, code_point, entry);
		if (error != 0) {
			free(entry);
			return error;
		}

		/* The cache owns this glyph until it is forgotten; its count preserves the load bound. */
		*slot = entry;
		system->cache_count++;
		system->cache_bytes += sizeof(*entry);
		wb_stats_memory_add(WB_MEMORY_FONT, (int64_t)sizeof(*entry));
		wb_stats_add(WB_STAT_FONT_GLYPHS_COUNT, 1);
	}

	/* Draws requested coverage once; empty logical glyphs already returned above. */
	if (with_bitmap && !entry->drawn) {
		error = font_draw(system, font, entry);
		if (error != 0)
			return error;
	}

	/* Succeeded: the ordinary positive-size glyph borrows the cache's stable storage. */
	*glyph = entry->glyph;
	return 0;
}

/*
 * Reports the glyph of a code point in the font's own face when text_glyph
 * has already found it there: its index, or 0 when it has not (a glyph
 * of another face is none either).
 */
unsigned
text_glyph_cached(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point)
{
	const struct text_glyph_entry *entry;
	struct text_font probe;
	uint64_t key;
	size_t slot;
	struct text_look look;
	unsigned index;

	/* A zero size, and an adjustment to nothing, have none. */
	if (font->size == 0.0f || (font->font_adjust_metric != TEXT_FONT_ADJUST_NONE && font->font_adjust == 0.0f))
		return 0;

	/* A small capital is its character at a smaller size of the same font. */
	if (TEXT_GLYPH_IS_SMALL(code_point)) {
		text_small_font(font, &probe);
		index = text_glyph_cached(system, &probe, code_point - TEXT_GLYPH_SMALL);
		return index;
	}

	/* A raised tone mark is the mark's own glyph. */
	if (TRUETYPE_IS_RAISED(code_point))
		code_point -= TRUETYPE_RAISED;

	/* A size past the rasterizer's is measured, and so cached, at the largest it draws. */
	(void)font_probe(font, &probe);

	/* The cache is looked at under the lock when other threads may add to it. */
	font_lock(system);

	/* An empty cache has none. */
	if (system->cache == NULL || system->cache_capacity == 0) {
		font_unlock(system);
		return 0;
	}

	/* Probes for the key as font_slot does, without changing the cache. */
	key = font_key(&probe, code_point);
	look = font_look(&probe);
	slot = font_hash(system, key, look);
	while (system->cache[slot] != NULL) {
		entry = system->cache[slot];
		if (entry->key == key && entry->look.outline == look.outline && entry->look.ink == look.ink && entry->look.palette == look.palette) {
			index = entry->glyph.index;
			if (entry->glyph.face != font->face)
				index = 0;
			font_unlock(system);
			return index;
		}
		slot = (slot + 1U) & (system->cache_capacity - 1U);
	}
	font_unlock(system);
	return 0;
}

/*
 * Reports the advance of a code point's glyph in a font, in pixels.
 */
int
text_glyph_advance(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	int *advance)
{
	struct text_glyph glyph;
	int error;

	/* Measures the glyph without drawing it. */
	error = text_glyph(system, font, code_point, 0, &glyph);
	if (error != 0)
		return error;

	/* Succeeded: reports its advance. */
	*advance = glyph.advance;
	return 0;
}

/* Packs a font and a code point into a cache key. */
static uint64_t
font_key(
	const struct text_font *font,
	uint32_t code_point)
{
	uint64_t key;

	/*
	 * The code point (bits 0 to 20), the size in 1/64 pixels (21 to 37: a
	 * glyph is looked up at FONT_PIXELS_MAX at most, below 2048), whether the default face is the
	 * monospaced one (38), the Japanese flag (39), the bold flag (40), the
	 * face (41 to 49: TEXT_FACES is below 512) and the chain (50 to 63:
	 * TEXT_DECLARED_MAX is below 16384), in separate bits.
	 */
	key = code_point;
	key |= (uint64_t)(uint32_t)(font->size * 64.0f + 0.5f) << 21;
	key |= (uint64_t)(font->default_face == TEXT_FACE_MONO) << 38;
	key |= (uint64_t)(font->japanese & 1) << 39;
	key |= (uint64_t)(font->bold & 1) << 40;
	key |= (uint64_t)font->face << 41;
	key |= (uint64_t)(uint32_t)font->composite << 50;

	/* Reports the key. */
	return key;
}

/*
 * What a font's glyphs look like past their key: their outline's width, a bit when they lean, their size adjustment,
 * and the text's colour the layers of a colour face take.
 */
static struct text_look
font_look(
	const struct text_font *font)
{
	struct text_look look;
	float fixed;
	uint32_t ratio;

	/* The colour the text is drawn in, and the palette of a font without a chain (a chain's are in its number). */
	look.ink = font->ink;
	look.palette = (unsigned)font->palette;

	/* A font whose default face is the mathematical one shares no glyph with one whose is not (their fallbacks differ). */
	if (font->default_face == TEXT_FACE_SCRIPT + (int)TRUETYPE_SCRIPT_MATH - 1)
		look.palette |= 0x80000000U;

	/* The width leaves the highest bit of its half free. */
	look.outline = font->stroke & ~FONT_LOOK_SLANT;
	if (font->slant != 0)
		look.outline |= FONT_LOOK_SLANT;

	/* Without an adjustment the upper half is nothing. */
	if (font->font_adjust_metric == TEXT_FONT_ADJUST_NONE)
		return look;

	/* The ratio itself, not a mix of it, so that two sizes never share a glyph. */
	fixed = font->font_adjust * 4096.0f + 0.5f;
	ratio = FONT_LOOK_ADJUST_MAX;
	if (fixed < (float)FONT_LOOK_ADJUST_MAX)
		ratio = (uint32_t)fixed;
	look.outline |= (uint64_t)ratio << FONT_LOOK_ADJUST_SHIFT;
	look.outline |= (uint64_t)font->font_adjust_metric << FONT_LOOK_METRIC_SHIFT;

	/* Succeeded: the look. */
	return look;
}

/* Tells whether a font's glyph is drawn leaning from a face: not from one whose glyphs lean already, and not a picture. */
static int
font_slants(
	const struct text_system *system,
	const struct text_font *font,
	int face)
{
	/* An upright style does not lean, nor do the emoji's pictures or a face declared italic. */
	if (font->slant == 0 || face == TEXT_FACE_EMOJI)
		return 0;
	if (system->faces[face].italic)
		return 0;

	/* The glyph leans. */
	return 1;
}

/* Sets a face's later glyphs leaning or upright, and moved right by phase quarters of a pixel. */
static int
font_set_slant(
	struct text_face *face,
	int slant,
	unsigned phase)
{
	float lean;
	int error;

	/* An upright glyph leans by nothing. */
	lean = 0.0f;
	if (slant != 0)
		lean = FONT_SLANT;
	error = truetype_set_slant(face->face, lean);
	if (error != 0)
		return error;

	/* The move is set for every glyph, so that the one before leaves none behind. */
	error = truetype_set_shift(face->face, (float)phase / 4.0f);
	if (error != 0)
		return error;

	/* Succeeded: the face draws as asked. */
	return 0;
}

/* The slot of the cache's table a key and a look start their probe at. */
static size_t
font_hash(
	const struct text_system *system,
	uint64_t key,
	struct text_look look)
{
	/* The key's bits mixed with the look's (no colour adds nothing). */
	key += look.outline * 0xff51afd7ed558ccdULL;
	key += (uint64_t)look.ink * 0x9e3779b1ULL;
	key += (uint64_t)look.palette * 0xc2b2ae3d27d4eb4fULL;
	return (size_t)((key * 0x9e3779b97f4a7c15ULL) >> 20) & (system->cache_capacity - 1U);
}

/* Finds the cache slot of a key and a look: the one holding them, or the empty one where they go. */
static struct text_glyph_entry **
font_slot(
	struct text_system *system,
	uint64_t key,
	struct text_look look)
{
	const struct text_glyph_entry *held;
	size_t slot;

	/* Probes linearly from the key's hash. */
	slot = font_hash(system, key, look);
	while (system->cache[slot] != NULL) {
		held = system->cache[slot];
		if (held->key == key && held->look.outline == look.outline && held->look.ink == look.ink && held->look.palette == look.palette)
			return &system->cache[slot];

		/* The next slot of the probe. */
		slot = (slot + 1U) & (system->cache_capacity - 1U);
	}

	/* The empty slot where the key goes. */
	return &system->cache[slot];
}

/* Doubles the cache's table and moves every entry. */
static int
font_grow(
	struct text_system *system)
{
	struct text_glyph_entry **old;
	struct text_glyph_entry **slot;
	size_t old_capacity;
	size_t index;

	/* Takes the larger, empty table. */
	old = system->cache;
	old_capacity = system->cache_capacity;
	system->cache_capacity = old_capacity * 2U;
	if (system->cache_capacity < FONT_CACHE_MIN)
		system->cache_capacity = FONT_CACHE_MIN;
	system->cache = calloc(system->cache_capacity, sizeof(*system->cache));
	if (system->cache == NULL) {
		system->cache = old;
		system->cache_capacity = old_capacity;
		return ENOMEM;
	}

	/* Moves the entries. */
	for (index = 0; index < old_capacity; index++) {
		if (old[index] == NULL)
			continue;

		/* Into the slot its key probes to. */
		slot = font_slot(system, old[index]->key, old[index]->look);
		*slot = old[index];
	}

	/* The old table is no longer needed. */
	free(old);

	/* Succeeded: the table has room. */
	return 0;
}

/*
 * Reads the outline of a code point's glyph in a font (the glyph text_glyph
 * finds: the font's own, or the fallback's), in the face's design units
 * with y up.  The outline's arrays are the caller's; when they are too
 * small ENOSPC is reported with the counts they need (truetype_glyph_outline).
 * *units_per_em is the size of the face's em in the same units and *face the
 * face the glyph is from.  A glyph a face draws as a bitmap only has no
 * contours.
 */
int
text_glyph_outline(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	struct truetype_glyph_outline *outline,
	unsigned *units_per_em,
	int *face)
{
	struct text_font small;
	struct text_glyph plain;
	struct text_glyph raised;
	float scaled;
	unsigned point;
	int up;
	int error;

	/* A raised tone mark's outline is the mark's own, moved up as far as its glyph is. */
	if (TRUETYPE_IS_RAISED(code_point)) {
		error = text_glyph_outline(system, font, code_point - TRUETYPE_RAISED, outline, units_per_em, face);
		if (error != 0)
			return error;

		/* A font of no size gives no distance to move by. */
		if (font->size <= 0.0f)
			return 0;

		/* How far the raised glyph stands over the mark's own, in pixels. */
		error = text_glyph(system, font, code_point - TRUETYPE_RAISED, 0, &plain);
		if (error != 0)
			return error;
		error = text_glyph(system, font, code_point, 0, &raised);
		if (error != 0)
			return error;

		/* Moves every point and the box up by that distance, in the outline's units. */
		up = (int)((float)(raised.top - plain.top) * (float)*units_per_em / font->size);
		for (point = 0U; point < outline->point_count; point++)
			outline->points[point].y += up;
		outline->y_min += up;
		outline->y_max += up;

		/* Succeeded: the outline of the raised mark. */
		return 0;
	}

	/*
	 * A small capital's outline is its character's, drawn at a smaller size:
	 * the caller divides the font's size by the em, so the em is made larger.
	 */
	if (TEXT_GLYPH_IS_SMALL(code_point)) {
		text_small_font(font, &small);
		error = text_glyph_outline(system, &small, code_point - TEXT_GLYPH_SMALL, outline, units_per_em, face);
		if (error != 0)
			return error;

		/* A size-adjusted face's em is relative to the small size: that keeps, for this font's size. */
		scaled = (float)*units_per_em / TEXT_SMALL_SCALE + 0.5f;
		*units_per_em = (unsigned)scaled;

		/* Succeeded: the outline of the smaller capital. */
		return 0;
	}

	font_lock(system);
	error = font_glyph_outline(system, font, code_point, outline, units_per_em, face);
	font_unlock(system);
	return error;
}

/*
 * Makes the font a small capital is drawn with from the font its text has: the
 * same font at TEXT_SMALL_SCALE of its size, drawing no small capitals of its
 * own.
 */
void
text_small_font(
	const struct text_font *font,
	struct text_font *small)
{
	float rounded;

	/* The same font, smaller. */
	*small = *font;
	small->caps = 0U;
	small->size = font->size * TEXT_SMALL_SCALE;

	/* The rasterizer's whole pixels follow, kept within what it draws. */
	rounded = small->size + 0.5f;
	if (rounded < (float)FONT_PIXELS_MIN)
		rounded = (float)FONT_PIXELS_MIN;
	if (rounded > (float)FONT_PIXELS_MAX)
		rounded = (float)FONT_PIXELS_MAX;
	small->pixels = (unsigned)rounded;
}

/*
 * Finds the glyph of a code point in the colour emoji face, which opens when
 * first needed (0 when it has none, or there is no emoji font).
 */
unsigned
text_emoji_index(
	struct text_system *system,
	uint32_t code_point)
{
	unsigned index;

	/* Looks the glyph up under the lock, which opening the face needs. */
	font_lock(system);
	index = font_emoji_index(system, code_point);
	font_unlock(system);

	/* Succeeded: the glyph's index, or 0. */
	return index;
}

/*
 * Tells whether the first character of an emoji sequence is drawn from the
 * colour emoji face in a font.  selected says that the emoji presentation
 * selector follows it.  Without it, a web font that has the character (or
 * that it waits for) keeps it, so that the sequence is that font's.
 */
int
text_emoji_draws(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	int selected)
{
	struct text_glyph glyph;
	unsigned index;
	int error;

	/* A page's font that draws the character, or is on its way, keeps it. */
	if (!selected) {
		error = text_glyph(system, font, code_point, 0, &glyph);
		if (error != 0)
			return 0;
		if (glyph.face >= TEXT_FACE_WEB || glyph.waiting != 0)
			return 0;
	}

	/* The emoji face must have it. */
	index = text_emoji_index(system, code_point);
	if (index == 0)
		return 0;

	/* Succeeded: the sequence is the emoji face's. */
	return 1;
}

/* Reads a glyph's outline for text_glyph_outline, with the system's lock held when it is shared. */
static int
font_glyph_outline(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	struct truetype_glyph_outline *outline,
	unsigned *units_per_em,
	int *face)
{
	struct truetype_design_metrics design;
	struct text_face *drawn;
	unsigned index;
	float size;
	float em;
	unsigned point;
	int bold_face;
	int waiting;
	int slants;
	int bold;
	int used;
	int error;

	/*
	 * The face that has the glyph.  A colour font has no outlines, so a
	 * caller of this takes the face the text had without the emoji font.
	 */
	index = font_find(system, font, code_point, 0, face, &waiting, &bold, &used);
	drawn = &system->faces[*face];

	/* Bold from the face's bold companion when it has the glyph (a face that has none is not widened here). */
	bold_face = 0;
	if (bold)
		bold_face = truetype_glyph_bold_face(drawn->face, index);
	error = truetype_set_bold(drawn->face, bold_face);
	if (error != 0)
		return error;

	/* The face's em, and the contours. */
	error = truetype_design_metrics(drawn->face, &design);
	if (error != 0)
		return error;
	*units_per_em = design.units_per_em;

	/*
	 * A caller divides the font's size by the em, so a size-adjusted face's is
	 * smaller or larger, by as much as the face's advances are (their size is
	 * bounded); none (0) when the glyphs are scaled away.
	 */
	if (font->font_adjust_metric != TEXT_FONT_ADJUST_NONE) {
		size = text_face_size(system, *face, font);
		em = 0.0f;
		if (size > 0.0f)
			em = (float)design.units_per_em * font->size / size + 0.5f;
		*units_per_em = (unsigned)em;
	} else if (drawn->adjust.size != 1.0f) {
		em = 0.0f;
		if (drawn->adjust.size >= 0.001f) {
			em = (float)design.units_per_em / drawn->adjust.size;
			size = text_face_size(system, *face, font);
			if (size > 0.0f)
				em = (float)design.units_per_em * font->size / size;
			em += 0.5f;
		}
		*units_per_em = (unsigned)em;
	}
	error = truetype_glyph_outline(drawn->face, index, outline);
	if (error != 0)
		return error;

	/* A leaning glyph's points move right by their height, as its bitmap's do. */
	slants = font_slants(system, font, *face);
	if (slants) {
		for (point = 0; point < outline->point_count; point++)
			outline->points[point].x += outline->points[point].y * FONT_SLANT;
	}

	/* Succeeded: the outline is read. */
	return 0;
}


/* Frees a cached glyph (its bitmap and the record) and gives back what was counted for it. */
static void
font_entry_free(
	struct text_glyph_entry *entry)
{
	/* The record and its bitmap leave the font memory and the glyph count. */
	wb_stats_memory_add(WB_MEMORY_FONT, -(int64_t)(sizeof(*entry) + entry->pixel_bytes));
	wb_stats_add(WB_STAT_FONT_GLYPHS_COUNT, -1);
	free(entry->pixels);
	free(entry);
}

/* Counts a font file's bytes as the process's font memory (text_bytes_release gives them back). */
static void
font_bytes_count(
	struct text_bytes *bytes)
{
	/* What the buffer holds now. */
	bytes->counted = bytes->data.length;
	wb_stats_memory_add(WB_MEMORY_FONT, (int64_t)bytes->counted);
}

/*
 * Finds the glyph of a code point as font_find_glyph does, then takes the
 * alternate the instance of its variable font's face requires (a vertical
 * form, which is made of the glyph so chosen, is left as it is).
 */
static unsigned
font_find(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	int color,
	int *face_index,
	int *waiting,
	int *bold,
	int *used)
{
	unsigned index;

	/* The glyph, its face, and whether it is bold. */
	index = font_find_glyph(system, font, code_point, color, face_index, waiting, bold, used);
	if (TEXT_GLYPH_IS_UPRIGHT(code_point))
		return index;

	/* Succeeded: the glyph the face's instance draws. */
	index = text_required_index(system, *face_index, index);
	return index;
}

/*
 * Finds the face that draws a code point of a font and its glyph's index
 * there (0 when none has it): a member of the font's composite that covers
 * the code point and has the glyph (the one declared last first; in a
 * generic family's place of the chain, the default face the style chose),
 * else, for a code point that is an emoji's picture by default, the colour
 * emoji face (only with color: a caller that draws outlines passes 0), else
 * the font's own face (the default face the style chose when the
 * composite has the font's face), else the face of the code point's script
 * (Arabic, Hebrew, Thai, Hangul), else (for Japanese text) the Japanese
 * fallback face, else the fallback face, else the monospaced face, else (for
 * other text) the Japanese fallback face (it has the phonetic letters and
 * many signs the others lack), else the face of signs or of another script
 * that has it (not for a space), else (with color, for a pictograph) the
 * colour emoji face, the last that may have it: a pictograph whose default is
 * the text form keeps that form while any face has it.  A member
 * that is not open yet is made wanted, and the code point is drawn from the
 * next face until it is (*waiting is that member's number plus one, 0 when
 * none waits).  A default ignorable code point is the font's own space
 * (font_measure takes its width away).  A code point of TEXT_GLYPH_EMOJI's
 * range is the emoji face's glyph by its number, and one of
 * TEXT_GLYPH_PLAIN's is the character looked for with the emoji face not
 * preferred.
 */
static unsigned
font_find_glyph(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	int color,
	int *face_index,
	int *waiting,
	int *bold,
	int *used)
{
	const struct text_chain *chain;
	struct text_variation variation;
	unsigned index;
	unsigned form;
	unsigned emoji;
	int presentation;
	int pictographic;
	int chained;
	int plain;
	int entry;

	/* An upright glyph is the vertical form of the code point's glyph in the face that has it. */
	*face_index = font->face;
	*waiting = 0;
	*bold = font->bold;
	*used = -1;
	if (TEXT_GLYPH_IS_UPRIGHT(code_point)) {
		index = font_find(system, font, code_point - TEXT_GLYPH_UPRIGHT, color, face_index, waiting, bold, used);
		if (*face_index != TEXT_FACE_FALLBACK)
			return text_vertical_index(system, *face_index, index);

		/* The fallback face's vertical forms are other characters' glyphs: the Japanese fallback's form, else the glyph itself. */
		font_fallback_ja_open(system);
		if (system->faces[TEXT_FACE_FALLBACK_JA].open) {
			form = truetype_glyph_index(system->faces[TEXT_FACE_FALLBACK_JA].face, code_point - TEXT_GLYPH_UPRIGHT);
			if (form != 0 && text_vertical_index(system, TEXT_FACE_FALLBACK_JA, form) != form) {
				*face_index = TEXT_FACE_FALLBACK_JA;
				return text_vertical_index(system, TEXT_FACE_FALLBACK_JA, form);
			}
		}
		return index;
	}

	/* An emoji sequence's glyph by its number is the emoji face's, which opens now when it has not. */
	if (TEXT_GLYPH_IS_EMOJI(code_point)) {
		font_emoji_open(system);
		if (!system->faces[TEXT_FACE_EMOJI].open)
			return 0;
		*face_index = TEXT_FACE_EMOJI;
		return (code_point - TEXT_GLYPH_EMOJI) & 0xffffU;
	}

	/* A character in its text form is looked for as any, but the emoji face does not take it first. */
	plain = 0;
	if (TEXT_GLYPH_IS_PLAIN(code_point)) {
		plain = 1;
		code_point -= TEXT_GLYPH_PLAIN;
	}

	/* A glyph by its number (a ligature's) is the font's own face's. */
	if (code_point >= TEXT_GLYPH_NUMBERED) {
		if (font->face < 0 || font->face >= TEXT_FACES)
			return 0;

		/* The number may have been found in another system of the same fonts, before this one needed the face. */
		if (font->face < TEXT_FACE_WEB)
			font_own_open(system, font->face);
		if (!system->faces[font->face].open) {
			/* A font file that is not there: the sans face's missing glyph. */
			*face_index = TEXT_FACE_SANS;
			return 0;
		}
		*bold = font_face_bold(system, font);
		*used = font_face_entry(system, font);
		return code_point - TEXT_GLYPH_NUMBERED;
	}

	/* A default ignorable code point is drawn as nothing: the font's own space. */
	if (text_ignorable(code_point)) {
		*bold = font_face_bold(system, font);
		return truetype_glyph_index(system->faces[*face_index].face, 0x20U);
	}

	/* The emoji font's glyph of an emoji's picture: it comes after the page's faces and before the default face. */
	emoji = 0;
	if (color && !plain) {
		presentation = text_emoji_default(code_point);
		if (presentation)
			emoji = font_emoji_index(system, code_point);
	}

	/* The members of the chain's composites cover the code points of their ranges, the first composite first. */
	index = 0;
	chained = 0;
	if (font->composite > 0 && font->composite - 1 < system->chain_count) {
		chained = 1;
		chain = &system->chains[font->composite - 1];
		font_variation_of(system, chain->variation, &variation);
		for (entry = 0; entry < chain->count; entry++) {
			/* A generic family's place: the default face alone (the fallback faces stay after the chain, so the families after it draw what it lacks). */
			if (chain->composites[entry] == TEXT_CHAIN_DEFAULT) {
				if (emoji != 0U)
					continue;
				index = font_face_find(system, font->default_face, code_point, face_index);
				if (index != 0) {
					*bold = font->bold;
					return index;
				}
				continue;
			}
			index = font_composite_find(system, chain->composites[entry], chain->weights[entry], &variation, code_point, face_index, waiting);
			if (index != 0) {
				*used = entry;
				*bold = font_chain_bold(system, chain, entry, *face_index);
				return index;
			}
		}
	} else if (font->face >= TEXT_FACE_WEB) {
		/* A run of a web font's glyphs (a drawing's) draws from it first, as the page chose it. */
		index = font_face_find(system, font->face, code_point, face_index);
		if (index != 0)
			return index;
	}

	/* An emoji's picture comes from the emoji face. */
	if (emoji != 0U) {
		*face_index = TEXT_FACE_EMOJI;
		return emoji;
	}

	/* The members were looked at by their ranges (the first available face is among them): the default face the style chose is next, else the font's own. */
	if (chained) {
		index = font_face_find(system, font->default_face, code_point, face_index);
	} else {
		index = font_face_find(system, font->face, code_point, face_index);
	}

	/* A character of a script with a font of its own takes that font before the general fallbacks. */
	if (index == 0)
		index = font_script_find(system, truetype_script_of(code_point), code_point, face_index);

	/* Japanese text takes the Japanese forms of the characters the font lacks, from a face that opens when first needed. */
	if (index == 0 && font->japanese) {
		font_fallback_ja_open(system);
		if (system->faces[TEXT_FACE_FALLBACK_JA].open) {
			index = truetype_glyph_index(system->faces[TEXT_FACE_FALLBACK_JA].face, code_point);
			if (index != 0)
				*face_index = TEXT_FACE_FALLBACK_JA;
		}
	}

	/* A character the font lacks is the first to need the fallback, which opens now. */
	if (index == 0)
		font_fallback_open(system);
	if (index == 0 && system->faces[TEXT_FACE_FALLBACK].open) {
		index = truetype_glyph_index(system->faces[TEXT_FACE_FALLBACK].face, code_point);
		if (index != 0)
			*face_index = TEXT_FACE_FALLBACK;
	}

	/* Signs neither face has (the ellipsis, arrows) come from the monospaced face when it has them. */
	if (index == 0 && *face_index != TEXT_FACE_MONO && system->faces[TEXT_FACE_MONO].open) {
		index = truetype_glyph_index(system->faces[TEXT_FACE_MONO].face, code_point);
		if (index != 0)
			*face_index = TEXT_FACE_MONO;
	}

	/* Other text takes what only the Japanese fallback has from it last. */
	if (index == 0 && !font->japanese) {
		font_fallback_ja_open(system);
		if (system->faces[TEXT_FACE_FALLBACK_JA].open) {
			index = truetype_glyph_index(system->faces[TEXT_FACE_FALLBACK_JA].face, code_point);
			if (index != 0)
				*face_index = TEXT_FACE_FALLBACK_JA;
		}
	}

	/* A sign or a letter no face above has takes the one font that has it; a space keeps the font's own (below). */
	if (index == 0 && font_space_of(code_point) == NULL)
		index = font_script_find(system, truetype_script_last(code_point), code_point, face_index);

	/* A pictograph no face has, though its default is the text form, is the emoji face's when it has it. */
	if (index == 0 && color) {
		pictographic = text_grapheme_pictographic(code_point);
		if (pictographic) {
			index = font_emoji_index(system, code_point);
			if (index != 0)
				*face_index = TEXT_FACE_EMOJI;
		}
	}

	/* A space no face has is the font's own space (font_measure gives it its width). */
	if (index == 0 && font_space_of(code_point) != NULL) {
		*face_index = font->face;
		index = truetype_glyph_index(system->faces[*face_index].face, 0x20U);
	}

	return index;
}

/*
 * Finds where an upright glyph's baseline is below the top of its em box, in
 * 1/64 pixels at the font's size: the typographic ascent of the face the
 * glyph is of (the OS/2 table's, else the hhea table's) with the em box made
 * one em tall, the em at the face's size-adjusted size.  The ascent and height are found once for a face's file.
 */
int32_t
text_upright_top(
	struct text_system *system,
	const struct text_font *font,
	int face_index)
{
	struct truetype_design_metrics design;
	const unsigned char *os2;
	struct text_face *face;
	int typo_ascent;
	int typo_descent;
	int ascent;
	int descent;
	int locked;
	float size;

	/* A face with no file has the usual proportion. */
	size = text_face_size(system, face_index, font);
	if (face_index < 0 || face_index >= TEXT_FACES)
		return (int32_t)(size * 64.0f * 0.88f + 0.5f);
	face = &system->faces[face_index];
	if (!text_face_open(system, face_index) || face->bytes == NULL)
		return (int32_t)(size * 64.0f * 0.88f + 0.5f);

	/*
	 * sTypoAscender and sTypoDescender, else the ascent and descent the face reads, else 0.88 em of 1 em: found once for
	 * the face's file, under a lock, and published with the file it was found for (a thread that sees that finds them).
	 * The lock cannot be had only before the program gave its threads or when it could not be made; a shared system
	 * made sure it could be (text_system_share), so then no other thread finds them.
	 */
	locked = 0;
	if (portable_atomic_load(&face->upright_bytes, PORTABLE_ACQUIRE) != face->bytes) {
		if (wb_static_mutex_lock(&font_upright_lock) == 0)
			locked = 1;
		assert(locked || !system->shared);
	}
	if (portable_atomic_load(&face->upright_bytes, PORTABLE_ACQUIRE) != face->bytes) {
		ascent = 0;
		descent = 0;
		if (truetype_design_metrics(face->face, &design) == 0) {
			ascent = design.ascent;
			descent = design.descent;
		}
		os2 = font_table(&face->bytes->data, "OS/2", 72U);
		if (os2 != NULL) {
			typo_ascent = (int)(int16_t)(((unsigned)os2[68] << 8) | (unsigned)os2[69]);
			typo_descent = (int)(int16_t)(((unsigned)os2[70] << 8) | (unsigned)os2[71]);
			if (typo_ascent - typo_descent > 0) {
				ascent = typo_ascent;
				descent = typo_descent;
			}
		}
		if (ascent - descent <= 0) {
			ascent = 88;
			descent = -12;
		}
		face->upright_ascent = ascent;
		face->upright_height = ascent - descent;
		portable_atomic_store(&face->upright_bytes, face->bytes, PORTABLE_RELEASE);
	}
	if (locked)
		wb_static_mutex_unlock(&font_upright_lock);
	return (int32_t)((float)face->upright_ascent * size * 64.0f / (float)face->upright_height + 0.5f);
}

/*
 * Measures a face's ratios of the metrics to its em: the x-height and the cap height by the OS/2 table, else the height
 * of its x and H, else half an em and the ascent; the widths by the advance of its 0 and its ideograph (U+6C34), else
 * half an em and an em; and the ideograph's height as an em.
 */
static void
font_measure_aspects(
	struct text_face *face)
{
	struct truetype_design_metrics design;
	const unsigned char *os2;
	unsigned version;
	float units;
	float x_height;
	float cap_height;
	float zero;
	float ideograph;
	float top;
	int found;
	int error;
	int value;

	/* Without a measure of its em every ratio stands in. */
	x_height = 0.5f;
	cap_height = 0.5f;
	zero = 0.5f;
	ideograph = 1.0f;
	error = truetype_design_metrics(face->face, &design);
	if (error != 0 || design.units_per_em == 0)
		goto done;
	units = (float)design.units_per_em;
	font_typo_metrics(face, &design);
	if (design.ascent > 0)
		cap_height = (float)design.ascent / units;

	/* The letters' outlines where the table has no heights. */
	found = font_outline_top(face->face, 0x78U, &top);
	if (found && top > 0.0f)
		x_height = top / units;
	found = font_outline_top(face->face, 0x48U, &top);
	if (found && top > 0.0f)
		cap_height = top / units;

	/* sxHeight (from version 2) and sCapHeight of the OS/2 table go before them. */
	os2 = font_table(&face->bytes->data, "OS/2", 90U);
	if (os2 != NULL) {
		version = ((unsigned)os2[0] << 8) | (unsigned)os2[1];
		value = (int)(int16_t)(((unsigned)os2[86] << 8) | (unsigned)os2[87]);
		if (version >= 2U && value > 0)
			x_height = (float)value / units;
		value = (int)(int16_t)(((unsigned)os2[88] << 8) | (unsigned)os2[89]);
		if (version >= 2U && value > 0)
			cap_height = (float)value / units;
	}

	/* The advances. */
	(void)font_advance_share(face->face, 0x30U, design.units_per_em, &zero);
	(void)font_advance_share(face->face, 0x6c34U, design.units_per_em, &ideograph);

done:
	face->aspects[TEXT_FONT_ADJUST_EX_HEIGHT - 1] = x_height;
	face->aspects[TEXT_FONT_ADJUST_CAP_HEIGHT - 1] = cap_height;
	face->aspects[TEXT_FONT_ADJUST_CH_WIDTH - 1] = zero;
	face->aspects[TEXT_FONT_ADJUST_IC_WIDTH - 1] = ideograph;
	face->aspects[TEXT_FONT_ADJUST_IC_HEIGHT - 1] = 1.0f;
}

/* Reports how high the outline of a face's glyph of a code point stands, in font units; 0 when it has none or no outline. */
static int
font_outline_top(
	const struct truetype_face *face,
	uint32_t code_point,
	float *top)
{
	struct truetype_glyph_outline outline;
	struct truetype_outline_point *points;
	unsigned *ends;
	unsigned glyph;
	int error;
	int found;

	/* The face's own glyph. */
	glyph = truetype_glyph_index(face, code_point);
	if (glyph == 0U)
		return 0;

	/* Its outline is counted first, then read into room for it. */
	memset(&outline, 0, sizeof(outline));
	error = truetype_glyph_outline(face, glyph, &outline);
	if (error != ENOSPC || outline.point_count == 0U)
		return 0;
	points = malloc((size_t)outline.point_count * sizeof(*points));
	if (points == NULL)
		return 0;
	ends = malloc((size_t)(outline.contour_count + 1U) * sizeof(*ends));
	if (ends == NULL) {
		free(points);
		return 0;
	}
	outline.points = points;
	outline.point_capacity = outline.point_count;
	outline.contour_ends = ends;
	outline.contour_capacity = outline.contour_count + 1U;
	error = truetype_glyph_outline(face, glyph, &outline);
	found = 0;
	if (error == 0) {
		*top = (float)outline.y_max;
		found = 1;
	}
	free(ends);
	free(points);

	/* Succeeded: whether the top was read. */
	return found;
}

/* Reports the advance of a face's own glyph of a code point as a share of its em; 0 when it has none. */
static int
font_advance_share(
	const struct truetype_face *face,
	uint32_t code_point,
	unsigned units_per_em,
	float *share)
{
	unsigned glyph;
	int advance;
	int error;

	/* The face's own glyph. */
	glyph = truetype_glyph_index(face, code_point);
	if (glyph == 0U)
		return 0;

	/* Its advance, when it moves at all. */
	error = truetype_glyph_design_advance(face, glyph, &advance);
	if (error != 0 || advance <= 0)
		return 0;
	*share = (float)advance / (float)units_per_em;

	/* Succeeded: the share is reported. */
	return 1;
}

/* Finds the width of a space character a face may lack (NULL for any other character). */
static const struct font_space *
font_space_of(
	uint32_t code_point)
{
	size_t index;

	for (index = 0; index < sizeof(font_spaces) / sizeof(font_spaces[0]); index++) {
		if (font_spaces[index].code_point == code_point)
			return &font_spaces[index];
	}
	return NULL;
}

/* Tells whether a code point is default ignorable (drawn as nothing, with no width). */
int
text_ignorable(
	uint32_t code_point)
{
	size_t index;

	/* None comes before the soft hyphen (the first of the table). */
	if (code_point < font_ignorables[0].first)
		return 0;

	/* In one of the table's ranges. */
	for (index = 0; index < sizeof(font_ignorables) / sizeof(font_ignorables[0]); index++) {
		if (code_point >= font_ignorables[index].first && code_point <= font_ignorables[index].last)
			return 1;
	}

	/* Any other is drawn. */
	return 0;
}

/*
 * Finds a code point's glyph in a face (0 when it lacks it).  A no-break
 * space is the face's space: the default faces lack it, and the companion
 * that would give it draws another font at that font's width.  A letter the
 * sans face has only from its monospaced companion is the glyph of the font of
 * the Latin, Greek and Cyrillic letters, which *face_index then names; without
 * that font it stays the companion's.
 */
static unsigned
font_face_find(
	struct text_system *system,
	int face,
	uint32_t code_point,
	int *face_index)
{
	enum truetype_script script;
	unsigned letter;
	unsigned index;

	/* The face. */
	*face_index = face;
	if (code_point == 0xa0U)
		code_point = 0x20U;
	index = truetype_glyph_index(system->faces[*face_index].face, code_point);

	/* The non-breaking hyphen and the figure dash are the hyphen when the face lacks them. */
	if (index == 0 && (code_point == 0x2011U || code_point == 0x2012U))
		index = truetype_glyph_index(system->faces[*face_index].face, 0x2dU);

	/* A letter that only the companion has comes from the font of its script. */
	script = truetype_script_letter(system->faces[face].face, index, code_point);
	letter = font_script_find(system, script, code_point, face_index);
	if (letter != 0)
		return letter;

	/* The face's glyph. */
	return index;
}

/*
 * Finds a code point's glyph in the members of a composite: the one declared
 * last first, those whose range covers it and that are open and have it
 * (no-break space is the member's space when it lacks it).  A member that
 * covers it and is not fetched yet is made wanted.  A variable font draws it
 * with its face at the weight.  The first member passed by because it is not
 * open yet is the one the code point waits for (*waiting is its number plus
 * one; it is left as it is when none is).  Gives 0 when none has the glyph
 * (yet).
 */
static unsigned
font_composite_find(
	struct text_system *system,
	int composite,
	int weight,
	const struct text_variation *variation,
	uint32_t code_point,
	int *face_index,
	int *waiting)
{
	struct text_family *member;
	unsigned index;
	int entry;

	/* From the member declared last back. */
	entry = system->composites[composite].last;
	while (entry >= 0) {
		member = &system->families[entry];
		entry = member->previous;
		if (!font_range_contains(member, code_point))
			continue;

		/* A member not fetched yet is asked for only when no earlier member is already awaited. */
		if (member->state == TEXT_DECLARED_UNLOADED) {
			if (*waiting == 0)
				font_want(system, (int)(member - system->families));
		}
		if (member->state != TEXT_DECLARED_LOADED) {
			if (*waiting == 0 && member->state != TEXT_DECLARED_FAILED)
				*waiting = (int)(member - system->families) + 1;
			continue;
		}

		/* An open member that has the glyph draws it. */
		member->used = 1;
		index = truetype_glyph_index(system->faces[member->face].face, code_point);
		if (index == 0 && code_point == 0xa0U)
			index = truetype_glyph_index(system->faces[member->face].face, 0x20U);
		if (index != 0) {
			*face_index = font_member_face(system, member, weight, variation);
			return index;
		}
	}

	/* No member has it. */
	return 0;
}

/*
 * Whether the font's own face is drawn bold when a glyph is not looked up in
 * the chain (a ligature's, a default ignorable's): the chain's bit of the
 * composite that has the face's file in a member, else the font's.
 */
static int
font_face_bold(
	const struct text_system *system,
	const struct text_font *font)
{
	int entry;

	/* A font without a chain, or whose face no composite of it has, draws as it asks for. */
	entry = font_face_entry(system, font);
	if (entry < 0)
		return font->bold;

	/* The composite's face, emboldened as the chain says. */
	return font_chain_bold(system, &system->chains[font->composite - 1], entry, font->face);
}

/* The entry of a font's chain whose composite has the font's face's file in an open member, or -1. */
static int
font_face_entry(
	const struct text_system *system,
	const struct text_font *font)
{
	const struct text_chain *chain;
	const struct text_family *member;
	int entry;
	int next;

	/* A font without a chain has none. */
	if (font->composite <= 0 || font->composite - 1 >= system->chain_count)
		return -1;

	/* The composite of the chain that has the face as an open member. */
	chain = &system->chains[font->composite - 1];
	for (entry = 0; entry < chain->count; entry++) {
		if (chain->composites[entry] == TEXT_CHAIN_DEFAULT)
			continue;
		for (next = system->composites[chain->composites[entry]].last; next >= 0; next = member->previous) {
			member = &system->families[next];
			if (member->state == TEXT_DECLARED_LOADED && system->faces[member->face].bytes == system->faces[font->face].bytes)
				return entry;
		}
	}

	/* No composite of the chain has it. */
	return -1;
}

/*
 * The palette the colour layers of a face's glyph are drawn with: the one of
 * the chain's family that draws it, or a font without a chain's own; 0 for a
 * face without layers, so that an ordinary run of text is one item.
 */
static int
font_glyph_palette(
	const struct text_system *system,
	const struct text_font *font,
	int face,
	int used)
{
	if (system->faces[face].layers.base_count == 0U)
		return 0;
	if (font->composite <= 0 || font->composite - 1 >= system->chain_count)
		return font->palette;
	if (used < 0)
		return 0;

	/* Succeeded: the family's palette. */
	return system->chains[font->composite - 1].palettes[used];
}

/*
 * Whether the face a chain's composite draws with is drawn bold: the chain's
 * bit, but not for a variable font already set to a bold weight.
 */
static int
font_chain_bold(
	const struct text_system *system,
	const struct text_chain *chain,
	int entry,
	int face)
{
	if (((chain->bold >> entry) & 1U) == 0U)
		return 0;
	if (system->faces[face].adjust.weight >= (float)FONT_BOLD_WEIGHT)
		return 0;

	/* The face is emboldened. */
	return 1;
}

/* Finds the face and index of a code point's glyph and measures its advance and box. */
static int
font_measure(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	struct text_glyph_entry *entry)
{
	struct truetype_glyph measured;
	const struct font_space *space;
	struct text_face *face;
	unsigned index;
	unsigned pixels;
	unsigned layer_count;
	unsigned first_layer;
	float units;
	float size;
	int face_index;
	int waiting;
	int advance;
	int margin;
	int bold;
	int used;
	int broken;
	int error;

	/* The face that has the glyph, its index there, whether it is drawn bold, and the palette of its colour layers. */
	index = font_find(system, font, code_point, 1, &face_index, &waiting, &bold, &used);
	entry->glyph.bold = bold;
	entry->glyph.palette = font_glyph_palette(system, font, face_index, used);
	entry->glyph.slant = font_slants(system, font, face_index);

	/* The emoji face's glyphs are pictures, which are measured apart (it has no outlines). */
	if (face_index == TEXT_FACE_EMOJI) {
		error = font_measure_color(system, font, index, face_index, waiting, bold, entry);
		if (error != 0)
			return error;

		/* Succeeded: the entry is measured. */
		return 0;
	}

	/*
	 * A bold glyph its face's bold companion has (Mahora Bold)
	 * is drawn from it as it is; any other is emboldened here.
	 */
	face = &system->faces[face_index];
	entry->bold_face = 0;
	if (bold)
		entry->bold_face = truetype_glyph_bold_face(face->face, index);

	/* A glyph made of colour layers is a picture drawn from them, unless a bold face draws it. */
	layer_count = 0U;
	first_layer = 0U;
	if (face->layers.base_count != 0U && !entry->bold_face)
		layer_count = text_layers_of(&face->bytes->data, &face->layers, index, &first_layer);
	if (layer_count != 0U) {
		error = font_measure_layers(system, font, code_point, index, face_index, waiting, first_layer, layer_count, entry);
		if (error != 0)
			return error;

		/* Succeeded: the entry is measured. */
		return 0;
	}

	/* The outline of the face the glyph is drawn from. */
	error = truetype_set_bold(face->face, entry->bold_face);
	if (error == 0)
		error = font_set_slant(face, entry->glyph.slant, entry->phase);
	if (error != 0)
		return error;

	/* Measures the glyph at the face's size (the missing glyph when neither face has it). */
	size = text_face_size(system, face_index, font);
	pixels = font_face_pixels(system, face_index, font);
	error = truetype_set_pixel_size(face->face, pixels);
	if (error != 0)
		return error;
	error = truetype_glyph_metrics(face->face, index, &measured);
	if (error == ENOMEM)
		return error;

	/*
	 * A glyph the face cannot outline (a damaged one, or one too large to
	 * draw) takes its advance and no ink, so that one glyph does not stop
	 * the page.  It is cached as that, and not read again.
	 */
	broken = 0;
	if (error != 0) {
		memset(&measured, 0, sizeof(measured));
		broken = 1;
	}

	/* The advance at the fractional size, from the design units. */
	error = font_design_advance(face, index, size, &entry->glyph.advance_units);
	if (error != 0)
		return error;
	advance = measured.advance;
	if (broken)
		advance = (entry->glyph.advance_units + 32) / 64;

	/* A space drawn as the face's space (it lacks the character) is as wide as the character is. */
	space = font_space_of(code_point);
	if (space != NULL && truetype_glyph_index(face->face, code_point) == 0) {
		units = space->of_space ? (float)entry->glyph.advance_units : font->size * 64.0f;
		entry->glyph.advance_units = (int32_t)(units * (float)space->numerator / (float)space->denominator + 0.5f);
		advance = (entry->glyph.advance_units + 32) / 64;
	}

	/* A default ignorable code point takes no width and has no ink, as a glyph of a face scaled to nothing does. */
	if (text_ignorable(code_point) || size == 0.0f) {
		entry->glyph.advance_units = 0;
		advance = 0;
		measured.width = 0;
	}

	/* The whole pixels an emboldened glyph's ink and its outline reach out on each side (its advance stays the face's). */
	margin = ((font_embolden(pixels, entry) + 255) >> 8) + ((font_stroke_radius(entry) + 255) >> 8);

	/*
	 * Records it; the box of a glyph with ink is its outline's with the
	 * emboldening's and the drawn outline's margin on every side, and a
	 * pixel wider (a column the drawn bitmap keeps empty).
	 */
	entry->glyph.face = face_index;
	entry->glyph.waiting = waiting;
	entry->glyph.index = index;
	entry->glyph.advance = advance;
	entry->glyph.width = 0;
	entry->glyph.height = 0;
	if (measured.width > 0 && measured.height > 0) {
		entry->glyph.width = (int)measured.width + 2 * margin + 1;
		entry->glyph.height = (int)measured.height + 2 * margin;
	}
	entry->glyph.left = measured.left - margin;
	entry->glyph.top = measured.top + margin;
	entry->glyph.bitmap = NULL;

	/* Succeeded: the entry is measured. */
	return 0;
}

/*
 * Measures a glyph of the colour emoji face: its box and place are its
 * picture's at the drawn size, its advance the face's at the fractional size.
 * An outlined run draws no picture, and a glyph that cannot be read takes its
 * advance and no picture.
 */
static int
font_measure_color(
	struct text_system *system,
	const struct text_font *font,
	unsigned index,
	int face_index,
	int waiting,
	int bold,
	struct text_glyph_entry *entry)
{
	struct truetype_design_metrics design;
	struct truetype_color_glyph found;
	struct kl_color_image image;
	struct text_face *face;
	float size;
	unsigned pixels;
	int design_advance;
	int broken;
	int error;

	/* The picture's box at the face's whole size. */
	face = &system->faces[face_index];
	pixels = font_face_pixels(system, face_index, font);
	size = text_face_size(system, face_index, font);
	error = kl_color_glyph_metrics(face->face, index, pixels, &image);
	if (error == ENOMEM)
		return error;
	broken = 0;
	if (error != 0) {
		memset(&image, 0, sizeof(image));
		broken = 1;
	}

	/* The advance at the fractional size, from the picture's strike; a glyph with no picture takes its design advance. */
	entry->glyph.advance_units = 0;
	error = ENOENT;
	if (!broken)
		error = truetype_color_glyph(face->face, index, &found);
	if (error == 0 && found.ppem != 0U) {
		entry->glyph.advance_units = (int32_t)((float)found.advance * size * 64.0f / (float)found.ppem + 0.5f);
	} else {
		error = truetype_design_metrics(face->face, &design);
		if (error != 0)
			return error;
		error = truetype_glyph_design_advance(face->face, index, &design_advance);
		if (error == ENOMEM)
			return error;
		if (error != 0)
			design_advance = 0;
		entry->glyph.advance_units = (int32_t)((float)design_advance * size * 64.0f / (float)design.units_per_em + 0.5f);
	}

	/* Records it; an outlined run paints no picture, so it has no box. */
	entry->bold_face = 0;
	entry->glyph.face = face_index;
	entry->glyph.waiting = waiting;
	entry->glyph.index = index;
	entry->glyph.advance = (entry->glyph.advance_units + 32) / 64;
	entry->glyph.bold = bold;
	entry->glyph.width = image.width;
	entry->glyph.height = image.height;
	if (entry->stroke != 0U) {
		entry->glyph.width = 0;
		entry->glyph.height = 0;
	}
	entry->glyph.left = image.left;
	entry->glyph.top = image.top;
	entry->glyph.bitmap = NULL;
	entry->glyph.colored = 1;

	/* Succeeded: the entry is measured. */
	return 0;
}

/* Decodes a measured colour glyph's picture at its box's size; one that cannot be decoded keeps its box with no picture. */
static int
font_draw_color(
	struct text_system *system,
	const struct text_font *font,
	struct text_glyph_entry *entry)
{
	struct kl_color_image image;
	struct text_face *face;
	unsigned pixels;
	size_t size;
	int error;

	/* The picture, decoded and scaled to the face's whole size. */
	face = &system->faces[entry->glyph.face];
	pixels = font_face_pixels(system, entry->glyph.face, font);
	error = kl_color_glyph(face->face, entry->glyph.index, pixels, &image);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* A picture whose size is not the box's measured is not drawn. */
	if (image.width != entry->glyph.width || image.height != entry->glyph.height) {
		free(image.pixels);
		return 0;
	}

	/* Publishes the words as the glyph's bitmap. */
	size = (size_t)image.width * (size_t)image.height * 4U;
	entry->pixels = (uint8_t *)(void *)image.pixels;
	entry->pixel_bytes = size;
	system->cache_bytes += size;
	wb_stats_memory_add(WB_MEMORY_FONT, (int64_t)size);
	entry->glyph.bitmap = entry->pixels;

	/* Succeeded: the glyph has its picture. */
	return 0;
}

/*
 * Measures a glyph drawn from colour layers: its box is the one round all the
 * layers' boxes (none when it would be larger than a picture is drawn), its
 * advance the glyph's own.  A layer the face cannot outline is passed over,
 * and an outlined run paints no picture.
 */
static int
font_measure_layers(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	unsigned index,
	int face_index,
	int waiting,
	unsigned first,
	unsigned count,
	struct text_glyph_entry *entry)
{
	struct truetype_glyph measured;
	struct text_face *face;
	unsigned layer;
	unsigned record;
	unsigned pixels;
	float size;
	int left;
	int top;
	int right;
	int bottom;
	int found;
	int width;
	int height;
	int error;

	/* The layers are outlines at the face's whole size, never emboldened. */
	face = &system->faces[face_index];
	size = text_face_size(system, face_index, font);
	pixels = font_face_pixels(system, face_index, font);
	error = truetype_set_bold(face->face, 0);
	if (error == 0)
		error = font_set_slant(face, entry->glyph.slant, 0U);
	if (error == 0)
		error = truetype_set_pixel_size(face->face, pixels);
	if (error != 0)
		return error;

	/* The box round the layers that have ink. */
	found = 0;
	left = 0;
	top = 0;
	right = 0;
	bottom = 0;
	for (layer = 0U; layer < count; layer++) {
		(void)text_layer_color(&face->bytes->data, &face->layers, first + layer, 0U, 0U, text_palette_get(TEXT_PALETTE_NORMAL), &record);
		error = truetype_glyph_metrics(face->face, record, &measured);
		if (error == ENOMEM)
			return error;
		if (error != 0 || measured.width <= 0 || measured.height <= 0)
			continue;
		if (!found || measured.left < left)
			left = measured.left;
		if (!found || measured.top > top)
			top = measured.top;
		if (!found || measured.left + (int)measured.width > right)
			right = measured.left + (int)measured.width;
		if (!found || measured.top - (int)measured.height < bottom)
			bottom = measured.top - (int)measured.height;
		found = 1;
	}
	width = right - left;
	height = top - bottom;
	if (width > FONT_LAYERS_MAX || height > FONT_LAYERS_MAX) {
		width = 0;
		height = 0;
	}

	/* The advance is the glyph's own, not the layers'. */
	error = font_design_advance(face, index, size, &entry->glyph.advance_units);
	if (error != 0)
		return error;

	/* A default ignorable code point, and a face scaled to nothing, take no width and have no ink. */
	if (text_ignorable(code_point) || size == 0.0f) {
		entry->glyph.advance_units = 0;
		width = 0;
		height = 0;
	}

	/* Records it; an outlined run paints no picture, so it has no box. */
	entry->bold_face = 0;
	entry->glyph.face = face_index;
	entry->glyph.waiting = waiting;
	entry->glyph.index = index;
	entry->glyph.advance = (entry->glyph.advance_units + 32) / 64;
	entry->glyph.bold = 0;
	entry->glyph.width = width;
	entry->glyph.height = height;
	if (entry->stroke != 0U) {
		entry->glyph.width = 0;
		entry->glyph.height = 0;
	}
	entry->glyph.left = left;
	entry->glyph.top = top;
	entry->glyph.bitmap = NULL;
	entry->glyph.colored = 1;

	/* Succeeded: the entry is measured. */
	return 0;
}

/* Draws a measured glyph's colour layers one over another into its box, as premultiplied words. */
static int
font_draw_layers(
	struct text_system *system,
	const struct text_font *font,
	struct text_glyph_entry *entry)
{
	struct truetype_glyph measured;
	struct text_face *face;
	uint32_t *words;
	uint8_t *cover;
	uint32_t color;
	uint32_t ink;
	size_t pixel_count;
	size_t size;
	unsigned layer;
	unsigned record;
	unsigned count;
	unsigned first;
	unsigned pixels;
	const struct text_palette *chosen;
	unsigned palette;
	int width;
	int height;
	int x;
	int y;
	int error;

	/* The picture and the coverage one layer is drawn into first. */
	width = entry->glyph.width;
	height = entry->glyph.height;
	pixel_count = (size_t)width * (size_t)height;
	size = pixel_count * sizeof(*words);
	words = calloc(pixel_count, sizeof(*words));
	if (words == NULL)
		return ENOMEM;
	cover = malloc(pixel_count);
	if (cover == NULL) {
		free(words);
		return ENOMEM;
	}

	/* The face as its measure used it, and the glyph's layers. */
	face = &system->faces[entry->glyph.face];
	pixels = font_face_pixels(system, entry->glyph.face, font);
	first = 0U;
	count = text_layers_of(&face->bytes->data, &face->layers, entry->glyph.index, &first);
	error = truetype_set_bold(face->face, 0);
	if (error == 0)
		error = font_set_slant(face, entry->glyph.slant, 0U);
	if (error == 0)
		error = truetype_set_pixel_size(face->face, pixels);
	if (error != 0)
		count = 0U;

	/* The text's colour, black when none was decided. */
	ink = font->ink;
	if (ink == 0U)
		ink = 0xff000000U;

	/* The palette of the glyph's family, as this face numbers it. */
	chosen = text_palette_get((unsigned)entry->glyph.palette);
	palette = text_layers_palette(&face->bytes->data, &face->layers, chosen);

	/* Each layer over the ones before it. */
	for (layer = 0U; layer < count && error != ENOMEM; layer++) {
		color = text_layer_color(&face->bytes->data, &face->layers, first + layer, ink, palette, chosen, &record);
		if ((color >> 24) == 0U)
			continue;

		/* The layer's box, which lies inside the picture's (a layer that does not is passed over). */
		error = truetype_glyph_metrics(face->face, record, &measured);
		if (error != 0 || measured.width <= 0 || measured.height <= 0)
			continue;
		x = measured.left - entry->glyph.left;
		y = entry->glyph.top - measured.top;
		if (x < 0 || y < 0 || x + (int)measured.width > width || y + (int)measured.height > height)
			continue;

		/* Its coverage, then its colour through that onto the picture. */
		memset(cover, 0, pixel_count);
		error = truetype_render_glyph(face->face, record, &measured, cover, measured.width, pixel_count);
		if (error != 0)
			continue;
		font_layer_blend(words + (size_t)y * (size_t)width + (size_t)x, (size_t)width, cover, measured.width, measured.height, color);
	}
	free(cover);

	/* Only running out of memory fails; a layer that cannot be drawn is left out. */
	if (error == ENOMEM) {
		free(words);
		return ENOMEM;
	}

	/* Publishes the words as the glyph's bitmap. */
	entry->pixels = (uint8_t *)(void *)words;
	entry->pixel_bytes = size;
	system->cache_bytes += size;
	wb_stats_memory_add(WB_MEMORY_FONT, (int64_t)size);
	entry->glyph.bitmap = entry->pixels;

	/* Succeeded: the glyph has its picture. */
	return 0;
}

/* Puts a straight colour through a layer's coverage over premultiplied words (each channel rounded). */
static void
font_layer_blend(
	uint32_t *words,
	size_t stride,
	const uint8_t *cover,
	unsigned width,
	unsigned height,
	uint32_t color)
{
	uint32_t *word;
	uint32_t under;
	uint32_t over;
	unsigned x;
	unsigned y;
	unsigned alpha;
	unsigned shift;
	unsigned channel;

	/* Every covered pixel of the layer. */
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			alpha = ((unsigned)cover[(size_t)y * width + x] * (unsigned)(color >> 24) + 127U) / 255U;
			if (alpha == 0U)
				continue;
			word = words + (size_t)y * stride + x;
			under = *word;
			over = (uint32_t)alpha << 24;

			/* Red, green and blue, premultiplied by the alpha, over what is under them. */
			for (shift = 0U; shift < 24U; shift += 8U) {
				channel = (((color >> shift) & 0xffU) * alpha + 127U) / 255U;
				channel += (((under >> shift) & 0xffU) * (255U - alpha) + 127U) / 255U;
				if (channel > 255U)
					channel = 255U;
				over |= (uint32_t)channel << shift;
			}

			/* And the alpha itself. */
			channel = ((under >> 24) * (255U - alpha) + 127U) / 255U;
			over += (uint32_t)channel << 24;
			*word = over;
		}
	}
}

/* The advance of a glyph at a size in 1/64 pixels, from the face's design units (none when the face gives the glyph none). */
static int
font_design_advance(
	const struct text_face *face,
	unsigned index,
	float size,
	int32_t *units)
{
	struct truetype_design_metrics design;
	int design_advance;
	int error;

	/* The design units of the face. */
	error = truetype_design_metrics(face->face, &design);
	if (error != 0)
		return error;
	error = truetype_glyph_design_advance(face->face, index, &design_advance);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		design_advance = 0;

	/* Succeeded: the advance at the fractional size. */
	*units = (int32_t)((float)design_advance * size * 64.0f / (float)design.units_per_em + 0.5f);
	return 0;
}

/* Draws a measured glyph's coverage bitmap into the box its measure gave, emboldened when bold without a bold face. */
static int
font_draw(
	struct text_system *system,
	const struct text_font *font,
	struct text_glyph_entry *entry)
{
	struct truetype_glyph measured;
	struct text_face *face;
	uint8_t *pixels;
	uint8_t *copy;
	size_t stride;
	size_t size;
	size_t offset;
	unsigned face_pixels;
	int radius;
	int margin;
	int width;
	int height;
	int wider;
	int taller;
	int x;
	int y;
	int error;

	/* An empty glyph (a space) has no pixels. */
	entry->drawn = 1;
	width = entry->glyph.width;
	height = entry->glyph.height;
	if (width <= 0 || height <= 0)
		return 0;

	/* A colour glyph is a picture: the emoji face's own, or one drawn from a face's colour layers. */
	if (entry->glyph.colored) {
		if (entry->glyph.face == TEXT_FACE_EMOJI)
			error = font_draw_color(system, font, entry);
		else
			error = font_draw_layers(system, font, entry);
		if (error != 0)
			return error;

		/* Succeeded: the glyph has its picture, or none that can be drawn. */
		return 0;
	}

	/* Draws the outline inside the box, past the emboldening's and the drawn outline's margin on the left and the top. */
	face_pixels = font_face_pixels(system, entry->glyph.face, font);
	radius = font_embolden(face_pixels, entry);
	margin = ((radius + 255) >> 8) + ((font_stroke_radius(entry) + 255) >> 8);
	stride = (size_t)width;
	size = stride * (size_t)height;
	offset = (size_t)margin * stride + (size_t)margin;
	pixels = calloc(size, 1);
	if (pixels == NULL)
		return ENOMEM;
	face = &system->faces[entry->glyph.face];
	error = truetype_set_bold(face->face, entry->bold_face);
	if (error == 0)
		error = font_set_slant(face, entry->glyph.slant, entry->phase);
	if (error == 0)
		error = truetype_set_pixel_size(face->face, face_pixels);
	if (error == 0)
		error = truetype_render_glyph(face->face, entry->glyph.index, &measured, pixels + offset, stride, size - offset);

	/* A glyph that cannot be drawn keeps its box, with no ink (as font_measure's); only running out of memory fails. */
	if (error == ENOMEM) {
		free(pixels);
		return error;
	}

	/*
	 * Emboldens it (not a glyph of the bold face): its strokes get wider by whole pixels, so that an edge on a pixel's
	 * border stays sharp; a horizontal one only when that is a pixel or more, which leaves the gaps of a dense glyph.
	 */
	if (radius > 0) {
		copy = malloc((size_t)(width > height ? width : height));
		if (copy == NULL) {
			free(pixels);
			return ENOMEM;
		}
		wider = (2 * radius + 128) >> 8;
		if (wider < 1)
			wider = 1;
		taller = (2 * radius) >> 8;
		for (y = 0; y < height; y++)
			font_widen(pixels + (size_t)y * stride, 1U, width - 1, wider / 2, wider - wider / 2, copy);
		for (x = 0; x < width - 1 && taller > 0; x++)
			font_widen(pixels + (size_t)x, stride, height, taller - taller / 2, taller / 2, copy);
		free(copy);
	}

	/* A glyph drawn as its outline keeps only the band about its edges. */
	if (font_stroke_radius(entry) > 0) {
		error = font_stroke(pixels, width, height, font_stroke_radius(entry));
		if (error != 0) {
			free(pixels);
			return error;
		}
	}

	/* Publishes the bitmap: its stride is the glyph's width, which the measure already made one pixel wider than the ink. */
	entry->pixels = pixels;
	entry->pixel_bytes = size;
	system->cache_bytes += size;
	wb_stats_memory_add(WB_MEMORY_FONT, (int64_t)size);
	entry->glyph.bitmap = pixels;

	/* Succeeded: the glyph has its bitmap. */
	return 0;
}

/*
 * How far each edge of a glyph drawn bold without a bold face moves out, in
 * 1/256 pixels (0 for another glyph; font_draw rounds the two edges of a
 * stroke to whole pixels): half a stroke of 1/24 of the em at 9
 * pixels and below, of 1/32 at 36 and above, and in proportion between.
 */
static int
font_embolden(
	unsigned pixels,
	const struct text_glyph_entry *entry)
{
	float size;
	float ratio;

	/* Only a bold glyph its face's bold companion does not have. */
	if (!entry->glyph.bold || entry->bold_face)
		return 0;

	/* The stroke's share of the em at the drawn size. */
	size = (float)pixels;
	ratio = 1.0f / 24.0f;
	if (size >= 36.0f)
		ratio = 1.0f / 32.0f;
	else if (size > 9.0f)
		ratio = 1.0f / 24.0f + (size - 9.0f) * (1.0f / 32.0f - 1.0f / 24.0f) / 27.0f;

	/* Half the stroke, on each side. */
	return (int)(size * ratio * 128.0f + 0.5f);
}

/* The whole pixel size a face's glyphs of a font are drawn at: the font's, or its size-adjusted size rounded as the font's is. */
static unsigned
font_face_pixels(
	const struct text_system *system,
	int face,
	const struct text_font *font)
{
	float size;

	/* A face that scales nothing keeps the font's own whole size. */
	size = text_face_size(system, face, font);
	if (size == font->size)
		return font->pixels;

	/* Rounded, no smaller than the smallest drawn. */
	size += 0.5f;
	if (size < (float)FONT_PIXELS_MIN)
		size = (float)FONT_PIXELS_MIN;
	if (size > (float)FONT_PIXELS_MAX)
		size = (float)FONT_PIXELS_MAX;
	return (unsigned)size;
}

/*
 * Sets probe to the font a glyph of font is found with: the font itself, or,
 * past the rasterizer's size, the font at FONT_PIXELS_MAX with its outline
 * thinned alike.  Reports how many times larger font is than probe.
 */
static float
font_probe(
	const struct text_font *font,
	struct text_font *probe)
{
	float ratio;
	float stroke;
	unsigned largest;

	/* A size the rasterizer draws is asked for as it is. */
	*probe = *font;
	if (font->size <= (float)FONT_PIXELS_MAX)
		return 1.0f;

	/* A larger one is asked for at the largest size, or a smaller one whose adjusted faces stay under it. */
	largest = FONT_PIXELS_MAX;
	if (font->font_adjust_metric != TEXT_FONT_ADJUST_NONE)
		largest = FONT_PROBE_ADJUSTED_PIXELS;
	ratio = font->size / (float)largest;
	probe->size = (float)largest;
	probe->pixels = largest;

	/* The outline keeps its share of the letter, and stays one. */
	if (probe->stroke != 0U) {
		stroke = (float)probe->stroke / ratio + 0.5f;
		if (stroke < 1.0f)
			stroke = 1.0f;
		probe->stroke = (unsigned)stroke;
	}

	/* Succeeded: the font to measure and the factor. */
	return ratio;
}

/* Turns the measures of a glyph into those of the same glyph ratio times larger; it has no bitmap. */
static void
font_glyph_enlarge(
	struct text_glyph *glyph,
	float ratio)
{
	float left;
	float right;
	float top;
	float bottom;

	/* The advances. */
	glyph->advance_units = (int32_t)lroundf((float)glyph->advance_units * ratio);
	glyph->advance = (int)lroundf((float)glyph->advance * ratio);

	/* The box of the ink (top is up from the baseline), rounded outwards. */
	if (glyph->width > 0 && glyph->height > 0) {
		left = floorf((float)glyph->left * ratio);
		right = ceilf((float)(glyph->left + glyph->width) * ratio);
		top = ceilf((float)glyph->top * ratio);
		bottom = floorf((float)(glyph->top - glyph->height) * ratio);
		glyph->left = (int)left;
		glyph->top = (int)top;
		glyph->width = (int)(right - left);
		glyph->height = (int)(top - bottom);
	}

	/* What draws it draws the smaller glyph enlarged. */
	glyph->bitmap = NULL;
}

/*
 * Moves the glyph of a tone mark of Thai or Lao up, until its foot stands a
 * little over the tallest vowel mark of its script.  A font that draws the
 * mark that high already, and one that takes the two from different faces,
 * leaves it where it is.
 */
static void
font_glyph_raise(
	struct text_system *system,
	const struct text_font *font,
	uint32_t mark,
	struct text_glyph *glyph)
{
	struct text_glyph vowel;
	int foot;
	int clear;
	int error;

	/* The vowel mark's box, in the font the tone mark is drawn with. */
	error = text_glyph(system, font, truetype_tone_vowel(mark), 0, &vowel);
	if (error != 0 || vowel.index == 0U || vowel.face != glyph->face)
		return;

	/* A mark with no ink has no box to measure. */
	if (vowel.height <= 0 || glyph->height <= 0)
		return;

	/* The foot belongs over the vowel's top by a thirteenth of the size, the room a Thai font leaves. */
	foot = glyph->top - glyph->height;
	clear = vowel.top + (int)(font->size / 13.0f + 0.5f);
	if (foot < clear)
		glyph->top += clear - foot;
}

/* Half the width of the outline a glyph is drawn as, in 1/256 pixels (0: its ink), at most FONT_STROKE_RADIUS_MAX. */
static int
font_stroke_radius(
	const struct text_glyph_entry *entry)
{
	unsigned radius;

	/* Half the width, rounded up, within the bound. */
	radius = (entry->stroke + 1U) / 2U;
	if (radius > (unsigned)FONT_STROKE_RADIUS_MAX)
		radius = (unsigned)FONT_STROKE_RADIUS_MAX;
	return (int)radius;
}

/*
 * Turns a glyph's coverage (width by height, its last column empty) into
 * the band of an outline radius 1/256 pixels to each side of its edges:
 * what the ink spread out by the radius covers, less what the ink shrunk
 * in by the radius (the uncovered part spread out) still covers.
 */
static int
font_stroke(
	uint8_t *pixels,
	int width,
	int height,
	int radius)
{
	uint8_t *inner;
	uint8_t *copy;
	size_t size;
	size_t index;
	int x;
	int y;

	/* The uncovered part, and a line's room. */
	size = (size_t)width * (size_t)height;
	inner = malloc(size);
	copy = malloc((size_t)(width > height ? width : height));
	if (inner == NULL || copy == NULL) {
		free(inner);
		free(copy);
		return ENOMEM;
	}
	for (index = 0; index < size; index++)
		inner[index] = (uint8_t)(255U - pixels[index]);

	/* Both spread out, along the rows and then the columns (the empty last column stays as it is). */
	for (y = 0; y < height; y++) {
		font_spread(pixels + (size_t)y * (size_t)width, 1U, width - 1, radius, copy);
		font_spread(inner + (size_t)y * (size_t)width, 1U, width - 1, radius, copy);
	}
	for (x = 0; x < width - 1; x++) {
		font_spread(pixels + (size_t)x, (size_t)width, height, radius, copy);
		font_spread(inner + (size_t)x, (size_t)width, height, radius, copy);
	}

	/* The band: the spread ink less the shrunk ink (255 less the spread uncovered part). */
	for (index = 0; index < size; index++) {
		if (pixels[index] + inner[index] > 255)
			pixels[index] = (uint8_t)(pixels[index] + inner[index] - 255);
		else
			pixels[index] = 0;
	}
	free(inner);
	free(copy);

	/* Succeeded: the glyph is its outline. */
	return 0;
}

/*
 * Spreads a line of coverage (count pixels, step bytes apart) by radius
 * 1/256 pixels each way: each pixel becomes the strongest within the whole
 * pixels of the radius, moved toward the stronger of the next two by the
 * part of a pixel left over.  copy holds count bytes.
 */
static void
font_spread(
	uint8_t *line,
	size_t step,
	int count,
	int radius,
	uint8_t *copy)
{
	int whole;
	int value;
	int next;
	int k;
	int x;

	/* The line as it was. */
	for (x = 0; x < count; x++)
		copy[x] = line[(size_t)x * step];

	/* Each pixel, from the line as it was. */
	whole = radius >> 8;
	for (x = 0; x < count; x++) {
		value = 0;
		for (k = x - whole; k <= x + whole; k++) {
			if (k >= 0 && k < count && copy[k] > value)
				value = copy[k];
		}
		next = 0;
		k = x - whole - 1;
		if (k >= 0)
			next = copy[k];
		k = x + whole + 1;
		if (k < count && copy[k] > next)
			next = copy[k];
		if (next > value)
			value += ((next - value) * (radius & 255) + 128) >> 8;
		line[(size_t)x * step] = (uint8_t)value;
	}
}

/*
 * Widens a line of coverage (count pixels, step bytes apart) by whole
 * pixels, before toward its start and after toward its end: each pixel
 * becomes the strongest that reaches it.  copy holds count bytes.
 */
static void
font_widen(
	uint8_t *line,
	size_t step,
	int count,
	int before,
	int after,
	uint8_t *copy)
{
	int value;
	int k;
	int x;

	/* The line as it was. */
	for (x = 0; x < count; x++)
		copy[x] = line[(size_t)x * step];

	/* Each pixel, from the line as it was. */
	for (x = 0; x < count; x++) {
		value = 0;
		for (k = x - after; k <= x + before; k++) {
			if (k >= 0 && k < count && copy[k] > value)
				value = copy[k];
		}
		line[(size_t)x * step] = (uint8_t)value;
	}
}

/* Reads a 16-bit value of a MATH table, 0 past its end. */
static unsigned
font_math_u16(
	const unsigned char *table,
	size_t length,
	size_t at)
{
	if (at >= length || length - at < 2U)
		return 0;

	/* Big-endian. */
	return ((unsigned)table[at] << 8) | (unsigned)table[at + 1U];
}

/* Finds a glyph in a coverage table of a MATH table: 1 with its place in place, else 0. */
static int
font_math_covered(
	const unsigned char *table,
	size_t length,
	size_t at,
	unsigned glyph,
	unsigned *place)
{
	unsigned format;
	unsigned count;
	unsigned index;
	unsigned first;
	unsigned last;

	/* Format 1 lists glyphs, format 2 ranges of them with the place of each range's first. */
	format = font_math_u16(table, length, at);
	count = font_math_u16(table, length, at + 2U);
	for (index = 0; index < count; index++) {
		if (format == 1U) {
			first = font_math_u16(table, length, at + 4U + 2U * (size_t)index);
			if (first != glyph)
				continue;
			*place = index;
			return 1;
		}
		if (format != 2U)
			break;
		first = font_math_u16(table, length, at + 4U + 6U * (size_t)index);
		last = font_math_u16(table, length, at + 6U + 6U * (size_t)index);
		if (glyph < first || glyph > last)
			continue;
		*place = font_math_u16(table, length, at + 8U + 6U * (size_t)index) + (glyph - first);
		return 1;
	}

	/* Not covered. */
	return 0;
}

/*
 * Makes the shape of target pixels from an assembly's parts, the extenders
 * repeated as few times as reach it with the least overlap and the overlaps
 * then grown to meet it.  Leaves the shape as it is when the parts cannot
 * make one.
 */
static void
font_math_assemble(
	const unsigned char *table,
	size_t length,
	size_t parts,
	unsigned overlap,
	float scale,
	float target,
	struct text_math_shape *shape)
{
	size_t at;
	unsigned count;
	unsigned index;
	unsigned start;
	unsigned end;
	unsigned connector;
	unsigned flags;
	unsigned least_connector;
	int fixed_count;
	int grown_count;
	int total;
	int repeat;
	float fixed;
	float grown;
	float least;
	float most;
	float height;
	float between;
	float times;
	float step;

	/* The parts from the bottom up: an italic correction, the count, then ten bytes a part. */
	count = font_math_u16(table, length, parts + 4U);
	if (count == 0U || count > TEXT_MATH_PARTS)
		return;

	/*
	 * The heights of the parts that stay and of those that repeat, and the
	 * most they can lie over each other: the shortest connector between two,
	 * the outer side of an end part not counted.  An extender's two sides
	 * are alike, so the longer of them is taken (some fonts write the outer
	 * side of an end extender as none).
	 */
	fixed = 0.0f;
	grown = 0.0f;
	fixed_count = 0;
	grown_count = 0;
	least_connector = 0xffffU;
	for (index = 0; index < count; index++) {
		at = parts + 6U + 10U * (size_t)index;
		start = font_math_u16(table, length, at + 2U);
		end = font_math_u16(table, length, at + 4U);
		height = (float)font_math_u16(table, length, at + 6U) * scale;
		flags = font_math_u16(table, length, at + 8U);
		if ((flags & 1U) != 0U) {
			grown += height;
			grown_count++;
			connector = start > end ? start : end;
		} else {
			fixed += height;
			fixed_count++;
			connector = start < end ? start : end;
			if (index == 0U)
				connector = end;
			if (index + 1U == count)
				connector = start;
		}
		if (connector < least_connector)
			least_connector = connector;
	}
	least = (float)overlap * scale;
	most = (float)least_connector * scale;
	step = grown - least * (float)grown_count;
	if (most < least || grown_count == 0 || step <= 0.0f)
		return;

	/* The fewest repeats that reach the target with the least overlap. */
	times = (target - fixed + least * (float)(fixed_count - 1)) / step;
	repeat = 0;
	if (times > 4096.0f)
		repeat = 4096;
	else if (times > 0.0f)
		repeat = (int)ceilf(times);
	total = fixed_count + repeat * grown_count;
	if (total == 0) {
		repeat = 1;
		total = grown_count;
	}

	/* The overlaps that make the height just the target. */
	between = least;
	if (total > 1) {
		between = (fixed + (float)repeat * grown - target) / (float)(total - 1);
		if (between < least)
			between = least;
		if (between > most)
			between = most;
	}

	/* The assembly. */
	shape->count = (int)count;
	shape->repeat = repeat;
	shape->overlap = between;
	shape->size = fixed + (float)repeat * grown - between * (float)(total - 1);
	for (index = 0; index < count; index++) {
		at = parts + 6U + 10U * (size_t)index;
		shape->part[index].glyph = TEXT_GLYPH_NUMBERED + font_math_u16(table, length, at);
		shape->part[index].length = (float)font_math_u16(table, length, at + 6U) * scale;
		shape->part[index].extender = (int)(font_math_u16(table, length, at + 8U) & 1U);
	}
}

/*
 * Finds a table of a font file by its tag in the table directory, when it
 * lies inside the file with at least length bytes; NULL otherwise.
 */
static const unsigned char *
font_table(
	const struct wb_buffer *data,
	const char *tag,
	size_t length)
{
	return text_font_table(data, tag, length, NULL);
}

/* Tells whether a layer of a face takes the text's colour. */
int
text_face_inks(
	const struct text_system *system,
	int face)
{
	int open;

	/* A face that is not open has no layers. */
	if (face < 0 || face >= TEXT_FACES)
		return 0;
	open = portable_atomic_load(&system->faces[face].open, PORTABLE_ACQUIRE);
	if (!open)
		return 0;

	/* Succeeded: what its layer records say. */
	return system->faces[face].layers.inks;
}

/*
 * Finds a table of a font file by its tag and reports its bounded length
 * within the file buffer; NULL when absent, shorter than min_length, or
 * outside the buffer.
 */
const unsigned char *
text_font_table(
	const struct wb_buffer *data,
	const char *tag,
	size_t min_length,
	size_t *table_length)
{
	const unsigned char *bytes;
	const unsigned char *record;
	size_t count;
	size_t index;
	size_t offset;
	size_t size;
	size_t available;
	int differs;

	/* The directory's count of tables, after the four byte version. */
	bytes = data->data;
	if (data->length < 12U)
		return NULL;
	count = ((size_t)bytes[4] << 8) | (size_t)bytes[5];

	/* Each record: the tag, a checksum, the offset and the length. */
	for (index = 0; index < count; index++) {
		record = bytes + 12U + index * 16U;
		if (12U + (index + 1U) * 16U > data->length)
			return NULL;
		differs = memcmp(record, tag, 4U);
		if (differs != 0)
			continue;

		/* The table, when it is inside the file and long enough. */
		offset = ((size_t)record[8] << 24) | ((size_t)record[9] << 16) | ((size_t)record[10] << 8) | (size_t)record[11];
		size = ((size_t)record[12] << 24) | ((size_t)record[13] << 16) | ((size_t)record[14] << 8) | (size_t)record[15];
		if (offset > data->length)
			return NULL;
		available = data->length - offset;
		if (size > available)
			size = available;
		if (size < min_length)
			return NULL;
		if (table_length != NULL)
			*table_length = size;

		/* The table's first byte. */
		return bytes + offset;
	}

	/* The file has no such table. */
	return NULL;
}

/* Takes a hold on a font file's bytes and opens its first face. */
static int
font_open_face(
	struct text_face *face,
	const char *path,
	int mapped)
{
	int error;

	/* The file's bytes, read once for the process. */
	error = font_file_get(path, mapped, &face->bytes);
	if (error != 0) {
		face->bytes = NULL;
		return error;
	}

	/* Opens the face; the data stays with it. */
	error = truetype_open(face->bytes->data.data, face->bytes->data.length, 0, &face->face);
	if (error != 0) {
		text_bytes_release(face->bytes);
		face->bytes = NULL;
		return error;
	}

	/* Succeeded: the face is open (a thread that finds it open finds its face too). */
	face->adjust = font_unadjusted;
	portable_atomic_store(&face->open, 1, PORTABLE_RELEASE);
	return 0;
}

/*
 * Takes a hold on the bytes of a bundled font's file for a local() source: the
 * file is kept for the process and shared with the text systems that open it.
 */
int
text_local_bytes(
	const char *path,
	struct text_bytes **bytes)
{
	return font_file_get(path, 1, bytes);
}

/*
 * Takes a hold on the bytes of a font file.  The first request for a path
 * reads the file into the process's table, which keeps the bytes for the
 * life of the program; the others share them.  A path the table has no
 * room for (or cannot take) is read for the caller alone.
 */
static int
font_file_get(
	const char *path,
	int mapped,
	struct text_bytes **bytes)
{
	struct text_bytes *made;
	char *copy;
	size_t length;
	size_t index;
	int locked;
	int different;
	int error;

	/* The table is used under its lock; a lock that cannot be taken leaves the file to the caller alone. */
	locked = 0;
	error = wb_static_mutex_lock(&font_files_lock);
	if (error == 0)
		locked = 1;

	/* Looks for the path among the files already read. */
	if (locked) {
		for (index = 0; index < font_file_count; index++) {
			different = strcmp(font_files[index].path, path);
			if (different != 0)
				continue;

			/* One hold more for the caller; the table keeps its own. */
			portable_atomic_fetch_add(&font_files[index].bytes->refs, 1U, PORTABLE_RELAXED);
			*bytes = font_files[index].bytes;
			wb_static_mutex_unlock(&font_files_lock);

			/* Succeeded: the file's bytes are shared. */
			return 0;
		}
	}

	/* Not read yet: reads it, which the table's lock holds up only once for each path. */
	error = font_file_read(path, mapped, &made);
	if (error != 0) {
		if (locked)
			wb_static_mutex_unlock(&font_files_lock);

		/* A file that cannot be read stays out of the table; the next request reads it again. */
		return error;
	}

	/* Puts it in the table when there is room for it and its path; the table's hold is the second. */
	if (locked && font_file_count < FONT_FILES) {
		length = strlen(path);
		copy = malloc(length + 1U);
		if (copy != NULL) {
			memcpy(copy, path, length + 1U);
			font_files[font_file_count].path = copy;
			font_files[font_file_count].bytes = made;
			font_file_count++;
			portable_atomic_fetch_add(&made->refs, 1U, PORTABLE_RELAXED);
		}
	}
	if (locked)
		wb_static_mutex_unlock(&font_files_lock);

	/* Succeeded: the caller holds the bytes. */
	*bytes = made;
	return 0;
}

/*
 * Reads a font file into bytes held once and counts it as the process's font
 * memory.  With mapped the file is mapped read-only instead of copied (its
 * pages are not the process's font memory, so they are not counted); a file
 * that cannot be mapped is read as any other.
 */
static int
font_file_read(
	const char *path,
	int mapped,
	struct text_bytes **bytes)
{
	struct text_bytes *made;
	void *view;
	size_t length;
	int error;

	/* The record of the bytes, held once by the caller. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->refs = 1U;
	wb_buffer_init(&made->data);

	/* Maps the file where that was asked for and can be done. */
	if (mapped) {
		error = wb_os_file_map(path, &view, &length);
		if (error == 0) {
			made->data.data = view;
			made->data.length = length;
			made->data.capacity = length;
			made->mapped = 1;

			/* Succeeded: the file's pages are the bytes. */
			*bytes = made;
			return 0;
		}
	}

	/* Reads the file. */
	error = wb_file_read(path, &made->data);
	if (error != 0) {
		text_bytes_release(made);
		return error;
	}
	font_bytes_count(made);

	/* Succeeded: the bytes are read and counted. */
	*bytes = made;
	return 0;
}

/*
 * Opens the fallback font, once, when a character first needs it: the file
 * is the process's, so this costs a face and no file read after the first
 * system.  A fallback that does not open stays absent.
 */
static void
font_fallback_open(
	struct text_system *system)
{
	char *path;
	int error;

	/* Opened or tried already, or none to open. */
	if (system->fallback_path == NULL)
		return;

	/* Takes the path first: the attempt is made only once. */
	path = system->fallback_path;
	system->fallback_path = NULL;

	/* The fallback is optional: a file that does not open leaves the face closed. */
	error = font_open_face(&system->faces[TEXT_FACE_FALLBACK], path, 0);
	if (error != 0)
		portable_atomic_store(&system->faces[TEXT_FACE_FALLBACK].open, 0, PORTABLE_RELEASE);
	free(path);

	/* Nothing to report: the face is open or absent. */
	return;
}

/*
 * Opens the Japanese fallback font (the bundled file), once, when a
 * character of Japanese text first needs it.  A file that does not open
 * leaves the face absent.
 */
static void
font_fallback_ja_open(
	struct text_system *system)
{
	const char *path;
	int error;

	/* Opened or tried already, or none to open. */
	if (!system->fallback_ja_wanted)
		return;
	system->fallback_ja_wanted = 0;

	/* The face is optional: a path that is empty or a file that does not open leaves it closed. */
	path = text_default_path(TEXT_FACE_FALLBACK_JA);
	if (path == NULL || path[0] == '\0')
		return;
	error = font_open_face(&system->faces[TEXT_FACE_FALLBACK_JA], path, 0);
	if (error != 0)
		portable_atomic_store(&system->faces[TEXT_FACE_FALLBACK_JA].open, 0, PORTABLE_RELEASE);
}

/*
 * Looks a code point up in the face of a script's font, which opens when a
 * character first needs it.  Returns its glyph and names the face in
 * *face_index, or returns 0 with *face_index unchanged (also for
 * TRUETYPE_SCRIPT_NONE).
 */
static unsigned
font_script_find(
	struct text_system *system,
	enum truetype_script script,
	uint32_t code_point,
	int *face_index)
{
	unsigned index;
	int face;

	/* A code point of no script with a font of its own. */
	if (script == TRUETYPE_SCRIPT_NONE)
		return 0;

	/* The script's face, opened now if it was not tried yet. */
	font_script_open(system, script);
	face = TEXT_FACE_SCRIPT + (int)script - 1;
	if (!system->faces[face].open)
		return 0;

	/* The glyph, and the face that has it. */
	index = truetype_glyph_index(system->faces[face].face, code_point);
	if (index != 0)
		*face_index = face;
	return index;
}

/*
 * Opens the font of a script (the bundled file, mapped rather than read),
 * once, when a character first needs it.  A file that does not open leaves
 * the face absent.
 */
static void
font_script_open(
	struct text_system *system,
	enum truetype_script script)
{
	const char *path;
	uint64_t bit;
	int face;
	int error;

	/* Opened or tried already, or none to open. */
	bit = (uint64_t)1 << ((int)script - 1);
	if ((system->scripts_wanted & bit) == 0)
		return;
	system->scripts_wanted &= ~bit;

	/* The face is optional: a path that is empty or a file that does not open leaves it closed. */
	face = TEXT_FACE_SCRIPT + (int)script - 1;
	path = text_default_path(face);
	if (path == NULL || path[0] == '\0')
		return;
	error = font_open_face(&system->faces[face], path, 1);
	if (error != 0)
		portable_atomic_store(&system->faces[face].open, 0, PORTABLE_RELEASE);
}

/* Opens one of the system's own faces when it opens the first time it is needed and was not needed yet. */
static void
font_own_open(
	struct text_system *system,
	int face)
{
	/* The fallbacks and the emoji font, or a script's font; the sans and monospace faces are open from the start. */
	if (face == TEXT_FACE_FALLBACK)
		font_fallback_open(system);
	else if (face == TEXT_FACE_FALLBACK_JA)
		font_fallback_ja_open(system);
	else if (face == TEXT_FACE_EMOJI)
		font_emoji_open(system);
	else if (face >= TEXT_FACE_SCRIPT)
		font_script_open(system, (enum truetype_script)(face - TEXT_FACE_SCRIPT + 1));
}

/* Names the file of a default font by its path's number (TEXT_FACE_* below TEXT_FACE_WEB, or TEXT_PATH_*). */
static const char *
font_default_name(
	int path)
{
	/* The sans font's companions. */
	if (path == TEXT_PATH_BOLD)
		return "keiland-bold.ttf";
	if (path == TEXT_PATH_FALLBACK_MONO)
		return "keiland-fallback-mono.ttf";

	/* A script's font. */
	if (path >= TEXT_FACE_SCRIPT)
		return truetype_script_font((enum truetype_script)(path - TEXT_FACE_SCRIPT + 1));

	/* The sans, monospace, fallback and emoji fonts. */
	return font_default_names[path];
}

/*
 * Opens the colour emoji font (the bundled file, mapped rather than read),
 * once, when a character first needs it.  A file that does not open leaves
 * the face absent.
 */
static void
font_emoji_open(
	struct text_system *system)
{
	const char *path;
	int error;

	/* Opened or tried already, or none to open. */
	if (!system->emoji_wanted)
		return;
	system->emoji_wanted = 0;

	/* The face is optional: a path that is empty or a file that does not open leaves it closed. */
	path = text_default_path(TEXT_FACE_EMOJI);
	if (path == NULL || path[0] == '\0')
		return;
	error = font_open_face(&system->faces[TEXT_FACE_EMOJI], path, 1);
	if (error != 0)
		portable_atomic_store(&system->faces[TEXT_FACE_EMOJI].open, 0, PORTABLE_RELEASE);
}

/* The colour emoji face's glyph of a code point (0 when it has none or does not open), opening the face the first time. */
static unsigned
font_emoji_index(
	struct text_system *system,
	uint32_t code_point)
{
	unsigned index;

	/* The face, opened the first time; one that does not open has no glyph. */
	font_emoji_open(system);
	if (!system->faces[TEXT_FACE_EMOJI].open)
		return 0;

	/* Succeeded: the face's glyph, or 0 when it has none. */
	index = truetype_glyph_index(system->faces[TEXT_FACE_EMOJI].face, code_point);
	return index;
}

/* Forgets every cached glyph (their bitmaps are freed), the table with them, and takes a new generation. */
static void
font_cache_clear(
	struct text_system *system)
{
	size_t index;

	/* Frees every cached glyph. */
	for (index = 0; index < system->cache_capacity; index++) {
		if (system->cache[index] == NULL)
			continue;

		/* The bitmap and the entry. */
		font_entry_free(system->cache[index]);
	}

	/* Then the table, which the next glyph makes again. */
	free(system->cache);
	system->cache = NULL;
	system->cache_capacity = 0;
	system->cache_count = 0;
	system->cache_bytes = 0;

	/* A renderer that keeps places of the bitmaps starts over. */
	system->generation = font_generation_next();

	/* Nothing to report: the cache is empty. */
	return;
}

/* Takes a number no text system had (never 0). */
static uint64_t
font_generation_next(void)
{
	uint64_t generation;

	/* One more than the last, atomically. */
	generation = portable_atomic_add_fetch(&font_generations, 1U, PORTABLE_RELAXED);

	/* Succeeded: the system's own number. */
	return generation;
}

/* Makes the default fonts' paths from the directory of the system's bundled data. */
static void
font_defaults_make(
	void *argument)
{
	char *directory;
	int face;
	int error;

	UNUSED_PARAMETER(argument);

	/* Every path starts empty. */
	for (face = TEXT_FACE_SANS; face < TEXT_PATHS; face++)
		wb_buffer_init(&font_defaults[face]);

	/* The directory, which may be as long as any path. */
	directory = malloc(WB_OS_PATH_MAX + 1U);
	if (directory == NULL)
		return;
	error = wb_os_data_directory(directory, WB_OS_PATH_MAX + 1U);
	if (error != 0) {
		free(directory);
		return;
	}

	/* Each font's file under it; a path that could not be made stays empty. */
	for (face = TEXT_FACE_SANS; face < TEXT_PATHS; face++) {
		error = wb_buffer_append_string(&font_defaults[face], directory);
		if (error == 0)
			error = wb_buffer_append_string(&font_defaults[face], "/fonts/");
		if (error == 0)
			error = wb_buffer_append_string(&font_defaults[face], font_default_name(face));
		if (error != 0)
			wb_buffer_clear(&font_defaults[face]);
	}
	free(directory);
}
